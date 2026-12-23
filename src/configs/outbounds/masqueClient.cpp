#include "include/configs/outbounds/masqueClient.h"

#include <optional>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"
#include "include/configs/outbounds/http.h"
#include "include/configs/outbounds/masque.h"
#include "include/configs/outbounds/naive.h"

namespace Configs {
    namespace {
        const QStringList kMasqueClientVersions = {"0", "1", "2", "3"};
        const QStringList kMasqueClientConnectModes = {"extended", "plain"};
        const QStringList kMasqueClientDroppedKeys = {"system", "name", "advertise_routes", "on_demand"};

        bool masqueClientKeep(const QString& field, const QString& value, const Validation::Rule& rule)
        {
            return !ParseDiag::Active() || AcceptOptional(field, rule(value), value);
        }

        void masqueClientReport(Validation::Issues& issues, Validation::Severity severity, const QString& field, const QString& message,
                                const QString& value = {})
        {
            if (!message.isEmpty()) issues << Validation::Issue{severity, field, message, value};
        }

        // Split by hand, as masque::ParseFromLink does: a WARP key in the user info may hold a raw '/'.
        QUrlQuery masqueClientLinkQuery(const QString& link)
        {
            const qsizetype schemeEnd = link.indexOf(QStringLiteral("://"));
            if (schemeEnd < 0) return {};
            const qsizetype start = schemeEnd + 3;
            const qsizetype hash = link.indexOf(u'#', start);
            const qsizetype question = link.indexOf(u'?', start);
            if (question < 0 || (hash >= 0 && hash < question)) return {};
            const qsizetype end = hash < 0 ? link.size() : hash;
            return QUrlQuery(link.mid(question + 1, end - question - 1));
        }

        // sing-box takes one string or a list of them.
        QString masqueClientHeaderValue(const QJsonValue& value)
        {
            if (!value.isArray()) return value.toString();
            QStringList items;
            for (const auto& item : value.toArray()) {
                if (item.isString()) items << item.toString();
            }
            return items.join(QStringLiteral(", "));
        }

        // The first reading of the link's headers value that is a JSON object.
        std::optional<QJsonObject> masqueClientLinkHeaders(const QUrlQuery& query)
        {
            for (const auto& text : queryValueDecodings(query, QStringLiteral("headers"), true)) {
                const auto document = QJsonDocument::fromJson(text.toUtf8());
                if (document.isObject()) return document.object();
            }
            return std::nullopt;
        }

        bool masqueClientIsAuthorization(const QString& name)
        {
            return name.compare(QLatin1String("authorization"), Qt::CaseInsensitive) == 0;
        }

        bool masqueClientIsBasic(const QString& value)
        {
            const auto text = value.trimmed();
            const auto space = text.indexOf(u' ');
            return space > 0 && text.left(space).compare(QLatin1String("Basic"), Qt::CaseInsensitive) == 0;
        }

        bool masqueClientDecodeBasic(const QString& value, QString& username, QString& password)
        {
            if (!masqueClientIsBasic(value)) return false;
            const auto text = value.trimmed();
            const auto decoded = DecodeB64IfValid(text.mid(text.indexOf(u' ') + 1).trimmed());
            const auto pair = QString::fromUtf8(decoded);
            const auto colon = pair.indexOf(u':');
            if (colon < 0 || pair.toUtf8() != decoded) return false;
            username = pair.left(colon);
            password = pair.mid(colon + 1);
            return true;
        }

