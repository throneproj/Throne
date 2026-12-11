#pragma once

#include "include/configs/common/Outbound.h"

namespace Configs
{
    namespace Checks {
        // SOCKS4 sends only a user ID, and SOCKS5 sends the password only together with a user name.
        QString SocksAuth(int version, const QString &username, const QString &password);
    }

    class socks : public outbound
    {
        public:
        QString username;
        QString password;
        int version = 5;
        // With version 4: SOCKS4a, the server resolves host names (plain SOCKS4 makes the core resolve them).
        bool socks4a = false;
        bool uot = false;
        // 1 or 2; 0 is the core's default, 2.
        int uot_version = 0;
        // tcp or udp restricts the outbound to that network; empty carries both.
        QString network;
        // The core dials the current default network's gateway on server_port; the server address goes unused.
        bool use_gateway = false;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        QString DisplayAddress() override;
        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        bool ServerAddressOptional() override { return use_gateway; }

        void Validate(Validation::Issues &issues) override;
    };
}
