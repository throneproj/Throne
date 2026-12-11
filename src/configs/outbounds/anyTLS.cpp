#include "include/configs/outbounds/anyTLS.h"

#include <QCoreApplication>
#include <QUrlQuery>
#include <include/global/Utils.hpp>
#include <limits>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        void anyTlsImportDuration(const QString& key, const QString& raw, QString& field)
        {
            const QString value = raw.trimmed();
            if (AcceptOptional(key, Validation::Duration(value), value)) field = value;
        }

        void anyTlsDropFastOpen(DialFields& dial)
        {
            dial.tcp_fast_open = false;
        }

        void anyTlsImportMetadata(const QString& key, const QString& raw, QString& field)
        {
            const QString value = raw.trimmed();
            if (AcceptOptional(key, Checks::AnyTlsClientMetadata(value), value)) field = value;
        }

        // Sub-Store writes Clash keys with some or all of their '-' turned into '_'.
        std::optional<QString> anyTlsQueryValue(const QUrlQuery& query, const QString& key)
        {
            for (const auto& [name, value] : query.queryItems(QUrl::FullyDecoded)) {
                if (QString(name).replace('-', '_') == key) return value;
            }
            return std::nullopt;
        }
    }

    namespace Checks {
        QString AnyTlsClientMetadata(const QString &text) {
            if (!text.contains(u'\n') && !text.contains(u'\r')) return {};
            return QCoreApplication::translate("Validation", "Must not contain line breaks.");
        }
    }

    bool anyTLS::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        anyTlsDropFastOpen(*dialFields);
        password = url.userName();

        if (server_port == 0) server_port = 443;

        for (const auto& [key, field] : {std::pair{QStringLiteral("idle_session_check_interval"), &idle_session_check_interval},
                                         std::pair{QStringLiteral("idle_session_timeout"), &idle_session_timeout}}) {
            auto value = anyTlsQueryValue(query, key);
            if (!value) continue;
            *value = value->trimmed();
            // Sub-Store copies Clash's whole seconds without a unit.
            if (const auto seconds = Validation::ToInt(*value); seconds && *seconds >= 0) value->append(u's');
            anyTlsImportDuration(key, *value, *field);
        }
        if (const auto value = anyTlsQueryValue(query, "min_idle_session")) {
            const auto text = value->trimmed();
            if (AcceptOptional("min_idle_session", Validation::Int(text, 0, std::numeric_limits<int>::max()), text)) min_idle_session = text.toInt();
        }
        if (const auto value = anyTlsQueryValue(query, "client_metadata")) anyTlsImportMetadata("client_metadata", *value, client_metadata);

        tls->ParseFromLink(link);
        tls->enabled = true; // anyTLS always uses tls

        return true;
    }

    bool anyTLS::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "anytls") return false;
        outbound::ParseFromJson(object);
        if (object.contains("password")) password = object["password"].toString();
        // Stored values load as they are; only an import drops a malformed one.
        const auto readDuration = [&object](const QString& key, QString& field) {
            if (!object.contains(key)) return;
            if (ParseDiag::Active()) anyTlsImportDuration(key, object[key].toString(), field);
            else field = object[key].toString();
        };
        readDuration("idle_session_check_interval", idle_session_check_interval);
        readDuration("idle_session_timeout", idle_session_timeout);
        if (object.contains("min_idle_session")) min_idle_session = object["min_idle_session"].toInt();
        if (object.contains("client_metadata")) {
            if (ParseDiag::Active()) anyTlsImportMetadata("client_metadata", object["client_metadata"].toString(), client_metadata);
            else client_metadata = object["client_metadata"].toString();
        }
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        if (ParseDiag::Active()) anyTlsDropFastOpen(*dialFields);
        return true;
    }

    bool anyTLS::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "anytls") return false;
        // mihomo can wrap the TLS layer in these, and such a server takes nothing else.
        const char* wrapper = object.has_shadow_tls_opts ? "shadow-tls-opts" : object.has_restls_opts ? "restls-opts" : object.has_jls_opts ? "jls-opts" : nullptr;
        if (wrapper != nullptr) {
            ParseDiag::Error(wrapper, QCoreApplication::translate("Validation", "AnyTLS inside ShadowTLS, Restls or JLS is not supported."));
            return false;
        }
        outbound::ParseFromClash(object);
        password = QString::fromStdString(object.password);
        if (object.idle_session_check_interval > 0) idle_session_check_interval = QString::number(object.idle_session_check_interval) + "s";
        if (object.idle_session_timeout > 0) idle_session_timeout = QString::number(object.idle_session_timeout) + "s";
        if (object.min_idle_session > 0) min_idle_session = object.min_idle_session;
        anyTlsImportMetadata("client-metadata", QString::fromStdString(object.client_metadata), client_metadata);

        tls->ParseFromClash(object);
        tls->enabled = true;
        return true;
    }

    QString anyTLS::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setScheme("anytls");
        url.setUserName(password);
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        if (!idle_session_check_interval.isEmpty()) query.addQueryItem("idle_session_check_interval", queryText(idle_session_check_interval));
        if (!idle_session_timeout.isEmpty()) query.addQueryItem("idle_session_timeout", queryText(idle_session_timeout));
        // 0 is written too: a missing key reads back as the app default of 5, not the core's 0.
        if (min_idle_session >= 0) query.addQueryItem("min_idle_session", QString::number(min_idle_session));
        
        mergeUrlQuery(query, tls->ExportToLink());
        mergeUrlQuery(query, outbound::ExportToLink());
        
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject anyTLS::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "anytls";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!password.isEmpty()) object["password"] = password;
        if (!idle_session_check_interval.isEmpty()) object["idle_session_check_interval"] = idle_session_check_interval;
        if (!idle_session_timeout.isEmpty()) object["idle_session_timeout"] = idle_session_timeout;
        if (min_idle_session >= 0) object["min_idle_session"] = min_idle_session;
        if (!client_metadata.isEmpty()) object["client_metadata"] = client_metadata;
        object["tls"] = tls->ExportToJson();
        return object;
    }

    BuildResult anyTLS::Build()
    {
        QJsonObject object;
        object["type"] = "anytls";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        // The core refuses to start an AnyTLS outbound with tcp_fast_open.
        object.remove("tcp_fast_open");
        if (!password.isEmpty()) object["password"] = password;
        if (!idle_session_check_interval.isEmpty()) object["idle_session_check_interval"] = idle_session_check_interval;
        if (!idle_session_timeout.isEmpty()) object["idle_session_timeout"] = idle_session_timeout;
        if (min_idle_session > 0) object["min_idle_session"] = min_idle_session;
        if (!client_metadata.isEmpty()) object["client_metadata"] = client_metadata;
        const auto tlsResult = tls->Build();
        if (!tlsResult.error.isEmpty()) return {{}, tlsResult.error};
        object["tls"] = tlsResult.object;
        return {object, ""};
    }

    QString anyTLS::DisplayType()
    {
        return "AnyTLS";
    }

    void anyTLS::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        if (auto message = Validation::Required(password); !message.isEmpty()) issues.append({Severity::Error, "password", message});
        if (auto message = Validation::Duration(idle_session_check_interval); !message.isEmpty())
            issues.append({Severity::Error, "idle_session_check_interval", message, idle_session_check_interval});
        if (auto message = Validation::Duration(idle_session_timeout); !message.isEmpty())
            issues.append({Severity::Error, "idle_session_timeout", message, idle_session_timeout});
        if (auto message = Checks::AnyTlsClientMetadata(client_metadata); !message.isEmpty())
            issues.append({Severity::Error, "client_metadata", message});
    }
}
