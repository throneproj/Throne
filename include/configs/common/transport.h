#pragma once
#include <QUrlQuery>
#include "include/configs/baseConfig.h"
#include "include/global/Validation.hpp"

namespace Configs
{
    // sing-box V2RayTransportOptions types; tcp (or empty) means no transport.
    inline const QStringList singBoxTransports = {"tcp", "ws", "httpupgrade", "http", "grpc", "quic"};

    // sing-box matches types exactly in lower case; websocket is Xray's alias, which share links and v2rayN JSON carry too.
    inline QString SingBoxTransportType(const QString& type)
    {
        const auto t = type.trimmed().toLower();
        return t == QLatin1String("websocket") ? QStringLiteral("ws") : t;
    }

    // sing-quic dials the quic transport with a std TLS config, which a uTLS one refuses: Build drops uTLS there.
    // REALITY keeps it, since it cannot run without uTLS; Validate refuses that profile.
    QJsonObject TlsForTransport(QJsonObject tls, const QString& transportType);

    // The built transport for the built TLS: sing-box ws sends the server address as the Host, Xray the SNI.
    QJsonObject TransportForTls(QJsonObject transport, const QJsonObject& tls);

    // Xray and mihomo dial a gRPC service name that starts with / as the request path, which sing-box cannot.
    void ReportGrpcCustomPath(const QString& serviceName, const QString& field);

    // sing-box's network restriction on VMess, VLESS and Trojan; empty carries both TCP and UDP.
    inline const QStringList outboundNetworks = {"", "tcp", "udp"};

    // A link that asks for Xray's raw TCP HTTP header, which sing-box can only imitate in plaintext.
    bool IsRawHttpLink(const QUrlQuery& query);

    namespace Checks {
        QString TransportType(const QString& type);
        // A warning: the Host header may carry a port; http takes a comma list.
        QString TransportHost(const QString& host, const QString& type);
        // tls: TLS is on; reality: the Reality key is set. utls is not an error: see QuicTransportUtls.
        QString QuicTransport(bool tls, bool utls, bool reality);
        // A warning: utls is the profile's own fingerprint (not unsafe), which TlsForTransport drops.
        QString QuicTransportUtls(bool utls);
    }

    class Transport : public baseConfig
    {
        public:
        QString type;

        // HTTP
        QString host;
        QString path;
        QString method;
        QStringList headers;
        QString idle_timeout;
        QString ping_timeout;

        // Websocket
        int max_early_data = 0;
        QString early_data_header_name;

        // gRPC
        QString service_name;
        bool permit_without_stream = false;

        // Moves Xray's early data, an ed item anywhere in a ws or httpupgrade path's query, into max_early_data.
        // sing-box would send the item escaped inside the path, which an Xray server refuses.
        void TakeWsEarlyData();

        // The host that ws, httpupgrade and http send; empty for the other types.
        QString SentHost() const;

        // The same for the link it was read from; for gRPC the authority, which sing-box cannot send.
        QString LinkHost(const QUrlQuery& query) const;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QString ExportToLink(bool tlsEnabled);
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        // See Checks::QuicTransport for the flags.
        void Validate(Validation::Issues& issues, bool tls, bool utls, bool reality);
    };

    // sing-box's http transport sends h2 over TLS, which a raw-header server does not answer.
    void ReportRawHttpOverTls(bool rawHttp, const Transport& transport, bool tls, const QString& protocol);
}