        QString masqueClientJsonString(const QString& text)
        {
            const auto json = QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact));
            return json.mid(1, json.size() - 2);
        }

        QString masqueClientEncode(const QString& text)
        {
            return QString::fromLatin1(QUrl::toPercentEncoding(text));
        }

        QString masqueClientTlsOnly()
        {
            return QCoreApplication::translate("Validation", "Throne connects to MASQUE servers only over TLS, so TLS was turned on.");
        }
    }

    namespace Checks {
        QString MasqueClientPath(const QString& text)
        {
            const auto path = text.trimmed();
            if (path.isEmpty()) return {};
            if (!path.startsWith(u'/')) return QCoreApplication::translate("Validation", "Must start with /, as in /.well-known/masque/ip/{target}/{ipproto}/.");
            for (const auto c : path) {
                if (c.unicode() < 0x21 || c.unicode() > 0x7e) return QCoreApplication::translate("Validation", "Use printable ASCII characters without spaces.");
            }
            for (qsizetype from = 0;;) {
                const auto open = path.indexOf(u'{', from);
                if (open < 0) return {};
                const auto close = path.indexOf(u'}', open);
                const auto expression = close < 0 ? path.mid(open) : path.mid(open, close - open + 1);
                auto body = close < 0 ? QString() : path.mid(open + 1, close - open - 1);
                bool ok = !body.isEmpty() && !QStringLiteral("+#./;").contains(body.front());
                if (ok && (body.front() == u'?' || body.front() == u'&')) body.remove(0, 1);
                for (const auto& variable : body.split(u',')) ok = ok && !variable.isEmpty() && !variable.contains(u':') && !variable.contains(u'*');
                if (!ok) return QCoreApplication::translate("Validation", "Unsupported template expression %1; use simple ones such as {target}.").arg(expression);
                from = close + 1;
            }
        }

        QString MasqueClientMtu(const QString& text)
        {
            const auto t = text.trimmed();
            if (t.isEmpty() || t == "0") return {};
            if (const auto value = Validation::ToInt(t); value && *value >= 1280 && *value <= 65535) return {};
            return QCoreApplication::translate("Validation", "Must be from 1280 (the minimum for IPv6) to 65535.");
        }
    }

    bool MasqueLinkIsGeneric(const QString& link)
    {
        const auto headers = masqueClientLinkHeaders(masqueClientLinkQuery(link));
        if (!headers) return false;
        for (auto it = headers->constBegin(); it != headers->constEnd(); ++it) {
            if (masqueClientIsAuthorization(it.key()) && masqueClientIsBasic(masqueClientHeaderValue(it.value()))) return true;
        }
        return false;
    }

    bool masqueClient::ParseFromLink(const QString& link)
    {
        const QUrl url(link);
        if (!url.isValid()) return false;
        const auto query = masqueClientLinkQuery(link);
        outbound::ParseFromLink(link);
        if (server_port == 0) server_port = 443;

        headers.clear();
        if (const auto object = masqueClientLinkHeaders(query)) {
            for (auto it = object->constBegin(); it != object->constEnd(); ++it) {
                const auto value = masqueClientHeaderValue(it.value());
                if (masqueClientIsAuthorization(it.key()) && username.isEmpty() && masqueClientDecodeBasic(value, username, password)) continue;
                headers << it.key() << value;
            }
        } else if (query.hasQueryItem("headers")) {
            ParseDiag::Warn("headers", QCoreApplication::translate("Validation", "The headers value must be a JSON object, so it was ignored."));
        }

        const auto alpnText = query.queryItemValue("alpn", QUrl::FullyDecoded).trimmed();
        QStringList alpn;
        for (const auto& item : alpnText.toLower().split(u',', Qt::SkipEmptyParts)) alpn << item.trimmed();
        version = 0;
        disable_version_fallback = false;
        if (!alpn.isEmpty() && !alpn.contains("h3")) {
            if (alpn.contains("h2")) version = 2;
            else if (alpn.contains("http/1.1")) version = 1;
            else ParseDiag::Warn("alpn", QCoreApplication::translate("Validation", "Unknown ALPN, so HTTP/3 with fallback to HTTP/2 is used."), alpnText);
            disable_version_fallback = version != 0;
        }

        // TLS would read alpn as its own; here it picks the HTTP version.
        tls->ParseFromLink(link);
        tls->alpn.clear();
        const auto security = query.queryItemValue("security", QUrl::FullyDecoded).trimmed().toLower();
        if (security == "none" || security == "false" || security == "0") ParseDiag::Warn("security", masqueClientTlsOnly(), security);
        tls->enabled = true;
        if (tls->reality->enabled || !tls->reality->public_key.isEmpty()) {
            ParseDiag::Warn("pbk", QCoreApplication::translate("Validation", "MASQUE does not run over REALITY, so its settings were ignored."));
            tls->reality = std::make_shared<Reality>();
        }

        if (query.hasQueryItem("path")) path = query.queryItemValue("path", QUrl::FullyDecoded).trimmed();

        const bool masksOk = ReportXrayOnlyLinkKeys(query, UsesQuic() ? XrayOnlyLinkLayer::Quic : XrayOnlyLinkLayer::Tcp);
        return masksOk && !server.isEmpty();
    }

    bool masqueClient::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "masque-client") return false;
        outbound::ParseFromJson(object);
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("protocol")) protocol = object["protocol"].toString().trimmed();
        if (object.contains("path")) path = object["path"].toString().trimmed();
        if (object.contains("headers")) {
            headers.clear();
            const auto map = object["headers"].toObject();
            for (auto it = map.constBegin(); it != map.constEnd(); ++it) headers << it.key() << masqueClientHeaderValue(it.value());
        }
        if (object.contains("version")) {
            const int value = object["version"].toInt();
            if (masqueClientKeep("version", QString::number(value), Validation::Rules::OneOf(kMasqueClientVersions))) version = value;
        }
        if (object.contains("disable_version_fallback")) disable_version_fallback = object["disable_version_fallback"].toBool();
        if (object.contains("connection_rotation_interval")) {
            const auto value = object["connection_rotation_interval"].toString().trimmed();
            if (masqueClientKeep("connection_rotation_interval", value, Validation::Rules::Duration())) connection_rotation_interval = value;
        }
        if (object.contains("http2_connect_mode")) {
            const auto value = object["http2_connect_mode"].toString().trimmed();
            if (masqueClientKeep("http2_connect_mode", value, Validation::Rules::OneOf(kMasqueClientConnectModes))) http2_connect_mode = value;
        }
        // The key sing-box replaced in 1.15.0-beta.5; saved profiles may still carry it.
        if (object.contains("capsule_include_context_id")) capsule_include_context_id = object["capsule_include_context_id"].toBool(true);
        if (object.contains("disable_capsule_context_id")) capsule_include_context_id = !object["disable_capsule_context_id"].toBool();
        // Listable: the core accepts a bare string as well as an array.
        if (object.contains("address")) address = masque::HostPrefixed(JsonStringList(object["address"], "address"));
        if (ParseDiag::Active()) {
            QStringList kept;
            for (const auto& item : std::as_const(address)) {
                if (AcceptOptional("address", Validation::Cidr(item), item)) kept << item;
            }
            address = kept;
        }
        if (object.contains("mtu")) mtu = object["mtu"].toInt();

        const auto tlsObject = object["tls"].toObject();
        if (object.contains("tls")) tls->ParseFromJson(tlsObject);
        if (!tlsObject["enabled"].toBool()) ParseDiag::Warn("tls", masqueClientTlsOnly());
        tls->enabled = true;
        quic->ParseFromJson(object);

        if (ParseDiag::Active()) {
            QStringList dropped;
            for (const auto& key : kMasqueClientDroppedKeys) {
                const auto value = object.value(key);
                if (value.toBool() || !value.toString().isEmpty() || !value.toArray().isEmpty()) dropped << key;
            }
            if (!dropped.isEmpty()) {
                ParseDiag::Warn(dropped.join(", "), QCoreApplication::translate("Validation", "Throne cannot store these settings, so they were ignored: %1.").arg(dropped.join(", ")));
            }
            // An elevated core would read any file it is pointed at, so only inline material is taken.
            QStringList paths;
            const auto collectPaths = [&paths](const QJsonObject& source, const QString& prefix) {
                for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
                    if (it.key().endsWith(QLatin1String("_path")) && !it.value().toString().trimmed().isEmpty()) paths << prefix + it.key();
                }
            };
            collectPaths(object, {});
            collectPaths(tlsObject, QStringLiteral("tls."));
            collectPaths(tlsObject["ech"].toObject(), QStringLiteral("tls.ech."));
            if (!paths.isEmpty()) {
                tls->certificate_path.clear();
                tls->client_certificate_path.clear();
                tls->client_key_path.clear();
                tls->ech->config_path.clear();
                ParseDiag::Warn(paths.join(", "), QCoreApplication::translate("Validation", "File paths are not imported; paste the certificate or key into the profile instead."));
            }
        }
        return true;
    }

    void masqueClient::Validate(Validation::Issues& issues)
    {
        using Validation::Severity;
        outbound::Validate(issues);
        masqueClientReport(issues, Severity::Warning, "password", Checks::HttpAuth(username, password));
        masqueClientReport(issues, Severity::Error, "path", Checks::MasqueClientPath(path), path);
        masqueClientReport(issues, Severity::Error, "protocol", Validation::HttpToken(protocol), protocol);
        if (headers.size() % 2 == 0) masqueClientReport(issues, Severity::Error, "headers", Checks::NaiveExtraHeaderNames(headers));
        const auto versionText = QString::number(version);
        masqueClientReport(issues, Severity::Error, "version", Validation::OneOf(versionText, kMasqueClientVersions), versionText);
        if (const auto message = Validation::Duration(connection_rotation_interval); !message.isEmpty())
            masqueClientReport(issues, Severity::Error, "connection_rotation_interval", message, connection_rotation_interval);
        else
            masqueClientReport(issues, Severity::Warning, "connection_rotation_interval", Checks::HttpRotationVersion(version, connection_rotation_interval),
                               connection_rotation_interval);
        masqueClientReport(issues, Severity::Error, "http2_connect_mode", Validation::OneOf(http2_connect_mode, kMasqueClientConnectModes), http2_connect_mode);
        masqueClientReport(issues, Severity::Error, "address", Validation::EachItem(address.join(','), Validation::Split::Comma, Validation::Rules::Cidr()));
        const auto mtuText = QString::number(mtu);
        masqueClientReport(issues, Severity::Error, "mtu", Checks::MasqueClientMtu(mtuText), mtuText);
        masqueClientReport(issues, Severity::Warning, "tls.utls.fingerprint",
                           Checks::Http3Utls(UsesQuic() && tls->utls->enabled && !tls->utls->fingerPrint.isEmpty()), tls->utls->fingerPrint);
    }

    // The 3x-ui share link; a MASQUE IP profile always runs over TLS.
    QString masqueClient::ExportToLink()
    {
        auto host = server;
        if (host.contains(u':') && !host.startsWith(u'[')) host = u'[' + host + u']';
        QStringList query = {QStringLiteral("type=masque"), QStringLiteral("security=tls"),
                             QStringLiteral("alpn=") + masqueClientEncode(version == 2 ? QStringLiteral("h2") : version == 1 ? QStringLiteral("http/1.1") : QStringLiteral("h3"))};
        if (!tls->server_name.isEmpty()) query << QStringLiteral("sni=") + masqueClientEncode(tls->server_name);
        if (tls->utls->enabled && !tls->utls->fingerPrint.isEmpty()) query << QStringLiteral("fp=") + masqueClientEncode(tls->utls->fingerPrint);
        if (tls->insecure) query << QStringLiteral("allowInsecure=1");
        if (!path.isEmpty()) query << QStringLiteral("path=") + masqueClientEncode(path);

        // Hand-written JSON: 3x-ui puts Authorization first, and QJsonObject would sort the names.
        QStringList members;
        if (!username.isEmpty()) {
            const auto credentials = QString::fromLatin1((username + u':' + password).toUtf8().toBase64());
            members << masqueClientJsonString(QStringLiteral("Authorization")) + u':' + masqueClientJsonString(QStringLiteral("Basic ") + credentials);
        }
        for (qsizetype i = 0; i + 1 < headers.size(); i += 2) {
            if (!username.isEmpty() && masqueClientIsAuthorization(headers[i])) continue;
            members << masqueClientJsonString(headers[i]) + u':' + masqueClientJsonString(headers[i + 1]);
        }
        if (!members.isEmpty()) query << QStringLiteral("headers=") + masqueClientEncode(u'{' + members.join(u',') + u'}');
        if (const auto dial = outbound::ExportToLink(); !dial.isEmpty()) query << dial;

        auto link = QStringLiteral("masque://%1:%2?%3").arg(host).arg(server_port > 0 ? server_port : 443).arg(query.join(u'&'));
        if (!name.isEmpty()) link += u'#' + masqueClientEncode(name);
        return link;
    }

    QJsonObject masqueClient::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "masque-client";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!protocol.isEmpty()) object["protocol"] = protocol;
        if (!path.isEmpty()) object["path"] = path;
        if (const auto map = qStringListToJsonObject(headers); !map.isEmpty()) object["headers"] = map;
        if (version != 0) object["version"] = version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        if (!http2_connect_mode.isEmpty()) object["http2_connect_mode"] = http2_connect_mode;
        if (!capsule_include_context_id) object["disable_capsule_context_id"] = true;
        if (!address.isEmpty()) object["address"] = QListStr2QJsonArray(address);
        if (mtu > 0) object["mtu"] = mtu;
        if (!connection_rotation_interval.isEmpty()) object["connection_rotation_interval"] = connection_rotation_interval;
        object["tls"] = tls->ExportToJson();
        mergeJsonObjects(object, quic->ExportToJson());
        return object;
    }

    QJsonObject masqueClient::ExportIdentity()
    {
        // Accounts on one panel share its address; the user name tells them apart.
        auto object = outbound::ExportIdentity();
        if (!username.isEmpty()) object["username"] = username;
        return object;
    }

    BuildResult masqueClient::Build()
    {
        tls->enabled = true;
        QJsonObject object;
        object["type"] = "masque-client";
        if (!name.isEmpty()) object["tag"] = name;
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!protocol.isEmpty()) object["protocol"] = protocol;
        if (!path.isEmpty()) object["path"] = path;
        if (const auto map = qStringListToJsonObject(headers); !map.isEmpty()) object["headers"] = map;
        if (version != 0) object["version"] = version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        if (!http2_connect_mode.isEmpty()) object["http2_connect_mode"] = http2_connect_mode;
        if (!capsule_include_context_id) object["disable_capsule_context_id"] = true;
        if (!address.isEmpty()) object["address"] = QListStr2QJsonArray(address);
        if (mtu > 0) object["mtu"] = mtu;
        if (!connection_rotation_interval.isEmpty() && version != 1) object["connection_rotation_interval"] = connection_rotation_interval;
        // TLS::Build fails only on REALITY, which is dropped here.
        auto tlsObject = tls->Build().object;
        tlsObject.remove("reality");
        // The HTTP/3 config is a clone of the HTTP/2 one, and qtls refuses a uTLS config on every dial.
        if (UsesQuic()) tlsObject.remove("utls");
        object["tls"] = tlsObject;
        // The core decodes the QUIC (3), HTTP/2 (2) or no (1) fields by version and refuses any other key.
        if (version != 1) {
            const auto quicResult = quic->Build();
            if (!quicResult.error.isEmpty()) return {{}, quicResult.error};
            auto quicObject = quicResult.object;
            if (version == 2) {
                quicObject.remove("initial_packet_size");
                quicObject.remove("disable_path_mtu_discovery");
            }
            mergeJsonObjects(object, quicObject);
        }
        return {object, ""};
    }

    QString masqueClient::DisplayType()
    {
        return "MASQUE IP";
    }

    SecurityInfo masqueClient::GetSecurity()
    {
        return SecurityFromTLS({});
    }

    bool masqueClient::IsEndpoint()
    {
        return true;
    }
}
