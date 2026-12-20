#include "include/configs/outbounds/http.h"

#include <QCoreApplication>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace Checks {
        QString HttpAuth(const QString &username, const QString &password)
        {
            if (password.isEmpty() || !username.isEmpty()) return {};
            return QCoreApplication::translate("Validation", "Enter a user name too; without one the password is not sent.");
        }

        QString HttpVersion(int version, bool disableFallback, bool tls, bool pathOrHost)
        {
            if (version == 3 && !tls) return QCoreApplication::translate("Validation", "HTTP/3 needs TLS.");
            if (version == 2 && disableFallback && !tls) return QCoreApplication::translate("Validation", "HTTP/2 without fallback needs TLS.");
            if (version >= 2 && pathOrHost) return QCoreApplication::translate("Validation", "A path or Host header works only with HTTP/1.1.");
            return {};
        }

        QString Http3Utls(bool utls)
        {
            return utls ? QCoreApplication::translate("Validation", "uTLS is not used with HTTP/3.") : QString();
        }

        QString HttpRotationVersion(int version, const QString &interval)
        {
            const auto ns = Validation::ParseDurationNs(interval);
            if (version != 1 || !ns || *ns == 0) return {};
            return QCoreApplication::translate("Validation", "Connection rotation needs HTTP/2 or HTTP/3.");
        }
    }

    namespace {
        const QStringList kHttpVersions = {"0", "1", "2", "3"};
    }

    bool http::HasHostHeader() const
    {
        for (qsizetype i = 0; i + 1 < headers.size(); i += 2) {
            if (headers[i].compare(QLatin1String("host"), Qt::CaseInsensitive) == 0) return true;
        }
        return false;
    }

    bool http::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        username = url.userName();
        password = url.password();

        // v2rayN base64s "user:pass" into the username; a plain name like "user" is valid base64 too.
        if (password.isEmpty() && !username.isEmpty()) {
            QString decoded = DecodeB64IfValid(username);
            if (decoded.contains(':')) {
                username = SubStrBefore(decoded, ":");
                password = SubStrAfter(decoded, ":");
            }
        }

        // Some providers set only the password (http://:token@host); username must equal it.
        if (username.isEmpty() && !password.isEmpty()) {
            username = password;
        }

        if (query.hasQueryItem("path")) path = query.queryItemValue("path", QUrl::FullyDecoded);
        if (const auto raw = query.queryItemValue("headers"); !raw.isEmpty()) {
            // A comma inside a name or value stays escaped in the PrettyDecoded value, so items decode after the split.
            headers.clear();
            for (const auto& item : raw.split(',')) headers << QUrl::fromPercentEncoding(item.toUtf8());
            if (headers.size() % 2 != 0) {
                ParseDiag::Warn("headers", QCoreApplication::translate("Validation", "The headers must alternate names and values separated by commas, for example User-Agent,curl, so they were ignored."));
                headers.clear();
            }
        }
        if (url.scheme() == "https" || query.queryItemValue("security", QUrl::FullyDecoded) == "tls")
        {
            tls->ParseFromLink(link);
            tls->enabled = true; // force enable in case scheme is https and no security queryValue is set
        }
        if (server_port == 0) server_port = tls->enabled ? 443 : 80;
        return true;
    }
    bool http::ParseFromJson(const QJsonObject& object)
    {
        if (object.empty() || object["type"] != "http") return false;
        outbound::ParseFromJson(object);
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("path")) path = object["path"].toString();
        if (object.contains("headers") && object["headers"].isObject()) headers = jsonObjectToQStringList(object["headers"].toObject());
        if (object.contains("version")) {
            const auto value = QString::number(object["version"].toInt());
            if (!ParseDiag::Active() || AcceptOptional("version", Validation::OneOf(value, kHttpVersions), value)) version = value.toInt();
        }
        if (object.contains("disable_version_fallback")) disable_version_fallback = object["disable_version_fallback"].toBool();
        if (object.contains("connection_rotation_interval")) {
            const auto value = object["connection_rotation_interval"].toString().trimmed();
            if (!ParseDiag::Active() || AcceptOptional("connection_rotation_interval", Validation::Duration(value), value)) connection_rotation_interval = value;
        }
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        return true;
    }
    bool http::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "http") return false;
        outbound::ParseFromClash(object);
        username = QString::fromStdString(object.username);
        password = QString::fromStdString(object.password);
        for (const auto& [key, value] : object.headers) headers << QString::fromStdString(key) << QString::fromStdString(value);

        tls->ParseFromClash(object, object.tls);
        return true;
    }
    QString http::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setScheme(tls->enabled ? "https" : "http");
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);
        if (!username.isEmpty()) url.setUserName(username);
        if (!password.isEmpty()) url.setPassword(password);
        if (!path.isEmpty()) query.addQueryItem("path", queryText(path));
        // Bare commas separate the items, so a comma inside one goes out as %2C.
        if (!headers.empty()) {
            QStringList items;
            for (auto item : headers) items << item.replace('%', "%25").replace(',', "%2C");
            query.addQueryItem("headers", items.join(','));
        }
        mergeUrlQuery(query, tls->ExportToLink());
        mergeUrlQuery(query, outbound::ExportToLink());
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }
    QJsonObject http::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "http";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!path.isEmpty()) object["path"] = path;
        if (auto headerObj = qStringListToJsonObject(headers); !headerObj.isEmpty()) object["headers"] = headerObj;
        if (version != 0) object["version"] = version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        if (!connection_rotation_interval.isEmpty()) object["connection_rotation_interval"] = connection_rotation_interval;
        if (auto tlsObj = tls->ExportToJson(); !tlsObj.isEmpty()) object["tls"] = tlsObj;
        return object;
    }
    BuildResult http::Build()
    {
        QJsonObject object;
        object["type"] = "http";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!path.isEmpty()) object["path"] = path;
        if (auto headerObj = qStringListToJsonObject(headers); !headerObj.isEmpty()) object["headers"] = headerObj;
        if (version != 0) object["version"] = version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        if (!connection_rotation_interval.isEmpty() && version != 1) object["connection_rotation_interval"] = connection_rotation_interval;
        const auto tlsResult = tls->Build();
        if (!tlsResult.error.isEmpty()) return {{}, tlsResult.error};
        auto tlsObject = tlsResult.object;
        // HTTP/3 dials through qtls, which refuses a uTLS or REALITY config on every connection.
        if (version == 3) {
            tlsObject.remove("utls");
            tlsObject.remove("reality");
        }
        if (!tlsObject.isEmpty()) object["tls"] = tlsObject;
        return {object, ""};
    }

    QString http::DisplayType()
    {
        return "HTTP";
    }

    void http::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        if (auto message = Checks::HttpAuth(username, password); !message.isEmpty())
            issues.append({Validation::Severity::Warning, "password", message});
        const auto versionText = QString::number(version);
        if (auto message = Validation::OneOf(versionText, kHttpVersions); !message.isEmpty())
            issues.append({Validation::Severity::Error, "version", message, versionText});
        if (auto message = Checks::HttpVersion(version, disable_version_fallback, tls->enabled, !path.isEmpty() || HasHostHeader()); !message.isEmpty())
            issues.append({Validation::Severity::Error, "version", message, versionText});
        if (auto message = Validation::Duration(connection_rotation_interval); !message.isEmpty())
            issues.append({Validation::Severity::Error, "connection_rotation_interval", message, connection_rotation_interval});
        // Build leaves it out for HTTP/1.1, so an import keeps the profile; the editor refuses it.
        else if (auto versionMessage = Checks::HttpRotationVersion(version, connection_rotation_interval); !versionMessage.isEmpty())
            issues.append({Validation::Severity::Warning, "connection_rotation_interval", versionMessage, connection_rotation_interval});
        if (auto message = Checks::Http3Utls(version == 3 && tls->utls->enabled && !tls->utls->fingerPrint.isEmpty()); !message.isEmpty())
            issues.append({Validation::Severity::Warning, "tls.utls.fingerprint", message, tls->utls->fingerPrint});
    }
}


