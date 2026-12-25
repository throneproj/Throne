#include "include/configs/common/utils.h"

#include <algorithm>
#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include "include/configs/common/Outbound.h"
#include "include/configs/common/transport.h"
#include "include/configs/common/xrayStreamSetting.h"
#include "include/configs/ParseDiagnostics.h"
#include "include/global/Configs.hpp"
#include "include/global/Validation.hpp"

namespace Configs
{
    bool AcceptOptional(const QString& field, const QString& message, const QString& value)
    {
        if (message.isEmpty()) return true;
        ParseDiag::Warn(field, QCoreApplication::translate("Validation", "%1 The value was ignored.").arg(message), value);
        return false;
    }

    bool KeepOnImport(const QString& field, const QString& value, const Validation::Rule& rule)
    {
        return !ParseDiag::Active() || AcceptOptional(field, rule(value), value);
    }

    QStringList KeepItemsOnImport(const QString& field, const QStringList& items, const Validation::Rule& rule)
    {
        QStringList kept;
        for (const auto& raw : items) {
            if (const auto item = raw.trimmed(); !item.isEmpty() && KeepOnImport(field, item, rule)) kept << item;
        }
        return kept;
    }

    void ReadChecked(const QUrlQuery& query, const QString& key, QString& target, const Validation::Rule& rule)
    {
        if (!query.hasQueryItem(key)) return;
        if (const auto value = query.queryItemValue(key, QUrl::FullyDecoded).trimmed(); KeepOnImport(key, value, rule)) target = value;
    }

    void ReadChecked(const QJsonObject& object, const QString& key, QString& target, const Validation::Rule& rule, const QString& parent)
    {
        if (!object.contains(key)) return;
        if (const auto value = object[key].toString().trimmed(); KeepOnImport(parent + key, value, rule)) target = value;
    }

    void ReadChecked(const QJsonObject& object, const QString& key, int& target, const Validation::Rule& rule, const QString& parent)
    {
        if (!object.contains(key)) return;
        if (const int value = object[key].toInt(); KeepOnImport(parent + key, QString::number(value), rule)) target = value;
    }

    void ReadQueryInt(const QUrlQuery& query, const QString& key, int& target, int min, int max)
    {
        if (!query.hasQueryItem(key)) return;
        const auto text = query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
        if (!AcceptOptional(key, Validation::Int(text, min, max), text)) return;
        if (const auto value = Validation::ToInt(text)) target = static_cast<int>(*value);
    }

    std::optional<bool> LinkSwitch(const QString& value)
    {
        static const QStringList on = {"1", "true", "yes", "on"};
        static const QStringList off = {"0", "false", "no", "off"};
        const auto text = value.trimmed().toLower();
        if (on.contains(text)) return true;
        if (off.contains(text)) return false;
        return std::nullopt;
    }

    bool IsLinkFlagOn(const QString& value)
    {
        return LinkSwitch(value).value_or(false);
    }

    bool ReadQueryFlag(const QUrlQuery& query, const QString& key, bool& target)
    {
        if (!query.hasQueryItem(key)) return false;
        target = IsLinkFlagOn(query.queryItemValue(key, QUrl::FullyDecoded));
        return true;
    }

    void ReadLinkUdpOverTcp(const QUrlQuery& query, bool& enabled)
    {
        if (!query.hasQueryItem("uot")) return;
        const auto text = query.queryItemValue("uot", QUrl::FullyDecoded);
        enabled = IsLinkFlagOn(text) || text.toInt() > 0;
    }

    LinkSecurity ReadLinkSecurity(const QUrlQuery& query)
    {
        const auto text = [&](const QString& key) { return query.queryItemValue(key, QUrl::FullyDecoded).trimmed(); };
        LinkSecurity link{text("security").toLower(), text(query.hasQueryItem("peer") ? "peer" : "sni")};
        if (const auto on = LinkSwitch(link.security)) link.security = *on ? "tls" : "none";
        else if (link.security.isEmpty() && !link.serverName.isEmpty()) link.security = text("pbk").isEmpty() ? "tls" : "reality";
        return link;
    }

