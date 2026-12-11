#include "include/configs/outbounds/vmess.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // The core matches security names exactly.
        QString vmessImportSecurity(const QString &raw)
        {
            const QString value = raw.trimmed().toLower();
            if (value.isEmpty()) return QStringLiteral("auto");
            if (vmessSecurity.contains(value)) return value;
            ParseDiag::Warn("security", QCoreApplication::translate("Validation", "Unknown security, so auto was used. Use auto, none, zero, aes-128-gcm, chacha20-poly1305 or aes-128-cfb."), raw.trimmed());
            return QStringLiteral("auto");
        }

        // Throne's own links write none for the empty encoding.
        QString vmessImportPacketEncoding(const QString &raw)
        {
            const QString value = raw.trimmed();
            if (value == "none") return {};
            if (vPacketEncoding.contains(value)) return value;
            ParseDiag::Warn("packet_encoding", QCoreApplication::translate("Validation", "Unknown packet encoding, so none was used. Use packetaddr or xudp."), value);
            return {};
        }

        // The TLS::ExportToLink items the V2RayN fields already carry; the rest travels in throneExtra.
        const QStringList v2rayNTlsKeys = {"security", "sni", "allowInsecure", "alpn", "cs", "fp"};

        // Panels write these V2RayN keys with their share-link spelling and meaning.
        const QStringList v2rayNLinkTlsKeys = {"sni", "alpn", "fp", "cs", "pcs", "pinSHA256", "ech", "pbk", "sid"};

        // sing-box's http transport sends h2 over TLS, which a raw-header server does not answer.
        void reportRawHttpOverTls()
        {
            ParseDiag::Error("", QCoreApplication::translate("Validation", "sing-box cannot send the raw TCP HTTP header over TLS, and Throne runs %1 only on sing-box.").arg("VMess"));
        }

        void reportRealityPqv()
        {
            ParseDiag::Error("pqv", QCoreApplication::translate("Validation", "sing-box cannot verify the REALITY ML-DSA-65 key, and ignoring it would weaken the server check. Throne runs %1 only on sing-box.").arg("VMess"));
        }

        // Generators write some V2RayN values as numbers, lists or (fm) objects.
        QString v2rayNText(const QJsonValue& value)
        {
            if (value.isObject()) return QJsonObject2QString(value.toObject(), true);
            if (!value.isArray()) return value.toVariant().toString().trimmed();
            QStringList items;
            for (const auto& item : value.toArray()) items << item.toVariant().toString().trimmed();
            return items.join(',');
        }
    }

    bool vmess::ParseFromLink(const QString& link)
    {
        // Try V2RayN format first (base64 encoded JSON); some generators append #name or use the URL-safe alphabet.
        const QString payload = SubStrBefore(SubStrAfter(link, "vmess://"), "#");
        QString linkN = DecodeB64IfValid(payload);
        if (linkN.isEmpty()) linkN = DecodeB64IfValid(payload, QByteArray::Base64UrlEncoding);
        if (!linkN.isEmpty()) {
            auto objN = QString2QJsonObject(linkN);
            if (!objN.isEmpty()) {
                uuid = objN["id"].toString();
                server = toAceHost(objN["add"].toString());
                server_port = objN["port"].toVariant().toInt();
                name = objN["ps"].toString();
                alter_id = objN["aid"].toVariant().toInt();
                
                QString net = SingBoxTransportType(objN["net"].toString());
                if (net == "raw") net = "tcp";
                const bool rawHttp = (net.isEmpty() || net == "tcp") && objN["type"].toString() == "http";
                if (net == "h2" || rawHttp) net = "http";
                transport->type = net;
                transport->host = objN["host"].toString();
                if (net == "grpc") transport->service_name = objN["path"].toString();
                else transport->path = objN["path"].toString();
                if (rawHttp) {
                    transport->method = "GET";
                    transport->path = transport->path.section(',', 0, 0, QString::SectionSkipEmpty).trimmed();
                }
                transport->TakeWsEarlyData();

                QString scy = objN["scy"].toString();
                if (!scy.isEmpty()) security = vmessImportSecurity(scy);

                const QString tlsMode = objN["tls"].toString().trimmed().toLower();
                const bool reality = tlsMode == "reality";
                if (!tlsMode.isEmpty() && tlsMode != "tls" && tlsMode != "none" && !reality) {
                    ParseDiag::Error("tls", QCoreApplication::translate("Validation", "Unsupported TLS mode; a VMess link can use only tls, reality or none."), objN["tls"].toString().trimmed());
                }
                if (tlsMode == "tls" || reality) {
                    if (reality && !v2rayNText(objN.value("pbk")).isEmpty() && !v2rayNText(objN.value("pqv")).isEmpty()) {
                        reportRealityPqv();
                        return false;
                    }
                    QUrlQuery tlsQuery;
                    tlsQuery.addQueryItem("security", reality ? "reality" : "tls");
                    for (const auto& key : v2rayNLinkTlsKeys) {
                        if (const auto value = v2rayNText(objN.value(key)); !value.isEmpty()) tlsQuery.addQueryItem(key, queryLiteral(value));
                    }
                    const auto insecure = v2rayNText(objN.contains("insecure") ? objN.value("insecure") : objN.value("allowInsecure"));
                    if (insecure == "1" || insecure == "true") tlsQuery.addQueryItem("allowInsecure", "1");
                    tls->ParseFromLink("vmess://x@127.0.0.1:1?" + tlsQuery.toString(QUrl::FullyEncoded));
                }
                QUrlQuery xrayOnlyQuery;
                for (const auto& key : {QStringLiteral("fm"), QStringLiteral("finalmask"), QStringLiteral("vcn")}) {
                    // Xray checks certificate names only under TLS.
                    if (key == "vcn" && tlsMode != "tls") continue;
                    if (const auto value = v2rayNText(objN.value(key)); !value.isEmpty()) xrayOnlyQuery.addQueryItem(key, queryLiteral(value));
                }
                ReportXrayOnlyLinkKeys(xrayOnlyQuery, XrayOnlyLinkLayer::Tcp);

                // throneExtra holds what the V2RayN schema cannot; the dummy authority only satisfies QUrl.
                const auto extra = objN["throneExtra"].toString();
                const QUrlQuery extraQuery(extra);
                if (!extra.isEmpty()) {
                    const QString extraLink = "vmess://x@127.0.0.1:1?" + extra;
                    transport->ParseFromLink(extraLink);
                    multiplex->ParseFromLink(extraLink);
                    // Only under the V2RayN tls switch, so the extra never turns TLS on by itself.
                    if (tls->enabled) tls->ParseFromLink(extraLink);
                    dialFields->ParseFromLink(extraLink);
                    if (extraQuery.hasQueryItem("globalPadding")) global_padding = extraQuery.queryItemValue("globalPadding", QUrl::FullyDecoded) == "true";
                    if (extraQuery.hasQueryItem("authenticatedLength")) authenticated_length = extraQuery.queryItemValue("authenticatedLength", QUrl::FullyDecoded) == "true";
                    if (extraQuery.hasQueryItem("packetEncoding")) packet_encoding = vmessImportPacketEncoding(extraQuery.queryItemValue("packetEncoding", QUrl::FullyDecoded));
                }
                // The extra's own serviceName was reported by its parse.
                if (transport->type == "grpc" && !extraQuery.hasQueryItem("serviceName")) ReportGrpcCustomPath(transport->service_name, "path");

                if (rawHttp && transport->type == "http" && tls->enabled) reportRawHttpOverTls();
                return !(uuid.isEmpty() || server.isEmpty());
            }
        }
        
        // Standard VMess URL format
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        uuid = url.userName();
        if (server_port == 0) server_port = 443;

        security = vmessImportSecurity(query.queryItemValue("encryption", QUrl::FullyDecoded));

        transport->ParseFromLink(link);

        if (query.hasQueryItem("pbk") && !query.queryItemValue("pqv", QUrl::FullyDecoded).trimmed().isEmpty()) {
            reportRealityPqv();
            return false;
        }
        tls->ParseFromLink(link);

        multiplex->ParseFromLink(link);
        // Xray reads vcn only under TLS.
        ReportXrayOnlyLinkKeys(query, XrayOnlyLinkLayer::Tcp, tls->enabled && !tls->reality->enabled ? QStringList{} : QStringList{"vcn"});

        if (query.hasQueryItem("alterId")) alter_id = query.queryItemValue("alterId", QUrl::FullyDecoded).toInt();
        if (query.hasQueryItem("globalPadding")) global_padding = query.queryItemValue("globalPadding", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("authenticatedLength")) authenticated_length = query.queryItemValue("authenticatedLength", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("packetEncoding")) packet_encoding = vmessImportPacketEncoding(query.queryItemValue("packetEncoding", QUrl::FullyDecoded));

        const auto linkType = SingBoxTransportType(query.queryItemValue("type", QUrl::FullyDecoded));
        const bool rawHttp = (linkType.isEmpty() || linkType == "tcp" || linkType == "raw") && query.queryItemValue("headerType", QUrl::FullyDecoded) == "http";
        if (rawHttp && transport->type == "http" && tls->enabled) reportRawHttpOverTls();
        return !(uuid.isEmpty() || server.isEmpty());
    }

    bool vmess::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "vmess") return false;
        outbound::ParseFromJson(object);
        if (object.contains("uuid")) uuid = object["uuid"].toString();
        if (object.contains("security")) security = object["security"].toString();
        if (object.contains("alter_id")) alter_id = object["alter_id"].toInt();
        if (object.contains("alter-id")) alter_id = object["alter-id"].toInt();
        if (object.contains("global_padding")) global_padding = object["global_padding"].toBool();
        if (object.contains("global-padding")) global_padding = object["global-padding"].toBool();
        if (object.contains("authenticated_length")) authenticated_length = object["authenticated_length"].toBool();
        if (object.contains("packet_encoding")) packet_encoding = object["packet_encoding"].toString();
        if (object.contains("network")) network = ParseDiag::Active() ? ImportOutboundNetwork(object["network"]) : object["network"].toString();
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        if (object.contains("transport")) transport->ParseFromJson(object["transport"].toObject());
        if (object.contains("multiplex")) multiplex->ParseFromJson(object["multiplex"].toObject());
        if (ParseDiag::Active()) {
            security = vmessImportSecurity(security);
            packet_encoding = vmessImportPacketEncoding(packet_encoding);
        }
        return true;
    }

    bool vmess::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "vmess" || clash::ReportTlsWrapper(object, "VMess")) return false;
        outbound::ParseFromClash(object);
        uuid = QString::fromStdString(object.uuid);
        if (!object.cipher.empty()) security = vmessImportSecurity(QString::fromStdString(object.cipher));
        alter_id = object.alterId;
        global_padding = object.global_padding;
        authenticated_length = object.authenticated_length;
        // mihomo: xudp, from the flag or the encoding, wins over packetaddr, from the packet-addr flag, packetaddr or packet.
        if (const auto encoding = QString::fromStdString(object.packet_encoding).trimmed(); object.xudp || encoding == "xudp") packet_encoding = "xudp";
        else if (object.packet_addr || encoding == "packetaddr" || encoding == "packet") packet_encoding = "packetaddr";
        else packet_encoding = vmessImportPacketEncoding(encoding);
        // Only an explicit udp: false turns UDP off; see clash::Proxies::has_udp.
        if (!object.udp && object.has_udp) network = "tcp";

        tls->ParseFromClash(object, object.tls);
        transport->ParseFromClash(object);
        multiplex->ParseFromClash(object);
        // Only network: http (http-opts) sets a method; h2-opts is the real HTTP/2 transport.
        if (tls->enabled && transport->type == "http" && !transport->method.isEmpty()) reportRawHttpOverTls();
        return true;
    }

    QString vmess::ExportToLink()
    {
        const bool rawHttp = transport->type == "http" && !tls->enabled;
        const auto network = transport->type.isEmpty() || transport->type == "tcp" || rawHttp
                                 ? QStringLiteral("tcp")
                                 : transport->type == "http" ? QStringLiteral("h2") : transport->type;
        const auto path = network == "grpc" ? transport->service_name : transport->path;

        // What the V2RayN schema has no room for; other clients ignore the unknown key.
        QUrlQuery extra;
        mergeUrlQuery(extra, transport->ExportToLink(tls->enabled));
        mergeUrlQuery(extra, multiplex->ExportToLink());
        if (global_padding) extra.addQueryItem("globalPadding", "true");
        if (authenticated_length) extra.addQueryItem("authenticatedLength", "true");
        if (packet_encoding != "xudp") {
            extra.addQueryItem("packetEncoding", packet_encoding.isEmpty() ? "none" : queryText(packet_encoding));
        }
        for (const auto& item : QUrlQuery(tls->ExportToLink()).queryItems()) {
            if (!v2rayNTlsKeys.contains(item.first)) extra.addQueryItem(item.first, item.second);
        }
        mergeUrlQuery(extra, outbound::ExportToLink());

        QJsonObject object{
            {"v", "2"},
            {"ps", name},
            {"add", server},
            {"port", QString::number(server_port)},
            {"id", uuid},
            {"aid", QString::number(alter_id)},
            {"scy", security.isEmpty() ? QStringLiteral("auto") : security},
            {"net", network},
            {"type", rawHttp ? QStringLiteral("http") : QStringLiteral("none")},
            {"host", transport->host},
            {"path", path},
            {"tls", tls->enabled ? QStringLiteral("tls") : QString()},
            {"sni", tls->server_name},
            {"alpn", tls->alpn.join(',')},
            {"fp", tls->utls->fingerPrint},
        };
        if (!tls->cipher_suites.isEmpty()) object["cs"] = tls->cipher_suites.join(':');
        if (tls->insecure) object["allowInsecure"] = QStringLiteral("1");
        if (!extra.isEmpty()) object["throneExtra"] = extra.toString(QUrl::FullyEncoded);
        const auto payload = QJsonDocument(object).toJson(QJsonDocument::Compact).toBase64();
        return QStringLiteral("vmess://") + QString::fromLatin1(payload);
    }

    QJsonObject vmess::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "vmess";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!uuid.isEmpty()) object["uuid"] = uuid;
        if (security != "auto") object["security"] = security;
        if (alter_id > 0) object["alter_id"] = alter_id;
        if (global_padding) object["global_padding"] = global_padding;
        if (authenticated_length) object["authenticated_length"] = authenticated_length;
        object["packet_encoding"] = packet_encoding;
        if (!network.isEmpty()) object["network"] = network;
        if (auto tlsObj = tls->ExportToJson(); !tlsObj.isEmpty()) object["tls"] = tlsObj;
        if (auto transportObj = transport->ExportToJson(); !transportObj.isEmpty()) object["transport"] = transportObj;
        if (auto muxObj = multiplex->ExportToJson(); !muxObj.isEmpty()) object["multiplex"] = muxObj;
        return object;
    }

    BuildResult vmess::Build()
    {
        QJsonObject object;
        object["type"] = "vmess";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!uuid.isEmpty()) object["uuid"] = uuid;
        if (security != "auto") object["security"] = security;
        if (alter_id > 0) object["alter_id"] = alter_id;
        if (global_padding) object["global_padding"] = global_padding;
        if (authenticated_length) object["authenticated_length"] = authenticated_length;
        object["packet_encoding"] = packet_encoding;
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

    QString vmess::DisplayType()
    {
        return "VMess";
    }

    void vmess::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        if (auto message = Validation::Required(uuid); !message.isEmpty()) issues.append({Severity::Error, "uuid", message});
        if (auto message = Validation::OneOf(security, vmessSecurity); !message.isEmpty()) issues.append({Severity::Error, "security", message, security});
        if (auto message = Validation::OneOf(packet_encoding, vPacketEncoding); !message.isEmpty())
            issues.append({Severity::Error, "packet_encoding", message, packet_encoding});
        if (auto message = Validation::OneOf(network, outboundNetworks); !message.isEmpty()) issues.append({Severity::Error, "network", message, network});
    }

    SecurityInfo vmess::GetSecurity()
    {
        auto info = outbound::GetSecurity();
        // Encrypted, but VMess without TLS still counts as insecure; a no-op cipher stays Raw.
        if (info.level == SecurityLevel::None && security != "none" && security != "zero") {
            info.label = QObject::tr("Insecure");
            info.level = SecurityLevel::Weak;
        }
        return info;
    }
}
