#pragma once
#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    // sing-sstp's own preference when auth_methods is empty.
    inline const QStringList kSSTPAuthMethods = {"eap-tls", "mschapv2", "eap-mschapv2", "peap", "eap-md5", "mschap", "chap", "pap"};

    class sstp : public outbound
    {
        public:
        QString host;
        QString username;
        QString password;
        QString identity;
        // Empty: every method the credentials allow.
        QStringList auth_methods;
        bool mppe = false;
        int mtu = 0;
        // Any of these makes Build() emit eap_tls, and the inner TLS then stops reusing the outer one's verification.
        QStringList client_certificate;
        QStringList client_key;
        QString eap_server_name;
        QStringList eap_certificate;
        bool eap_insecure = false;
        std::shared_ptr<TLS> tls = std::make_shared<TLS>();

        // Throne-only, never sent to the core.
        bool only_advertised_routes = false;
        QString tunnel_dns = kTunnelDnsPrefer;

        sstp()
        {
            server_port = 443;
            tls->enabled = true;
        }

        bool HasTLS() override { return true; }

        bool MustTLS() override { return true; }

        std::shared_ptr<TLS> GetTLS() override { return tls; }

        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        QString DisplayType() override;
        bool IsEndpoint() override;
        bool SupportsCredentialStrip() const override;
        void StripCredentials() override;
        void Validate(Validation::Issues& issues) override;

        // Shares the TLS and dial objects, which the editors only read.
        std::shared_ptr<sstp> DetachedCopy() const { return std::make_shared<sstp>(*this); }
    };

    namespace Checks {
        QString SSTPMtu(const QString& text);
        QString SSTPAuthMethods(const sstp& profile);
    }
}
