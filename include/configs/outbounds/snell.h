#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs
{
    // The core has v4 and v6 clients; v5 servers take the v4 client, so Build() dials v5 as v4.
    inline QStringList snellVersions = {"4", "5", "6"};
    inline QStringList snellObfsModes = {"", "none", "http", "tls"};
    inline QStringList snellV6Modes = {"", "default", "unshaped", "unsafe-raw"};
    inline QStringList snellNetworks = {"", "tcp", "udp"};

    namespace Checks {
        // The core counts the user key in UTF-8 bytes.
        QString SnellUserKey(const QString &userkey);
        // A warning, not an error: the v6 mode has to match the server's.
        QString SnellModeWarning(const QString &mode);
    }

    class snell : public outbound
    {
        public:
        int version = 4;
        QString psk;
        QString userkey;
        bool reuse = false;
        QString network;
        // v4 only
        QString obfs_mode;
        QString obfs_host;
        // v6 only
        QString mode;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        void Validate(Validation::Issues &issues) override;
    };
}
