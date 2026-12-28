#include "include/configs/outbounds/sudoku.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"
#include "include/configs/outbounds/http.h"

namespace Configs {
    namespace Checks {
        QString SudokuPaddingRate(const QString &rate)
        {
            const auto text = rate.trimmed();
            if (text.isEmpty()) return {};
            bool ok = false;
            const double value = text.toDouble(&ok);
            if (ok && value >= 0 && value <= 1) return {};
            return QCoreApplication::translate("Validation", "Must be a number from 0 to 1, for example 0.1.");
        }

        QString SudokuForceTls(const QString &udpMode, bool httpMask, bool tls)
        {
            if (!httpMask || tls || udpMode != kSudokuUdpForce) return {};
            return QCoreApplication::translate("Validation", "With the HTTP mask, everything over QUIC means HTTP/3, which needs TLS.");
        }
    }

    namespace {
        bool sudokuRefuseV1()
        {
            ParseDiag::Error("server-key", QCoreApplication::translate("Validation", "Only Sudoku v2 is supported; this profile is for v1."));
            return false;
        }

        QString sudokuNumberText(double value)
        {
            return QString::number(value, 'g', QLocale::FloatingPointShortest);
        }

        // tsudoku writes a parameter as JSON, or a string bare.
        QJsonValue sudokuLinkValue(const QUrlQuery& query, const QString& key)
        {
            const auto text = query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
            const auto items = QJsonDocument::fromJson('[' + text.toUtf8() + ']').array();
            return items.size() == 1 ? items.first() : QJsonValue(text);
        }

        void sudokuReadUdpMode(const QString& field, const QString& value, QString& target)
        {
            const auto text = value.trimmed();
            if (!text.isEmpty() && KeepOnImport(field, text, Validation::Rules::OneOf(sudokuUdpModes))) target = text;
        }

        void sudokuReadConnections(const QString& field, int value, int& target)
        {
            if (value > 0 && KeepOnImport(field, QString::number(value), Validation::Rules::Int(1, kSudokuMaxConnections))) target = value;
        }

        void sudokuReadPaddingRate(const QString& field, const QString& value, double& target)
        {
            const auto text = value.trimmed();
            if (KeepOnImport(field, text, Checks::SudokuPaddingRate)) target = text.toDouble();
        }
    }

    QString sudoku::DefaultHttpMaskHost() const
    {
        auto host = tls->enabled && !tls->server_name.isEmpty() ? toAceHost(tls->server_name) : server;
        return server_port == (tls->enabled ? 443 : 80) ? WrapIPV6Host(host) : ::DisplayAddress(host, server_port);
    }

    bool sudoku::ParseFromLink(const QString& link)
    {
        // v1 links are bare base64.
        if (!link.section(u'#', 0, 0).contains(u'@')) return sudokuRefuseV1();
        const QUrl url(link);
        if (!url.isValid()) return false;
        const QUrlQuery query(url.query(QUrl::FullyEncoded));

        outbound::ParseFromLink(link);
        server_public_key = url.userName().trimmed();
        private_key = url.password().trimmed();

        sudokuReadUdpMode("udp", sudokuLinkValue(query, "udp").toString(), udp_mode);
        sudokuReadConnections("conns", sudokuLinkValue(query, "conns").toInt(), connections);
        if (query.hasQueryItem("padding-rate")) sudokuReadPaddingRate("padding-rate", query.queryItemValue("padding-rate", QUrl::FullyDecoded), padding_rate);
        if (sudokuLinkValue(query, "low-entropy").toBool()) table_type = "prefer_entropy";
        return !query.hasQueryItem("httpht") || parseLinkHttpht(sudokuLinkValue(query, "httpht"));
    }

