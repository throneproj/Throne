#pragma once

#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    namespace Checks {
        // The core sends Proxy-Authorization only when a user name is set.
        QString HttpAuth(const QString &username, const QString &password);
        QString HttpVersion(int version, bool disableFallback, bool tls, bool pathOrHost);
        QString Http3Utls(bool utls);
        // The core refuses connection_rotation_interval with HTTP/1.1.
        QString HttpRotationVersion(int version, const QString &interval);
    }

    class http : public outbound
    {
        public:
        QString username;
        QString password;
        QString path;
        QStringList headers;
        // 0 is HTTP/2 over TLS with HTTP/1.1 fallback, or HTTP/1.1 with a path, a Host header or no TLS.
        int version = 0;
        bool disable_version_fallback = false;
        QString connection_rotation_interval;
        std::shared_ptr<TLS> tls = std::make_shared<TLS>();

        bool HasTLS() override {
            return true;
        }

        std::shared_ptr<TLS> GetTLS() override {
            return tls;
        }

        bool DropsReality() override {
            return version == 3;
        }

        bool HasHostHeader() const;

        bool DialsTcp() const { return version != 3 || !disable_version_fallback; }

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;

        void Validate(Validation::Issues &issues) override;
    };
}
