#include "include/configs/outbounds/trojan.h"

#include <QCoreApplication>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    bool Trojan::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        const auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        // subconverter writes the password unescaped, so QUrl splits it at its first ':'.
        password = url.password().isEmpty() ? url.userName() : url.userName() + ':' + url.password();
        if (server_port == 0) server_port = 443;
        if (query.hasQueryItem("pbk") && !query.queryItemValue("pqv", QUrl::FullyDecoded).trimmed().isEmpty()) {
            ParseDiag::Error("pqv", QCoreApplication::translate("Validation", "sing-box cannot verify the REALITY ML-DSA-65 key, and ignoring it would weaken the server check. Throne runs %1 only on sing-box.").arg("Trojan"));
            return false;
        }
        tls->ParseFromLink(link);
        // subconverter and trojan-gfw links leave security out; the core then takes the server address as the SNI.
        if (!tls->enabled && query.queryItemValue("security", QUrl::FullyDecoded).trimmed().isEmpty()) tls->enabled = true;
        transport->ParseFromLink(link);
        // subconverter's only WebSocket marker; mihomo sends the SNI as the Host, the core the server address.
        if (const auto ws = query.queryItemValue("ws", QUrl::FullyDecoded); !query.hasQueryItem("type") && (ws == "1" || ws == "true")) {
            transport->type = "ws";
            if (query.hasQueryItem("wspath")) transport->path = query.queryItemValue("wspath", QUrl::FullyDecoded);
            if (!query.hasQueryItem("host")) transport->host = tls->server_name;
            transport->TakeWsEarlyData();
        }
        multiplex->ParseFromLink(link);
        // Xray reads vcn only under TLS.
        ReportXrayOnlyLinkKeys(query, XrayOnlyLinkLayer::Tcp, tls->enabled && !tls->reality->enabled ? QStringList{} : QStringList{"vcn"});
        const auto linkType = SingBoxTransportType(query.queryItemValue("type", QUrl::FullyDecoded));
        const bool rawHttp = (linkType.isEmpty() || linkType == "tcp" || linkType == "raw") && query.queryItemValue("headerType", QUrl::FullyDecoded) == "http";
        // sing-box's http transport sends h2 over TLS, which a raw-header server does not answer.
        if (rawHttp && transport->type == "http" && tls->enabled) {
            ParseDiag::Error("", QCoreApplication::translate("Validation", "sing-box cannot send the raw TCP HTTP header over TLS, and Throne runs %1 only on sing-box.").arg("Trojan"));
        }
        return true;
    }
    bool Trojan::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "trojan") return false;
        outbound::ParseFromJson(object);
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("network")) network = ParseDiag::Active() ? ImportOutboundNetwork(object["network"]) : object["network"].toString();
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        if (object.contains("transport")) transport->ParseFromJson(object["transport"].toObject());
        if (object.contains("multiplex")) multiplex->ParseFromJson(object["multiplex"].toObject());
        return true;
    }
    bool Trojan::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "trojan" || clash::ReportTlsWrapper(object, "Trojan")) return false;
        outbound::ParseFromClash(object);
        password = QString::fromStdString(object.password);
        // Only an explicit udp: false turns UDP off; see clash::Proxies::has_udp.
        if (!object.udp && object.has_udp) network = "tcp";

        tls->ParseFromClash(object);
        tls->enabled = true;
        transport->ParseFromClash(object);
        multiplex->ParseFromClash(object);
        return true;
    }
    QString Trojan::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setHost(server);
        url.setPort(server_port);
        url.setScheme("trojan");
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);
        url.setUserName(password);
        // A link without security comes back with TLS on.
        if (tls->enabled) mergeUrlQuery(query, tls->ExportToLink());
        else query.addQueryItem("security", "none");
        if (!transport->type.isEmpty()) mergeUrlQuery(query, transport->ExportToLink(tls->enabled));
        // An explicit multiplex Off goes out as mux=false.
        mergeUrlQuery(query, multiplex->ExportToLink());
        mergeUrlQuery(query, outbound::ExportToLink());
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }
    QJsonObject Trojan::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "trojan";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!password.isEmpty()) object["password"] = password;
        if (!network.isEmpty()) object["network"] = network;
        if (auto tlsObj = tls->ExportToJson(); !tlsObj.isEmpty()) object["tls"] = tlsObj;
        if (auto transportObj = transport->ExportToJson(); !transportObj.isEmpty()) object["transport"] = transportObj;
        if (auto muxObj = multiplex->ExportToJson(); !muxObj.isEmpty()) object["multiplex"] = muxObj;
        return object;
    }
    BuildResult Trojan::Build()
    {
        QJsonObject object;
        object["type"] = "trojan";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!password.isEmpty()) object["password"] = password;
        if (!network.isEmpty()) object["network"] = network;
        const auto tlsResult = tls->Build();
        if (!tlsResult.error.isEmpty()) return {{}, tlsResult.error};
        if (!tlsResult.object.isEmpty()) object["tls"] = TlsForTransport(tlsResult.object, transport->type);
        const auto transportResult = transport->Build();
        if (!transportResult.error.isEmpty()) return {{}, transportResult.error};
        if (!transportResult.object.isEmpty()) object["transport"] = TransportForTls(transportResult.object, tlsResult.object);
        const auto muxResult = multiplex->Build();
        if (!muxResult.error.isEmpty()) return {{}, muxResult.error};
        if (!muxResult.object.isEmpty()) object["multiplex"] = muxResult.object;
        return {object, ""};
    }

    QString Trojan::DisplayType()
    {
        return "Trojan";
    }

    void Trojan::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        if (auto message = Validation::Required(password); !message.isEmpty()) issues.append({Validation::Severity::Error, "password", message});
        if (auto message = Validation::OneOf(network, outboundNetworks); !message.isEmpty()) issues.append({Validation::Severity::Error, "network", message, network});
    }
}


