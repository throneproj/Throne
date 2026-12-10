#pragma once
#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    class sstp : public outbound
    {
        public:
        QString username;
        QString password;
        std::shared_ptr<TLS> tls = std::make_shared<TLS>();

        sstp()
        {
            server_port = 443;
            tls->enabled = true;
        }

        bool HasTLS() override {
            return true;
        }

        bool MustTLS() override {
            return true;
        }

        std::shared_ptr<TLS> GetTLS() override {
            return tls;
        }

        // The core dials 443 when the port is 0.
        bool ServerPortOptional() override {
            return true;
        }

        bool IsEndpoint() override {
            return true;
        }

        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;
    };
}