    QStringList ReadLinkHeaders(const QUrlQuery& query)
    {
        const auto raw = query.queryItemValue("headers", QUrl::FullyDecoded);
        if (raw.isEmpty()) return {};
        auto headers = raw.split('|');
        if (headers.size() % 2 == 0) return headers;
        ParseDiag::Warn("headers", QCoreApplication::translate("Validation", "The headers must alternate names and values separated by |, for example User-Agent|curl, so they were ignored."));
        return {};
    }

    QJsonObject ReadLinkFinalmask(const QUrlQuery& query)
    {
        const QString key = query.hasQueryItem("fm") ? QStringLiteral("fm") : QStringLiteral("finalmask");
        if (!query.hasQueryItem(key)) return {};
        // Mask values are mostly base64 and hex, where a bare '+' is more likely literal than a space.
        QJsonParseError err;
        QJsonDocument doc;
        for (const auto& text : queryValueDecodings(query, key, false)) {
            doc = QJsonDocument::fromJson(text.toUtf8(), &err);
            if (err.error == QJsonParseError::NoError) break;
        }
        if (err.error != QJsonParseError::NoError) {
            ParseDiag::Warn(key, QCoreApplication::translate("Validation", "The finalmask value is not valid JSON (%1), so it was ignored.").arg(err.errorString()));
        } else if (!doc.isObject()) {
            ParseDiag::Warn(key, QCoreApplication::translate("Validation", "The finalmask value must be a JSON object, so it was ignored."));
        }
        auto finalmask = doc.object();
        UpgradeXrayFinalmask(finalmask);
        return finalmask;
    }

    QString LegacyComboValue(const QString& value, const QStringList& identifiers)
    {
        // Labels that case and space folding alone cannot map back.
        static const QHash<QString, QString> translated = {
            {QStringLiteral("нативный"), QStringLiteral("native")},
            {QStringLiteral("bbr v2"), QStringLiteral("bbr2")},
            {QStringLiteral("вариант bbr"), QStringLiteral("bbr_variant")},
            {QStringLiteral("bbr变体"), QStringLiteral("bbr_variant")},
            {QStringLiteral("标准bbr"), QStringLiteral("bbr_standard")},
        };
        const auto folded = value.trimmed().toLower();
        for (const auto& candidate : {translated.value(folded, folded), QString(folded).replace(' ', '_'), QString(folded).remove(' ')}) {
            if (identifiers.contains(candidate)) return candidate;
        }
        return value.trimmed();
    }

    QString OutboundReferenceTag(const QJsonValue& value)
    {
        return value.isObject() ? value["tag"].toString() : value.toString();
    }

    QStringList JsonStringList(const QJsonValue& value, const QString& field, bool keepBlank)
    {
        if (value.isNull() || value.isUndefined()) return {};
        if (!value.isString() && !value.isArray()) {
            ParseDiag::Warn(field, QCoreApplication::translate("Validation", "Expected text or a list of text, so the value was ignored."));
            return {};
        }
        QStringList items;
        bool skipped = false;
        for (const auto& item : value.isArray() ? value.toArray() : QJsonArray{value}) {
            if (!item.isString()) skipped = true;
            else if (keepBlank || !item.toString().trimmed().isEmpty()) items << item.toString();
        }
        if (skipped) ParseDiag::Warn(field, QCoreApplication::translate("Validation", "List items that are not text were ignored."));
        return items;
    }

    QStringList JsonLines(const QJsonValue& value, const QString& field)
    {
        return Validation::Items(JsonStringList(value, field).join('\n'), Validation::Split::Newline);
    }

    QString ImportOutboundNetwork(const QJsonValue& value)
    {
        QStringList items;
        if (value.isArray()) {
            for (const auto& item : value.toArray()) items << item.toString();
        } else {
            items << value.toString();
        }
        items = Validation::Items(items.join(',').toLower(), Validation::Split::Comma);
        if (std::all_of(items.cbegin(), items.cend(), [](const QString& item) { return item == "tcp" || item == "udp"; }))
            return items.contains("tcp") && items.contains("udp") ? QString() : items.value(0);
        ParseDiag::Warn("network", QCoreApplication::translate("Validation", "Unknown network, so both TCP and UDP are used. Use tcp or udp."), items.join(','));
        return {};
    }

