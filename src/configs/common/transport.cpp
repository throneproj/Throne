#include "include/configs/common/transport.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <include/global/Utils.hpp>

#include "include/configs/common/utils.h"
#include "include/configs/ParseDiagnostics.h"

namespace Configs {
    namespace {
        void takeSingBoxEarlyData(QString& path, int& maxEarlyData, QString& headerName)
        {
            if (TakePathEarlyData(path, maxEarlyData) && maxEarlyData > 0) headerName = kXrayEarlyDataHeader;
        }

        // A node that names no network gets the one whose options it holds.
        QString clashNetwork(const clash::Proxies& object)
        {
            if (!object.network.empty()) return QString::fromStdString(object.network);
            if (!object.ws_opts.path.empty()) return QStringLiteral("ws");
            if (!object.grpc_opts.grpc_service_name.empty()) return QStringLiteral("grpc");
            if (!object.h2_opts.path.empty()) return QStringLiteral("h2");
            if (!object.http_opts.method.empty()) return QStringLiteral("http");
            return QStringLiteral("tcp");
        }
    }

    void Transport::TakeWsEarlyData()
    {
        if (type == "ws" || type == "httpupgrade") takeSingBoxEarlyData(path, max_early_data, early_data_header_name);
    }

    bool IsRawHttpLink(const QUrlQuery& query)
    {
        const auto type = SingBoxTransportType(query.queryItemValue("type", QUrl::FullyDecoded));
        return (type.isEmpty() || type == "tcp" || type == "raw") && query.queryItemValue("headerType", QUrl::FullyDecoded) == "http";
    }

    void ReportRawHttpOverTls(bool rawHttp, const Transport& transport, bool tls, const QString& protocol)
    {
        if (!rawHttp || transport.type != "http" || !tls) return;
        ParseDiag::Error("", QCoreApplication::translate("Validation", "sing-box cannot send the raw TCP HTTP header over TLS, and Throne runs %1 only on sing-box.").arg(protocol));
    }