    // {"enable": true, "host": "https://cdn.example.com"}, where https turns TLS on. A link may leave the server to the host.
    bool sudoku::parseLinkHttpht(const QJsonValue& value)
    {
        const auto httpht = value.toObject();
        http_mask = httpht["enable"].toBool();
        const auto text = httpht["host"].toString().trimmed();
        if (!http_mask || text.isEmpty()) return true;
        if (const auto message = Validation::Url(text, {"http", "https"}); !message.isEmpty()) {
            ParseDiag::Error("httpht.host", message, text);
            return false;
        }
        const QUrl address(text);
        if (const auto path = address.path(); !path.isEmpty() && path != "/") {
            ParseDiag::Warn("httpht.host", QCoreApplication::translate("Validation", "The path of the HTTP mask address is not supported, so it was ignored."), path);
        }
        tls->enabled = address.scheme() == "https";
        const int port = address.port(tls->enabled ? 443 : 80);
        auto host = address.host(QUrl::FullyEncoded);
        if (server.isEmpty()) {
            server = host;
            server_port = port;
        }
        if (host != server || port != server_port) http_mask_host = address.port() > 0 ? ::DisplayAddress(host, port) : WrapIPV6Host(host);
        return true;
    }

    bool sudoku::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "sudoku") return false;
        outbound::ParseFromJson(object);
        if (object.contains("private_key")) private_key = object["private_key"].toString().trimmed();
        if (object.contains("server_public_key")) server_public_key = object["server_public_key"].toString().trimmed();
        sudokuReadUdpMode("udp_mode", object["udp_mode"].toString(), udp_mode);
        sudokuReadConnections("connections", object["connections"].toInt(), connections);
        if (object.contains("padding_rate")) sudokuReadPaddingRate("padding_rate", sudokuNumberText(object["padding_rate"].toDouble()), padding_rate);
        if (object.contains("table_type")) ReadChecked(object, "table_type", table_type, Validation::Rules::OneOf(sudokuTableTypes));
        if (table_type.isEmpty()) table_type = sudokuTableTypes.first();
        const auto mask = object["http_mask"].toObject();
        http_mask = mask["enabled"].toBool();
        http_mask_host = mask["host"].toString().trimmed();
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        return true;
    }

    bool sudoku::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "sudoku") return false;
        outbound::ParseFromClash(object);
        server_public_key = QString::fromStdString(object.server_key).trimmed();
        // mihomo takes an entry without it for v1.
        if (server_public_key.isEmpty()) return sudokuRefuseV1();
        private_key = QString::fromStdString(object.key).trimmed();
        sudokuReadUdpMode("udp-mode", QString::fromStdString(object.udp_mode), udp_mode);
        sudokuReadConnections("conns", object.conns, connections);
        sudokuReadPaddingRate("padding-rate", QString::fromStdString(object.padding_rate), padding_rate);
        if (auto table = QString::fromStdString(object.table_type).trimmed().toLower(); !table.isEmpty()) {
            if (table == "ascii" || table == "entropy") table.prepend("prefer_");
            if (KeepOnImport("table-type", table, Validation::Rules::OneOf(sudokuTableTypes))) table_type = table;
        }
        if (object.httpmask && !object.httpmask->disable) {
            http_mask = true;
            http_mask_host = QString::fromStdString(object.httpmask->host).trimmed();
            tls->enabled = object.httpmask->tls;
        }
        return true;
    }

    QString sudoku::ExportToLink()
    {
        QUrl url;
        url.setScheme("sudoku");
        url.setUserName(server_public_key);
        url.setPassword(private_key);
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        // tsudoku refuses a link with any other parameter, so TLS and dial options stay out.
        QUrlQuery query;
        if (udp_mode != kSudokuUdpOn) query.addQueryItem("udp", queryText(udp_mode));
        if (connections != 2) query.addQueryItem("conns", Int2String(connections));
        if (padding_rate != 0) query.addQueryItem("padding-rate", sudokuNumberText(padding_rate));
        if (table_type == "prefer_entropy") query.addQueryItem("low-entropy", "true");
        if (http_mask) {
            QJsonObject httpht{{"enable", true}};
            if (tls->enabled || !http_mask_host.isEmpty()) {
                httpht["host"] = (tls->enabled ? "https://" : "http://") + (http_mask_host.isEmpty() ? DefaultHttpMaskHost() : toAceHost(http_mask_host));
            }
            query.addQueryItem("httpht", queryText(QJsonObject2QString(httpht, true)));
        }
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject sudoku::fields() const
    {
        QJsonObject object;
        if (!private_key.isEmpty()) object["private_key"] = private_key;
        if (!server_public_key.isEmpty()) object["server_public_key"] = server_public_key;
        if (udp_mode != kSudokuUdpOn) object["udp_mode"] = udp_mode;
        if (connections != 2) object["connections"] = connections;
        if (padding_rate != 0) object["padding_rate"] = padding_rate;
        if (table_type != sudokuTableTypes.first()) object["table_type"] = table_type;
        if (http_mask) {
            QJsonObject mask{{"enabled", true}};
            if (!http_mask_host.isEmpty()) mask["host"] = toAceHost(http_mask_host);
            object["http_mask"] = mask;
        }
        return object;
    }

    QJsonObject sudoku::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "sudoku";
        mergeJsonObjects(object, outbound::ExportToJson());
        mergeJsonObjects(object, fields());
        // The core refuses TLS without the mask.
        if (http_mask) {
            if (const auto tlsObject = tls->ExportToJson(); !tlsObject.isEmpty()) object["tls"] = tlsObject;
        }
        return object;
    }

    QJsonObject sudoku::ExportIdentity()
    {
        auto object = outbound::ExportIdentity();
        if (http_mask) object["http_mask"] = true;
        else object.remove("tls");
        return object;
    }

    BuildResult sudoku::Build()
    {
        QJsonObject object;
        object["type"] = "sudoku";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        mergeJsonObjects(object, fields());
        if (http_mask) {
            const auto tlsResult = tls->Build();
            // It fails only on REALITY.
            if (!tlsResult.error.isEmpty() && !DropsReality()) return {{}, tlsResult.error};
            auto tlsObject = tlsResult.object;
            if (udp_mode == kSudokuUdpForce) {
                tlsObject.remove("utls");
                tlsObject.remove("reality");
            }
            if (!tlsObject.isEmpty()) object["tls"] = tlsObject;
        }
        return {object, ""};
    }

    QString sudoku::DisplayType()
    {
        return "Sudoku";
    }

    void sudoku::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        const auto add = [&issues](Severity severity, const QString& field, const QString& message, const QString& value = {}) {
            if (!message.isEmpty()) issues.append({severity, field, message, value});
        };
        add(Severity::Error, "private_key", Validation::Base64Key(private_key, 32, true, false));
        add(Severity::Error, "server_public_key", Validation::Base64Key(server_public_key, 32, true, false));
        add(Severity::Error, "udp_mode", Validation::OneOf(udp_mode, sudokuUdpModes), udp_mode);
        add(Severity::Error, "connections", Validation::Int(QString::number(connections), 1, kSudokuMaxConnections), QString::number(connections));
        add(Severity::Error, "padding_rate", Checks::SudokuPaddingRate(sudokuNumberText(padding_rate)), sudokuNumberText(padding_rate));
        add(Severity::Error, "table_type", Validation::OneOf(table_type, sudokuTableTypes), table_type);
        if (!http_mask) {
            if (tls->enabled) add(Severity::Warning, "tls", QCoreApplication::translate("Validation", "TLS is used only with the HTTP mask, so it is ignored."));
            return;
        }
        add(Severity::Error, "http_mask.host", Checks::HostHeader(http_mask_host, false), http_mask_host);
        add(Severity::Error, "udp_mode", Checks::SudokuForceTls(udp_mode, http_mask, tls->enabled), udp_mode);
        if (tls->enabled) {
            add(Severity::Warning, "tls.utls.fingerprint",
                Checks::Http3Utls(udp_mode == kSudokuUdpForce && tls->utls->enabled && !tls->utls->fingerPrint.isEmpty()), tls->utls->fingerPrint);
        }
    }

    SecurityInfo sudoku::GetSecurity()
    {
        // The session is encrypted and authenticated by the keys, with or without TLS around it.
        return {QObject::tr("Encrypted"), udp_mode == kSudokuUdpForce ? "QUIC" : http_mask ? "HTTP" : "", SecurityLevel::Secure};
    }
}