    void ReadUdpOverTcp(const QJsonValue& value, bool& enabled, int& version)
    {
        if (value.isBool()) enabled = value.toBool();
        if (!value.isObject()) return;
        const auto object = value.toObject();
        enabled = object["enabled"].toBool();
        version = object["version"].toInt();
        if (version < 0 || version > 2) {
            ParseDiag::Warn("udp_over_tcp.version", QCoreApplication::translate("Validation", "Unknown UDP over TCP version, so version 2 was used. Use 1 or 2."), QString::number(version));
            version = 0;
        }
    }

    QString ImportPacketEncoding(const QString& raw)
    {
        const QString value = raw.trimmed();
        if (value == "none") return {};
        if (vPacketEncoding.contains(value)) return value;
        ParseDiag::Warn("packet_encoding", QCoreApplication::translate("Validation", "Unknown packet encoding, so none was used. Use packetaddr or xudp."), value);
        return {};
    }

    QStringList HostPrefixed(const QStringList& addresses)
    {
        QStringList result;
        for (const auto& raw : addresses) {
            auto address = raw.trimmed();
            if (address.isEmpty()) continue;
            if (!address.contains('/')) address += address.contains(':') ? "/128" : "/32";
            if (KeepOnImport("address", address, Validation::Rules::Cidr())) result << address;
        }
        return result;
    }

    namespace Checks {
        QString HeaderPairs(const QString& text)
        {
            const auto t = text.trimmed();
            if (t.isEmpty()) return {};
            if (t.contains('|')) return QCoreApplication::translate("Validation", "Must not contain \"|\", which separates headers in share links.");
            const auto pairs = parseHeaderPairs(t);
            bool ok = t.count('"') % 2 == 0 && !pairs.isEmpty();
            for (qsizetype i = 0; ok && i < pairs.size(); i += 2) ok = !pairs[i].trimmed().isEmpty();
            if (ok) return {};
            return QCoreApplication::translate("Validation", "Write Name=value pairs separated by spaces, quoting values that contain spaces, for example User-Agent=\"Mozilla/5.0\" X-Token=abc.");
        }

        QString HostHeader(const QString& text, bool allowList)
        {
            const auto rule = [](const QString& item) { return Validation::HostPort(item, false); };
            if (allowList) return Validation::EachItem(text, Validation::Split::Comma, rule);
            return text.trimmed().isEmpty() ? QString() : rule(text);
        }

        QString ServerName(const QString& text)
        {
            const auto message = Validation::Host(text, Validation::Empty::Allowed);
            if (message.isEmpty()) return {};
            if (Validation::HostPort(text, true).isEmpty()) return QCoreApplication::translate("Validation", "Enter only the domain name, without a port.");
            return message;
        }
    }

    bool TakePathEarlyData(QString& path, int& length)
    {
        const auto mark = path.indexOf('?');
        if (mark < 0) return false;
        // Older rows hold ed behind a second '?', as in /ws?x=y?ed=2048.
        const auto items = path.mid(mark + 1).replace(QLatin1String("?ed="), QLatin1String("&ed=")).split('&', Qt::SkipEmptyParts);
        QStringList kept;
        std::optional<QString> value;
        for (const auto& item : items) {
            if (QUrl::fromPercentEncoding(item.section('=', 0, 0).toUtf8()) != QLatin1String("ed")) {
                kept << item;
            } else if (!value) {
                value = QUrl::fromPercentEncoding(item.section('=', 1).toUtf8());
            }
        }
        if (!value || value->isEmpty()) return false;
        path = kept.isEmpty() ? path.left(mark) : path.left(mark + 1) + kept.join('&');
        length = qMax(0, value->toInt());
        return true;
    }

