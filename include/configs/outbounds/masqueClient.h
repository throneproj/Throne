#pragma once
#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    namespace Checks {
        // sing-box masque.ParseTemplate: a leading '/', printable ASCII and simple {name} expressions.
        QString MasqueClientPath(const QString &text);
        QString MasqueClientMtu(const QString &text);
    }

    // A masque:// link whose headers carry an HTTP Basic sign-in; every other masque:// link is Cloudflare WARP.
    bool MasqueLinkIsGeneric(const QString &link);

    class masqueClient : public outbound
    {
        public:
        QString username;
        QString password;
        QString protocol;
        QString path;
        // Name, value pairs; the sign-in stays in username and password.
        QStringList headers;
        // 0 resolves to 3 in the core.
        int version = 0;
        bool disable_version_fallback = false;
        QString connection_rotation_interval;
        QString http2_connect_mode;
        bool capsule_include_context_id = true;
        // Empty: the server assigns them.
        QStringList address;
        int mtu = 0;

        std::shared_ptr<TLS> tls = std::make_shared<TLS>();
        std::shared_ptr<QUICFields> quic = std::make_shared<QUICFields>();

        masqueClient()
        {
            server_port = 443;
            tls->enabled = true;
        }

        bool HasTLS() override { return true; }

        bool MustTLS() override { return true; }

        bool HasQUIC() override { return true; }

        std::shared_ptr<TLS> GetTLS() override { return tls; }

        bool DropsReality() override { return true; }

        std::shared_ptr<QUICFields> GetQUIC() override { return quic; }

        // HTTP/3 dials through qtls, which takes neither uTLS nor REALITY.
        bool UsesQuic() const { return version == 0 || version == 3; }

        bool DialsTcp() const { return !UsesQuic() || !disable_version_fallback; }

        void Validate(Validation::Issues &issues) override;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;
        bool IsEndpoint() override;
    };
}
