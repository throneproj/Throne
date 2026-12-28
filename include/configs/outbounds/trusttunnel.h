#pragma once
#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    class trusttunnel : public outbound
    {
        public:
        QString username;
        QString password;
        QString congestion_control;
        QString custom_sni;
        QString client_random;
        QString client_random_auth_key;
        bool health_check = false;
        bool quic = false;
        std::shared_ptr<TLS> tls = std::make_shared<TLS>();

        bool HasTLS() override {
            return true;
        }

        bool MustTLS() override {
            return true;
        }

        std::shared_ptr<TLS> GetTLS() override {
            return tls;
        }

        bool DropsReality() override {
            return quic;
        }

        bool ParseFromDeepLink(const QString& payload);
        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        // An official client tls_profile (chrome, safari, okhttp...) as the nearest uTLS fingerprint; false when unknown.
        bool ApplyTlsProfile(const QString& profile);
        // The subscription URL (tag 0x0E) of an official tt://?<payload> deep link, credentials included; empty otherwise.
        static QString DeepLinkSubscription(const QString& link);
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;
        void Validate(Validation::Issues& issues) override;
    };

    // sing-trusttunnel quic.go: cubic and reno are distinct, every other name (and an unknown one) is BBR.
    inline const QStringList trustTunnelCongestionControls = {"", "bbr", "cubic", "reno", "bbr_standard", "bbr2", "bbr_variant"};

    // The official client's TLS profiles in deep-link code order (tag 0x10).
    inline const QStringList trustTunnelTlsProfiles = {"chrome", "chrome_canary", "safari", "firefox", "okhttp", "openssl", "boringssl"};

    namespace Checks {
        // hex prefix[/mask], 1 to 32 bytes, the mask as long as the prefix.
        QString TrustTunnelClientRandom(const QString& text);
        QString TrustTunnelClientRandomAuthKey(const QString& text);
        QString TrustTunnelClientRandomPair(bool clientRandom, bool authKey);
        // The auth key is derived from the exact SNI on the wire, so that SNI must be a domain sent as is.
        QString TrustTunnelClientRandomAuthKeySni(bool disableSni, bool mixedCaseSni, const QString& serverName);
        QString TrustTunnelCredentials(const QString& username, const QString& password);
        // client_random (set or derived from the auth key) and custom_sni against the TLS settings; a QUIC build drops uTLS and REALITY.
        QString TrustTunnelTlsConflict(bool clientRandom, bool customSni, bool quic, bool ech, bool reality, bool disableSni,
                                       const QString& utlsFingerprint);
    }
}