    void MoveHostHeader(QStringList& headers, QString& host)
    {
        // Older versions stored the host field as Host, even beside a header in other letter case.
        for (const auto letterCase : {Qt::CaseSensitive, Qt::CaseInsensitive}) {
            for (qsizetype i = 0; i + 1 < headers.size();) {
                if (headers[i].trimmed().compare(QLatin1String("Host"), letterCase) != 0) {
                    i += 2;
                    continue;
                }
                if (host.isEmpty()) host = toAceHost(headers[i + 1].trimmed());
                headers.remove(i, 2);
            }
        }
    }

    void ReadClashWsHeaders(const clash::Proxies& object, QStringList& headers, QString& host)
    {
        for (const auto& [key, value] : object.ws_opts.headers) headers << QString::fromStdString(key) << QString::fromStdString(value);
        // mihomo sends the ws-opts Host header as the HTTP Host and uses servername only for the SNI.
        MoveHostHeader(headers, host);
        if (host.isEmpty()) host = QString::fromStdString(object.servername).trimmed();
    }

    QString ClashNetwork(const clash::Proxies& object)
    {
        if (!object.network.empty()) return QString::fromStdString(object.network);
        if (!object.ws_opts.path.empty()) return QStringLiteral("ws");
        if (!object.grpc_opts.grpc_service_name.empty()) return QStringLiteral("grpc");
        if (!object.h2_opts.path.empty()) return QStringLiteral("h2");
        if (!object.http_opts.method.empty()) return QStringLiteral("http");
        return QStringLiteral("tcp");
    }

    QString ClashTlsName(const clash::Proxies& object, bool ws)
    {
        if (const auto name = QString::fromStdString(object.servername).trimmed(); !name.isEmpty()) return name;
        if (const auto name = QString::fromStdString(object.sni).trimmed(); !name.isEmpty()) return name;
        if (ws && object.reality_opts.public_key.empty() && (object.type == "vmess" || object.type == "vless")) {
            QStringList headers;
            QString host;
            ReadClashWsHeaders(object, headers, host);
            if (const auto name = TlsNameFromHost(host); !name.isEmpty()) return name;
        }
        return QString::fromStdString(object.server).trimmed();
    }

    void mergeUrlQuery(QUrlQuery& baseQuery, const QString& strQuery)
    {
        QUrlQuery query = QUrlQuery(strQuery);
        for (const auto& item : query.queryItems())
        {
            baseQuery.addQueryItem(item.first, item.second);
        }
    }

    namespace {
        QStringList percentDecodings(const QByteArray& raw, bool spaceFirst, int depth)
        {
            auto spaced = raw;
            spaced.replace('+', "%20");
            const auto literal = QUrl::fromPercentEncoding(raw);
            const auto form = QUrl::fromPercentEncoding(spaced);
            // Form encoders (Go url.Values, quote_plus, URLEncoder) write a space as '+' and escape a real one; %20 beside a bare '+' means it is literal.
            const bool hasEscapedPlus = raw.contains("%2B") || raw.contains("%2b");
            const bool formFirst = raw.contains('+') && (hasEscapedPlus || (spaceFirst && !raw.contains("%20")));
            QStringList result;
            for (const auto& text : formFirst ? QStringList{form, literal} : QStringList{literal, form}) {
                // Some generators encode the value twice; no JSON text starts with '%'.
                if (const auto trimmed = text.trimmed(); depth < 2 && trimmed.startsWith('%')) result << percentDecodings(trimmed.toUtf8(), spaceFirst, depth + 1);
                else result << text;
            }
            result.removeDuplicates();
            return result;
        }
    }

    QStringList queryValueDecodings(const QUrlQuery& query, const QString& key, bool spaceFirst)
    {
        return percentDecodings(query.queryItemValue(key, QUrl::FullyEncoded).toUtf8(), spaceFirst, 0);
    }

    QString queryLiteral(QString value)
    {
        return value.replace('%', QLatin1String("%25")).replace('+', QLatin1String("%2B"));
    }

    QString queryText(QString value)
    {
        return value.replace('%', QLatin1String("%25"));
    }

