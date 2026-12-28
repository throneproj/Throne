#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs
{
    // sing-box's post_quantum; empty turns it off.
    inline const QStringList kNetBirdPostQuantum = {"", "preferred", "required"};

    class netbird : public outbound
    {
        public:
        bool HasServerEndpoint() override { return false; }

        QString management_url = "https://api.netbird.io:443";
        // Empty: the node signs in through the browser.
        QString setup_key;
        QString hostname;
        // A network ID, or a peer's name, address or public key. Empty: the one the management server applies, if any.
        QString exit_node;
        QString pre_shared_key;
        QString post_quantum;
        QStringList extra_dns_labels;

        // Throne-only, never sent to the core.
        QString tunnel_dns = kTunnelDnsPrefer;

        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        // The keys the stored form and the core's config spell alike.
        QJsonObject Fields() const;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        void SetAddress(QString newAddr) override;
        QString GetAddress() override;
        QString DisplayAddress() override;
        QString DisplayType() override;
        SecurityInfo GetSecurity() override;
        bool IsEndpoint() override;
        bool SupportsCredentialStrip() const override;
        void StripCredentials() override;
        void Validate(Validation::Issues& issues) override;

        // The core's detour carries the management connection only; this sends relayed and direct peer traffic the same way.
        void DetourTraffic(QJsonObject& endpoint) const;
    };

    namespace Checks {
        QString NetBirdManagementUrl(const QString& text);
        QString NetBirdSetupKey(const QString& text);
        QString NetBirdPresharedKey(const QString& text);
    }
}