    bool Transport::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        const auto linkType = SingBoxTransportType(query.queryItemValue("type", QUrl::FullyDecoded));
        const bool rawHttp = IsRawHttpLink(query);
        if (query.hasQueryItem("type")) type = linkType == "raw" ? QStringLiteral("tcp") : linkType;
        if (rawHttp || type == "h2") {
            type = "http";
            method = "GET";
        }
        if (query.hasQueryItem("host")) host = query.queryItemValue("host", QUrl::FullyDecoded).trimmed();
        if (query.hasQueryItem("path")) path = query.queryItemValue("path", QUrl::FullyDecoded);
        // the raw header's server accepts any of its comma-listed paths, while sing-box sends exactly one
        if (rawHttp) path = path.section(',', 0, 0, QString::SectionSkipEmpty).trimmed();
        ReadChecked(query, "method", method, Validation::Rules::HttpToken());
        if (query.hasQueryItem("headers")) headers = ReadLinkHeaders(query);
        if (type == "ws") MoveHostHeader(headers, host);
        ReadChecked(query, "idle_timeout", idle_timeout, Validation::Rules::Duration());
        ReadChecked(query, "ping_timeout", ping_timeout, Validation::Rules::Duration());
        ReadQueryInt(query, "max_early_data", max_early_data);
        if (query.hasQueryItem("early_data_header_name")) early_data_header_name = query.queryItemValue("early_data_header_name", QUrl::FullyDecoded);
        if (type == "ws" || type == "httpupgrade") {
            // Older Throne links of Xray profiles carry the length under this key; other clients can name another header beside it.
            int xrayLength = 0;
            ReadQueryInt(query, "ed", xrayLength);
            if (xrayLength > 0) {
                max_early_data = xrayLength;
                const auto header = query.queryItemValue("eh", QUrl::FullyDecoded).trimmed();
                early_data_header_name = header.isEmpty() ? QString(kXrayEarlyDataHeader) : header;
            }
        }
        if (query.hasQueryItem("serviceName")) service_name = query.queryItemValue("serviceName", QUrl::FullyDecoded);
        ReadQueryFlag(query, "permit_without_stream", permit_without_stream);
        TakeWsEarlyData();
        if (type == "grpc") ReportGrpcCustomPath(service_name, "serviceName");
        return true;
    }
    bool Transport::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty()) return false;
        if (object.contains("type")) type = SingBoxTransportType(object["type"].toString());
        if (object.contains("host")) {
            host = object["host"].isArray() ? QJsonArray2QListString(object["host"].toArray()).join(',') : object["host"].toString();
        }
        if (object.contains("path")) path = object["path"].toString();
        ReadChecked(object, "method", method, Validation::Rules::HttpToken(), "transport.");
        if (object.contains("headers") && object["headers"].isObject()) {
            headers = jsonObjectToQStringList(object["headers"].toObject());
            if (type == "ws") MoveHostHeader(headers, host);
        }
        ReadChecked(object, "idle_timeout", idle_timeout, Validation::Rules::Duration(), "transport.");
        ReadChecked(object, "ping_timeout", ping_timeout, Validation::Rules::Duration(), "transport.");
        if (object.contains("max_early_data")) max_early_data = object["max_early_data"].toInt();
        if (object.contains("early_data_header_name")) early_data_header_name = object["early_data_header_name"].toString();
        if (object.contains("service_name")) service_name = object["service_name"].toString();
        if (object.contains("permit_without_stream")) permit_without_stream = object["permit_without_stream"].toBool();
        TakeWsEarlyData();
        return true;
    }
    bool Transport::ParseFromClash(const clash::Proxies& object)
    {
        const auto network = clashNetwork(object);
        if (network == "ws") {
            if (object.ws_opts.v2ray_http_upgrade) {
                type = "httpupgrade";
            } else {
                type = "ws";
                early_data_header_name = QString::fromStdString(object.ws_opts.early_data_header_name);
                max_early_data = object.ws_opts.max_early_data;
            }
            ReadClashWsHeaders(object, headers, host);
            path = QString::fromStdString(object.ws_opts.path);
            TakeWsEarlyData();
            return true;
        }
        if (network == "grpc") {
            type = "grpc";
            // mihomo dials /GunService/Tun without a name, sing-box would dial //Tun.
            service_name = object.grpc_opts.grpc_service_name.empty() ? QStringLiteral("GunService") : QString::fromStdString(object.grpc_opts.grpc_service_name);
            ReportGrpcCustomPath(service_name, "grpc-opts.grpc-service-name");
            return true;
        }
        if (network == "h2") {
            type = "http";
            if (!object.h2_opts.host.empty()) {
                host = QString::fromStdString(object.h2_opts.host[0]);
            }
            path = QString::fromStdString(object.h2_opts.path);
            return true;
        }
        if (network == "http") {
            type = "http";
            for (const auto& [key, values] : object.http_opts.headers) {
                if (host.isEmpty() && !values.empty() && QString::fromStdString(key).compare(QLatin1String("host"), Qt::CaseInsensitive) == 0) {
                    host = QString::fromStdString(values[0]);
                }
            }
            if (!object.http_opts.path.empty()) {
                path = QString::fromStdString(object.http_opts.path[0]);
            }
            // mihomo sends GET without a method, sing-box would send PUT.
            method = QString::fromStdString(object.http_opts.method).trimmed();
            if (method.isEmpty()) method = QStringLiteral("GET");
            return true;
        }
        if (network != "tcp") {
            ParseDiag::Warn("network", QCoreApplication::translate("Validation", "Unknown network, so no transport is used. Use tcp, ws, http, h2 or grpc."), network);
        }
        return false;
    }
    QString Transport::ExportToLink()
    {
        return ExportToLink(true);
    }
    QString Transport::ExportToLink(bool tlsEnabled)
    {
        QUrlQuery query;
        if (type.isEmpty() || type == "tcp") return "";
        // plaintext, the http transport is the raw HTTP header on the wire; other clients read type=http as h2
        if (type == "http" && !tlsEnabled) {
            query.addQueryItem("type", "tcp");
            query.addQueryItem("headerType", "http");
        } else {
            query.addQueryItem("type", type);
        }
        if (!host.isEmpty()) query.addQueryItem("host", queryText(host));
        if (!path.isEmpty()) query.addQueryItem("path", queryText(path));
        if (!method.isEmpty()) query.addQueryItem("method", queryText(method));
        if (!headers.isEmpty()) query.addQueryItem("headers", queryText(headers.join("|")));
        if (!idle_timeout.isEmpty()) query.addQueryItem("idle_timeout", queryText(idle_timeout));
        if (!ping_timeout.isEmpty()) query.addQueryItem("ping_timeout", queryText(ping_timeout));
        if (max_early_data > 0) query.addQueryItem("max_early_data", QString::number(max_early_data));
        if (!early_data_header_name.isEmpty()) query.addQueryItem("early_data_header_name", queryText(early_data_header_name));
        if (!service_name.isEmpty()) query.addQueryItem("serviceName", queryText(service_name));
        if (permit_without_stream) query.addQueryItem("permit_without_stream", "true");
        return query.toString(QUrl::FullyEncoded);
    }
    QJsonObject Transport::ExportToJson()
    {
        QJsonObject object;
        if (type.isEmpty() || type == "tcp") return object;
        if (!type.isEmpty()) object["type"] = type;
        // A path typed in the editor may still carry the ed item.
        auto exportPath = path;
        auto earlyData = max_early_data;
        auto earlyDataHeader = early_data_header_name;
        if (type == "ws" || type == "httpupgrade") takeSingBoxEarlyData(exportPath, earlyData, earlyDataHeader);
        if (!exportPath.isEmpty()) object["path"] = exportPath;
        if (earlyData > 0) object["max_early_data"] = earlyData;
        if (!earlyDataHeader.isEmpty()) object["early_data_header_name"] = earlyDataHeader;
        if (!method.isEmpty()) object["method"] = method;
        if (!headers.isEmpty()) {
            object["headers"] = qStringListToJsonObject(headers);
        }
        if (!host.isEmpty()) {
            if (type == "http" || type == "httpupgrade") object["host"] = toAceHost(host);
            if (type == "ws") {
                auto headersObj = object["headers"].isObject() ? object["headers"].toObject() : QJsonObject();
                headersObj["Host"] = toAceHost(host);
                object["headers"] = headersObj;
            }
        }
        if (!idle_timeout.isEmpty()) object["idle_timeout"] = idle_timeout;
        if (!ping_timeout.isEmpty()) object["ping_timeout"] = ping_timeout;
        if (!service_name.isEmpty()) object["service_name"] = service_name;
        if (permit_without_stream) object["permit_without_stream"] = true;
        return object;
    }
    QJsonObject Transport::ExportIdentity()
    {
        QJsonObject object;
        if (type.isEmpty() || type == "tcp") return object;
        object["type"] = type;
        return object;
    }
    BuildResult Transport::Build()
    {
        auto object = ExportToJson();
        // value(), never operator[]: the mutable operator[] inserts a null entry for a missing key
        if (const auto exported = object.value("host").toString(); type == "http" && exported.contains(',')) {
            auto hosts = exported.split(',', Qt::SkipEmptyParts);
            for (auto& item : hosts) item = item.trimmed();
            object["host"] = QListStr2QJsonArray(hosts);
        }
        // The core decodes each type strictly, so a key kept from another type in the editor would refuse to start.
        static const QHash<QString, QStringList> transportKeys = {
            {"http", {"host", "path", "method", "headers", "idle_timeout", "ping_timeout"}},
            {"ws", {"path", "headers", "max_early_data", "early_data_header_name"}},
            {"quic", {}},
            {"grpc", {"service_name", "idle_timeout", "ping_timeout", "permit_without_stream"}},
            {"httpupgrade", {"host", "path", "headers"}},
        };
        if (const auto keys = transportKeys.constFind(type); keys != transportKeys.constEnd()) {
            for (const auto& key : object.keys()) {
                if (key != "type" && !keys->contains(key)) object.remove(key);
            }
        }
        return {object, ""};
    }

    namespace Checks {
        QString TransportType(const QString& type)
        {
            const auto t = type.trimmed();
            if (t.isEmpty() || singBoxTransports.contains(t)) return {};
            return QCoreApplication::translate("Validation", "sing-box does not support the transport \"%1\". Use ws, httpupgrade, http, grpc or quic.").arg(t);
        }

        QString TransportHost(const QString& host, const QString& type)
        {
            return HostHeader(host, type == "http");
        }

        QString QuicTransport(bool tls, bool /*utls*/, bool reality)
        {
            if (!tls) return QCoreApplication::translate("Validation", "The QUIC transport needs TLS. Set Security to tls.");
            if (reality) return QCoreApplication::translate("Validation", "Reality does not work with the QUIC transport. Clear the Reality key, or choose another transport.");
            return {};
        }

        QString QuicTransportUtls(bool utls)
        {
            if (!utls) return {};
            return QCoreApplication::translate("Validation", "uTLS is not used with the QUIC transport.");
        }
    }

    QJsonObject TlsForTransport(QJsonObject tls, const QString& transportType)
    {
        if (transportType == "quic" && !tls.contains("reality")) tls.remove("utls");
        return tls;
    }

    QJsonObject TransportForTls(QJsonObject transport, const QJsonObject& tls)
    {
        // REALITY's server name is the camouflage target, which Xray never sends as the Host.
        const auto serverName = tls.value("server_name").toString();
        if (transport.value("type").toString() != "ws" || !tls.value("enabled").toBool() || tls.contains("reality") || serverName.isEmpty()) return transport;
        auto headers = transport.value("headers").toObject();
        for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
            if (it.key().compare(QLatin1String("Host"), Qt::CaseInsensitive) == 0) return transport;
        }
        headers["Host"] = serverName;
        transport["headers"] = headers;
        return transport;
    }

    void ReportGrpcCustomPath(const QString& serviceName, const QString& field)
    {
        if (!serviceName.startsWith('/')) return;
        ParseDiag::Warn(field, QCoreApplication::translate("Validation", "sing-box cannot dial a custom gRPC path (a service name starting with /), so the connection will fail."), serviceName);
    }

    void Transport::Validate(Validation::Issues& issues, bool tls, bool utls, bool reality)
    {
        using Validation::Severity;
        const auto add = [&issues](Severity severity, const QString& field, const QString& message, const QString& value = {}) {
            if (!message.isEmpty()) issues.append({severity, field, message, value});
        };
        add(Severity::Error, "transport.type", Checks::TransportType(type), type);
        if (type == "http" || type == "ws" || type == "httpupgrade") add(Severity::Warning, "transport.host", Checks::TransportHost(host, type), host);
        if (type == "http") add(Severity::Warning, "transport.method", Validation::HttpToken(method), method);
        if (type == "http" || type == "grpc") {
            add(Severity::Error, "transport.idle_timeout", Validation::Duration(idle_timeout), idle_timeout);
            add(Severity::Error, "transport.ping_timeout", Validation::Duration(ping_timeout), ping_timeout);
        }
        if (type == "quic") {
            add(Severity::Error, "transport.type", Checks::QuicTransport(tls, utls, reality));
            if (tls && !reality) add(Severity::Warning, "tls.utls.fingerprint", Checks::QuicTransportUtls(utls));
        }
    }
}