    QPair<QString, QString> UserInfoPair(const QUrl& url)
    {
        const auto user = url.userName();
        const auto pass = url.password();
        if (!pass.isEmpty() || !user.contains(':')) return {user, pass};
        return {user.section(':', 0, 0), user.section(':', 1)};
    }

    QString PercentDecodeLenient(const QString& text)
    {
        if (!text.contains('%')) return text;
        const auto bytes = text.toUtf8();
        const auto hex = [](char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        QByteArray out;
        out.reserve(bytes.size());
        for (qsizetype i = 0; i < bytes.size(); ++i) {
            if (bytes[i] == '%' && i + 2 < bytes.size()) {
                const int high = hex(bytes[i + 1]);
                const int low = hex(bytes[i + 2]);
                if (high >= 0 && low >= 0) {
                    out += char(high << 4 | low);
                    i += 2;
                    continue;
                }
            }
            out += bytes[i];
        }
        return QString::fromUtf8(out);
    }

    QString EscapeUserInfoAts(const QString& link)
    {
        const auto schemeEnd = link.indexOf(QStringLiteral("://"));
        if (schemeEnd < 0) return link;
        const qsizetype from = schemeEnd + 3;
        qsizetype authEnd = link.size();
        for (qsizetype i = from; i < link.size(); ++i) {
            const auto c = link.at(i);
            if (c == u'/' || c == u'?' || c == u'#') {
                authEnd = i;
                break;
            }
        }
        const auto lastAt = link.lastIndexOf(u'@', authEnd - 1);
        if (lastAt < from) return link;
        auto userInfo = link.mid(from, lastAt - from);
        if (!userInfo.contains(u'@')) return link;
        return link.left(from) + userInfo.replace(u'@', QStringLiteral("%40")) + link.mid(lastAt);
    }

    QString StrictLinkAuthority(const QString& link)
    {
        const auto schemeEnd = link.indexOf(QStringLiteral("://"));
        if (schemeEnd < 0) return link;
        qsizetype from = schemeEnd + 3;
        qsizetype end = link.size();
        for (qsizetype i = from; i < link.size(); ++i) {
            const auto c = link.at(i);
            if (c == u'/' || c == u'?' || c == u'#') {
                end = i;
                break;
            }
        }
        if (const auto at = link.lastIndexOf(u'@', end - 1); at >= from) from = at + 1;
        if (from >= end) return link;
        // QUrl's port separator: the last ':' of the host and port, unless it is inside an IPv6 literal's brackets.
        auto colon = link.lastIndexOf(u':', end - 1);
        if (colon < from) colon = -1;
        if (colon >= 0 && link.at(from) == u'[') {
            const auto closing = link.indexOf(u']', from);
            if (closing < 0 || closing > colon) colon = -1;
        }
        auto result = link;
        if (colon >= 0 && colon < end - 1) {
            const auto port = QStringView(link).mid(colon + 1, end - colon - 1);
            qsizetype zeros = 0;
            while (zeros < port.size() && port.at(zeros) == u'0') ++zeros;
            // A trailing ',' is not a digit, so QUrl reports the port as invalid instead of wrapping it; hysteria's port list skips the empty item.
            if (std::all_of(port.begin(), port.end(), [](QChar c) { return c >= u'0' && c <= u'9'; }) && port.size() - zeros > 5) result.insert(end, u',');
        }
        const auto hostEnd = colon >= 0 ? colon : end;
        if (hostEnd - from > 2 && link.at(from) == u'[' && (link.at(from + 1) == u'v' || link.at(from + 1) == u'V')) {
            result.replace(from, hostEnd - from, QStringLiteral("[]"));
        }
        return result;
    }

    void mergeJsonObjects(QJsonObject& baseObject, const QJsonObject& obj)
    {
        for (const auto& key : obj.keys())
        {
            baseObject[key] = obj[key];
        }
    }

    QStringList jsonObjectToQStringList(const QJsonObject& obj)
    {
        auto result = QStringList();
        for (const auto& key : obj.keys())
        {
            // sing-box also takes a list of values for a header.
            const auto value = obj[key];
            result << key << (value.isArray() ? value.toArray().first() : value).toString();
        }
        return result;
    }

    QJsonObject qStringListToJsonObject(const QStringList& list)
    {
        auto result = QJsonObject();
        if (list.count() %2 != 0)
        {
            qDebug() << "QStringList of odd length in qStringListToJsonObject:" << list;
            return result;
        }
        for (int i=0;i<list.size();i+=2)
        {
            result[list[i]] = list[i+1];
        }
        return result;
    }

    // TODO add setting items and use them here
    bool useXrayVless(const VlessTraits& traits) {
        const auto& transport = traits.transport;
        // Throne's Xray stream refuses any other network, which sing-box VLESS may still carry (http, quic), but it would drop the Xray-only values.
        if (!transport.isEmpty() && !XrayNetworks.contains(transport)) return traits.xrayOnly;
        // sing-box has no mKCP, so even a profile Xray refuses goes there to get Xray's reason.
        if (transport == "kcp") return true;
        // Xray refuses REALITY over ws and httpupgrade, which sing-box carries.
        if (!traits.xrayOnly && traits.reality && !Checks::XrayRealityNetwork(QStringLiteral("reality"), transport).isEmpty()) return false;

        const auto preference = dataManager->settingsRepo->xray_vless_preference;
        return traits.xrayOnly
               || preference == Xray::AllVLESS
               || traits.rawHttpOverTls
               || transport == "xhttp"
               || transport == "xdrive"
               || (traits.reality && preference == Xray::XhttpAndReality);
    }

    bool useXrayVless(const QString& link) {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());
        const auto encryption = query.queryItemValue("encryption", QUrl::FullyDecoded);
        VlessTraits traits;
        traits.transport = NormalizeXrayNetwork(query.queryItemValue("type", QUrl::FullyDecoded).trimmed());
        const auto tls = ReadLinkSecurity(query);
        traits.reality = tls.security == "reality";
        traits.xrayOnly = query.hasQueryItem("fm")
                          || query.hasQueryItem("finalmask")
                          // sing-box has no counterpart to verifyPeerCertByName
                          || query.hasQueryItem("vcn")
                          // sing-box rejects the CBC suites `cs` is used for; Xray accepts them with fp=unsafe
                          || query.hasQueryItem("cs")
                          // sing-box VLESS takes only "" and xtls-rprx-vision
                          || query.queryItemValue("flow", QUrl::FullyDecoded).trimmed().toLower() == "xtls-rprx-vision-udp443"
                          || (!encryption.isEmpty() && encryption != "none")
                          || !query.queryItemValue("extra", QUrl::FullyDecoded).isEmpty()
                          // sing-box REALITY cannot verify the ML-DSA-65 signature
                          || (traits.reality && !query.queryItemValue("pqv", QUrl::FullyDecoded).trimmed().isEmpty())
                          // sing-box's gRPC escapes a custom path (a service name starting with '/'), which Xray dials
                          || (traits.transport == "grpc" && query.queryItemValue("serviceName", QUrl::FullyDecoded).startsWith('/'));
        // sing-box's http transport speaks the raw HTTP header only in plaintext; TLS (which a bare sni also enables) turns it into h2
        traits.rawHttpOverTls = IsRawHttpLink(query) && tls.EnablesTls();
        return useXrayVless(traits);
    }

