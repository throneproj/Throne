#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs
{
    inline constexpr auto kIKEv2AuthPsk = "psk";
    inline constexpr auto kIKEv2AuthEapMschapv2 = "eap_mschapv2";
    inline constexpr auto kIKEv2AuthCertificate = "certificate";
    inline constexpr auto kIKEv2AuthEapTls = "eap_tls";

    class ikev2 : public outbound
    {
        public:
        // Empty means udp.
        QString transport;
        // Throne-only: the one method Build() emits, the core refuses more than one.
        QString auth = kIKEv2AuthEapMschapv2;
        QString pre_shared_key;
        QString username;
        QString password;
        // Certificate and EAP-TLS share the pair; Build() puts it at the top level or inside eap_tls.
        QStringList client_certificate;
        QStringList client_key;
        QString eap_identity;
        QString eap_server_name;
        QStringList eap_certificate;
        QString local_id;
        QString remote_id;
        QStringList certificate;

        int nat_traversal_port = 0;
        bool tcp_fallback = false;
        int tcp_fallback_port = 0;
        QStringList ike_proposals;
        QStringList esp_proposals;
        QString post_quantum;
        int mtu = 0;
        QString dpd_interval;
        QString ike_lifetime;
        QString child_lifetime;

        // Throne-only, never sent to the core.
        bool only_advertised_routes = true;
        QString tunnel_dns = kTunnelDnsPrefer;

        ikev2()
        {
            server_port = 500;
        }

        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayAddress() override;
        QString DisplayType() override;
        SecurityInfo GetSecurity() override;
        bool IsEndpoint() override;
        bool SupportsCredentialStrip() const override;
        void StripCredentials() override;
        void Validate(Validation::Issues& issues) override;

        // The core picks the transport's own default, 500 or 4500.
        bool ServerPortOptional() override { return true; }

        QString GetPort() override { return server_port > 0 ? QString::number(server_port) : QString(); }

        static int DefaultPort(const QString& transport);

        std::shared_ptr<ikev2> DetachedCopy() const { return std::make_shared<ikev2>(*this); }
    };

    namespace Checks {
        // sing-ikev2 parseProposal: '-' separated algorithm names.
        QString IKEv2Proposal(const QString& text, bool ike);
        // Warning: sha1, modp1024 and prfsha1, which the core only takes when named.
        QString IKEv2LegacyProposal(const QString& text);
        QString IKEv2Identity(const QString& text);
        QString IKEv2PostQuantum(const ikev2& profile);
    }
}
