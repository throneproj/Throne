#pragma once

#include "include/configs/common/multiplex.h"
#include "include/configs/common/Outbound.h"

namespace Configs
{
    inline QStringList shadowsocksMethods = {"2022-blake3-aes-128-gcm", "2022-blake3-aes-256-gcm", "2022-blake3-chacha20-poly1305", "none", "aes-128-gcm", "aes-192-gcm", "aes-256-gcm", "chacha20-ietf-poly1305", "xchacha20-ietf-poly1305", "aes-128-ctr", "aes-192-ctr", "aes-256-ctr", "aes-128-cfb", "aes-192-cfb", "aes-256-cfb", "rc4-md5", "chacha20-ietf", "xchacha20"};
    inline QStringList shadowsocksPlugins = {"", "obfs-local", "v2ray-plugin"};

    // The plugin's name as the core registers it: simple-obfs and Clash's obfs are obfs-local, xray-plugin is v2ray-plugin.
    QString ShadowsocksPluginName(const QString &plugin);

    namespace Checks {
        // 2022 methods take ':'-separated base64 keys of the cipher's size; every other method but none needs a password.
        QString ShadowsocksPassword(const QString &method, const QString &password);

        // plugin_opts as the core's SIP003 parser reads them, plus the modes obfs-local and v2ray-plugin accept.
        QString ShadowsocksPluginOpts(const QString &plugin, const QString &opts);
    }

    class shadowsocks : public outbound
    {
        public:
        QString method;
        QString password;
        QString plugin;
        QString plugin_opts;
        bool uot = false;
        // 1 or 2; 0 is the core's default, 2.
        int uot_version = 0;
        // tcp or udp restricts the outbound to that network; empty carries both.
        QString network;
        std::shared_ptr<Multiplex> multiplex = std::make_shared<Multiplex>();

        bool HasMux() override {
            return true;
        }

        std::shared_ptr<Multiplex> GetMux() override {
            return multiplex;
        }

        // Validate warns instead: as the last hop behind ShadowTLS, the core never dials this address.
        bool ServerAddressOptional() override { return true; }

        bool ServerPortOptional() override { return true; }

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        bool ParseFromSIP008(const QJsonObject& object);
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        void Validate(Validation::Issues &issues) override;
    };
}