    namespace {
        enum class XrayMaskEffect { None, Dropped, Needed, Unknown };

        // Xray's tcpmaskLoader and udpmaskLoader (infra/conf/transport_finalmask.go).
        XrayMaskEffect xrayLinkMaskEffect(const QString& type, bool udp)
        {
            // filter screens inbound sources, so a client never applies it.
            if (type == "filter") return XrayMaskEffect::None;
            // The server accepts the connection without these.
            static const QStringList droppedTcp = {"fragment"};
            static const QStringList droppedUdp = {"noise", "udphop"};
            static const QStringList neededTcp = {"header-custom", "proxy-protocol", "sudoku", "xmc"};
            static const QStringList neededUdp = {"header-custom", "mkcp-legacy", "salamander", "sudoku", "xdns", "xicmp", "realm"};
            if ((udp ? droppedUdp : droppedTcp).contains(type)) return XrayMaskEffect::Dropped;
            if ((udp ? neededUdp : neededTcp).contains(type)) return XrayMaskEffect::Needed;
            return XrayMaskEffect::Unknown;
        }
    }

    bool ReportXrayOnlyLinkKeys(const QUrlQuery& query, XrayOnlyLinkLayer layer, const QStringList& handled, QJsonObject* parsed)
    {
        bool usable = true;
        const QString key = query.hasQueryItem("fm") ? QStringLiteral("fm") : QStringLiteral("finalmask");
        const auto finalmask = ReadLinkFinalmask(query);
        if (parsed != nullptr) *parsed = finalmask;

        // Xray leaves the other layer's masks unused on this traffic, so they are not reported.
        const bool udp = layer != XrayOnlyLinkLayer::Tcp;
        const QString layerKey = udp ? QStringLiteral("udp") : QStringLiteral("tcp");
        const auto masks = finalmask.value(layerKey);
        if (!masks.isUndefined() && !masks.isNull() && !masks.isArray()) {
            ParseDiag::Warn(key + "." + layerKey, QCoreApplication::translate("Validation", "This finalmask layer must be a list of masks, so it was ignored."));
        }
        const auto list = masks.toArray();
        for (qsizetype i = 0; i < list.size(); ++i) {
            const auto field = QStringLiteral("%1.%2[%3]").arg(key, layerKey).arg(i);
            const auto type = list.at(i).toObject().value("type");
            if (!type.isString()) {
                ParseDiag::Warn(field, QCoreApplication::translate("Validation", "This finalmask entry has no mask type, so it was ignored."));
                continue;
            }
            const auto name = type.toString();
            if (handled.contains(name)) continue;
            switch (xrayLinkMaskEffect(name, udp)) {
            case XrayMaskEffect::None: break;
            case XrayMaskEffect::Dropped:
                ParseDiag::Warn(field, QCoreApplication::translate("Validation", "sing-box does not run this Xray mask, so it was dropped; the server accepts the connection without it."), name);
                break;
            case XrayMaskEffect::Needed:
                ParseDiag::Error(field, QCoreApplication::translate("Validation", "sing-box cannot run this Xray mask, and the server needs it. Import the server's Xray configuration instead."), name);
                usable = false;
                break;
            case XrayMaskEffect::Unknown:
                ParseDiag::Error(field, QCoreApplication::translate("Validation", "Unknown Xray mask, which the server may need. Import the server's Xray configuration instead."), name);
                usable = false;
                break;
            }
        }

        // Go's encoding/json matches quicParams in any letter case.
        if (layer == XrayOnlyLinkLayer::Quic && !handled.contains("quicParams")) {
            for (auto it = finalmask.constBegin(); it != finalmask.constEnd(); ++it) {
                if (it.key().compare(QLatin1String("quicParams"), Qt::CaseInsensitive) != 0 || it.value().isNull()) continue;
                ParseDiag::Warn(key + ".quicParams", QCoreApplication::translate("Validation", "sing-box does not read Xray's QUIC settings, so they were dropped."));
                break;
            }
        }

        if (!handled.contains("vcn")) {
            if (const auto names = query.queryItemValue("vcn", QUrl::FullyDecoded).trimmed(); !names.isEmpty()) {
                ParseDiag::Warn("vcn", QCoreApplication::translate("Validation", "sing-box cannot check the certificate against these names, so it checks it against the server name instead."), names);
            }
        }
        return usable;
    }

