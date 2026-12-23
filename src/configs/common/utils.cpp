#include "include/configs/common/utils.h"

#include <algorithm>
#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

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

    void ReadQueryInt(const QUrlQuery& query, const QString& key, int& target, int min, int max)
    {
        if (!query.hasQueryItem(key)) return;
        const auto text = query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
        if (!AcceptOptional(key, Validation::Int(text, min, max), text)) return;
        if (const auto value = Validation::ToInt(text)) target = static_cast<int>(*value);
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

    QStringList JsonStringList(const QJsonValue& value, const QString& field)
    {
        if (value.isString()) return {value.toString()};
        if (value.isNull() || value.isUndefined()) return {};
        if (!value.isArray()) {
            ParseDiag::Warn(field, QCoreApplication::translate("Validation", "Expected text or a list of text, so the value was ignored."));
            return {};
        }
        QStringList items;
        bool skipped = false;
        for (const auto& item : value.toArray()) {
            if (item.isString()) items << item.toString();
            else skipped = true;
        }
        if (skipped) ParseDiag::Warn(field, QCoreApplication::translate("Validation", "List items that are not text were ignored."));
        return items;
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
            result << key << obj[key].toString();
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

    namespace {
        // The TLS::ParseFromLink rule: a known security value, else an sni/peer unless security is explicitly off.
        bool linkEnablesTls(const QUrlQuery& query) {
            const auto security = query.queryItemValue("security", QUrl::FullyDecoded).trimmed().toLower();
            if (security == "tls" || security == "true" || security == "1" || security == "reality") return true;
            if (security == "none" || security == "false" || security == "0") return false;
            // ParseFromLink reads sni first and lets peer overwrite it.
            const auto serverName = query.queryItemValue(query.hasQueryItem("peer") ? "peer" : "sni", QUrl::FullyDecoded).trimmed();
            return !serverName.isEmpty();
        }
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
        traits.reality = query.queryItemValue("security", QUrl::FullyDecoded).trimmed().toLower() == "reality";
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
        traits.rawHttpOverTls = (traits.transport.isEmpty() || traits.transport == "raw")
                                && query.queryItemValue("headerType", QUrl::FullyDecoded) == "http"
                                && linkEnablesTls(query);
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
        QJsonObject finalmask;
        if (query.hasQueryItem(key)) {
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
            } else {
                finalmask = doc.object();
                UpgradeXrayFinalmask(finalmask);
            }
        }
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

    QString toAceHost(const QString& host)
    {
        // the http transport and Xray's raw header carry a comma list of hosts
        if (host.contains(',')) {
            auto parts = host.split(',');
            for (auto& part : parts) part = toAceHost(part.trimmed());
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
