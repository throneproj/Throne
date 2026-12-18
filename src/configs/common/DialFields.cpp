#include "include/configs/common/DialFields.h"

#include <QCoreApplication>
#include <QUrlQuery>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        QString dialFieldsRule(const QString& key, const QString& value)
        {
            if (key.endsWith(QLatin1String("connect_timeout"))) return Validation::Duration(value);
            if (key.endsWith(QLatin1String("inet4_bind_address"))) return Checks::BindAddress4(value);
            return Checks::BindAddress6(value);
        }

        // The DialerOptions keys Throne has no field for that change how the server is reached; it sets the local knobs itself.
        void dialFieldsReportUnmodelled(const QJsonObject& object)
        {
            static const QStringList reported = {"detour", "tls_fragment"};
            // The core matches keys case-insensitively.
            QStringList dropped;
            for (const auto& key : object.keys()) {
                if (reported.contains(key, Qt::CaseInsensitive)) dropped << key.toLower();
            }
            if (dropped.isEmpty()) return;
            auto message = QCoreApplication::translate("Validation", "These dial options are not supported and were ignored: %1.").arg(dropped.join(", "));
            if (dropped.contains("detour")) {
                message += ' ' + QCoreApplication::translate("Validation", "To reach this server through another one, build a chain profile instead of a detour.");
            }
            ParseDiag::Warn(QString(), message);
        }
    }

    namespace Checks {
        QString BindAddress4(const QString& text)
        {
            return Validation::Cidr(text, Validation::Family::V4, true, Validation::Empty::Allowed);
        }

        QString BindAddress6(const QString& text)
        {
            const auto t = text.trimmed();
            if (const auto zone = t.indexOf('%'); zone > 0 && zone < t.size() - 1 && !t.mid(zone + 1).contains(':') && !t.contains('/')) {
                return Validation::Ip(t.left(zone), Validation::Family::V6);
            }
            return Validation::Cidr(t, Validation::Family::V6, true, Validation::Empty::Allowed);
        }
    }

    bool DialFields::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        if (query.hasQueryItem("reuse_addr")) reuse_addr = query.queryItemValue("reuse_addr", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("tcp_fast_open")) tcp_fast_open = query.queryItemValue("tcp_fast_open", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("tcp_multi_path")) tcp_multi_path = query.queryItemValue("tcp_multi_path", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("udp_fragment")) udp_fragment = query.queryItemValue("udp_fragment", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("quic_opener")) quic_opener = query.queryItemValue("quic_opener", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("bind_interface")) bind_interface = query.queryItemValue("bind_interface", QUrl::FullyDecoded);
        for (const auto& [key, target] : {std::pair{QStringLiteral("connect_timeout"), &connect_timeout},
                                          std::pair{QStringLiteral("inet4_bind_address"), &inet4_bind_address},
                                          std::pair{QStringLiteral("inet6_bind_address"), &inet6_bind_address}}) {
            if (!query.hasQueryItem(key)) continue;
            if (const auto value = query.queryItemValue(key, QUrl::FullyDecoded).trimmed(); AcceptOptional(key, dialFieldsRule(key, value), value)) *target = value;
        }
        return true;
    }
    bool DialFields::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty()) return false;

        // ParseFromJson is also the DB loader: only an import drops values.
        const bool importing = ParseDiag::Active();
        if (object.contains("reuse_addr")) reuse_addr = object["reuse_addr"].toBool();
        if (object.contains("tcp_fast_open")) tcp_fast_open = object["tcp_fast_open"].toBool();
        if (object.contains("tcp_multi_path")) tcp_multi_path = object["tcp_multi_path"].toBool();
        if (object.contains("udp_fragment")) udp_fragment = object["udp_fragment"].toBool();
        if (object.contains("quic_opener")) quic_opener = object["quic_opener"].toBool();
        if (object.contains("bind_interface")) bind_interface = object["bind_interface"].toString();
        for (const auto& [key, target] : {std::pair{QStringLiteral("connect_timeout"), &connect_timeout},
                                          std::pair{QStringLiteral("inet4_bind_address"), &inet4_bind_address},
                                          std::pair{QStringLiteral("inet6_bind_address"), &inet6_bind_address}}) {
            if (!object.contains(key)) continue;
            const auto value = object[key].toString().trimmed();
            if (!importing || AcceptOptional(key, dialFieldsRule(key, value), value)) *target = value;
        }
        if (importing) dialFieldsReportUnmodelled(object);
        return true;
    }
    QString DialFields::ExportToLink()
    {
        QUrlQuery query;
        if (reuse_addr) query.addQueryItem("reuse_addr", "true");
        if (!connect_timeout.isEmpty()) query.addQueryItem("connect_timeout", queryText(connect_timeout));
        if (tcp_fast_open) query.addQueryItem("tcp_fast_open", "true");
        if (tcp_multi_path) query.addQueryItem("tcp_multi_path", "true");
        if (udp_fragment) query.addQueryItem("udp_fragment", "true");
        if (quic_opener) query.addQueryItem("quic_opener", "true");
        if (!bind_interface.isEmpty()) query.addQueryItem("bind_interface", queryText(bind_interface));
        if (!inet4_bind_address.isEmpty()) query.addQueryItem("inet4_bind_address", queryText(inet4_bind_address));
        if (!inet6_bind_address.isEmpty()) query.addQueryItem("inet6_bind_address", queryText(inet6_bind_address));
        return query.toString();
    }
    QJsonObject DialFields::ExportToJson()
    {
        QJsonObject object;
        if (reuse_addr) object["reuse_addr"] = reuse_addr;
        if (!connect_timeout.isEmpty()) object["connect_timeout"] = connect_timeout;
        if (tcp_fast_open) object["tcp_fast_open"] = tcp_fast_open;
        if (tcp_multi_path) object["tcp_multi_path"] = tcp_multi_path;
        if (udp_fragment) object["udp_fragment"] = udp_fragment;
        if (quic_opener) object["quic_opener"] = quic_opener;
        if (!bind_interface.isEmpty()) object["bind_interface"] = bind_interface;
        if (!inet4_bind_address.isEmpty()) object["inet4_bind_address"] = inet4_bind_address;
        if (!inet6_bind_address.isEmpty()) object["inet6_bind_address"] = inet6_bind_address;
        return object;
    }
    BuildResult DialFields::Build()
    {
        return {ExportToJson(), ""};
    }

    void DialFields::Validate(Validation::Issues& issues)
    {
        for (const auto& [key, value] : {std::pair{QStringLiteral("connect_timeout"), connect_timeout},
                                         std::pair{QStringLiteral("inet4_bind_address"), inet4_bind_address},
                                         std::pair{QStringLiteral("inet6_bind_address"), inet6_bind_address}}) {
            if (const auto message = dialFieldsRule(key, value); !message.isEmpty()) issues.append({Validation::Severity::Error, key, message, value});
        }
    }
}