    QString toAceHost(const QString& text)
    {
        const auto host = text.trimmed();
        // the http transport and Xray's raw header carry a comma list of hosts
        if (host.contains(',')) {
            auto parts = host.split(',');
            for (auto& part : parts) part = toAceHost(part);
            return parts.join(',');
        }
        bool ascii = true;
        for (const auto ch : host) {
            if (ch.unicode() > 0x7F) {
                ascii = false;
                break;
            }
        }
        if (ascii) return host;
        // toAce is empty for IP literals and for names it rejects
        const auto ace = QString::fromLatin1(QUrl::toAce(host));
        return ace.isEmpty() ? host : ace;
    }

    QString TlsNameFromHost(const QString& host)
    {
        const auto first = Validation::Items(host, Validation::Split::Comma).value(0);
        const auto name = first.count(':') == 1 && !first.contains('/') ? first.section(':', 0, 0) : first;
        return IsIpAddress(name) || !Validation::Host(name).isEmpty() ? QString() : toAceHost(name);
    }

    QString LinkTlsName(const QString& server, const QString& host, bool ipServerOnly)
    {
        if (ipServerOnly && !IsIpAddress(server)) return {};
        const auto name = TlsNameFromHost(host);
        return name.compare(server, Qt::CaseInsensitive) == 0 ? QString() : name;
    }

    bool IsPrivateHost(const QString& host)
    {
        auto bare = host.trimmed().toLower();
        bare.remove('[').remove(']');
        if (bare.endsWith('.')) bare.chop(1);
        if (bare.isEmpty()) return false;

        if (QHostAddress ip; ip.setAddress(bare)) {
            // Folds a v4-mapped IPv6 address onto the IPv4 ranges.
            bool isV4 = false;
            if (const auto v4 = ip.toIPv4Address(&isV4); isV4) ip = QHostAddress(v4);
            static const auto ranges = [] {
                QList<QPair<QHostAddress, int>> list;
                for (const auto cidr : {"0.0.0.0/8", "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8", "169.254.0.0/16",
                                        "172.16.0.0/12", "192.0.0.0/24", "192.0.2.0/24", "192.88.99.0/24", "192.168.0.0/16",
                                        "198.18.0.0/15", "198.51.100.0/24", "203.0.113.0/24", "224.0.0.0/3",
                                        "::/127", "fc00::/7", "fe80::/10", "ff00::/8"}) {
                    list << QHostAddress::parseSubnet(QLatin1String(cidr));
                }
                return list;
            }();
            return std::any_of(ranges.cbegin(), ranges.cend(), [&ip](const auto& range) { return ip.isInSubnet(range); });
        }

        static const QStringList suffixes = {"lan", "localdomain", "example", "invalid", "localhost", "test", "local",
                                             "home.arpa", "internal"};
        for (const auto& suffix : suffixes) {
            if (bare == suffix || bare.endsWith('.' + suffix)) return true;
        }
        // A dotless name only resolves through the local search domain.
        static const QRegularExpression dotless(QStringLiteral("^[a-z]([a-z0-9-]{0,61}[a-z0-9])?$"));
        return dotless.match(bare).hasMatch();
    }

    QString getHeadersString(const QStringList& headers) {
        QString result;
        if (headers.length()%2 != 0) {
            return "";
        }
        QStringList formatted;
        formatted.reserve(headers.length()/2);

        for (int i=0;i<headers.length();i+=2) {
            formatted.append(QStringLiteral("%1=\"%2\"").arg(headers.at(i), headers.at(i + 1)));
        }
        return formatted.join(' ');
    }

    QStringList parseHeaderPairs(const QString& rawHeader) {
        bool inQuote = false;
        QString curr;
        QStringList list;
        for (const auto &ch: rawHeader) {
            if (inQuote) {
                if (ch == '"') {
                    inQuote = false;
                    list << curr;
                    curr = "";
                    continue;
                } else {
                    curr += ch;
                    continue;
                }
            }
            if (ch == '"') {
                inQuote = true;
                continue;
            }
            if (ch == ' ') {
                if (!curr.isEmpty()) {
                    list << curr;
                    curr = "";
                }
                continue;
            }
            if (ch == '=') {
                if (!curr.isEmpty()) {
                    list << curr;
                    curr = "";
                }
                continue;
            }
            curr+=ch;
        }
        if (!curr.isEmpty()) list<<curr;

        if (list.size()%2 != 0) {
            return {};
        }

        return list;
    }
}
