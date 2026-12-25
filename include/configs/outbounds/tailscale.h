#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs
{
    class tailscale : public outbound
    {
        public:
        bool HasServerEndpoint() override { return false; }

        QString auth_key;
        QString control_url = "https://controlplane.tailscale.com";
        bool ephemeral = false;
        QString hostname;
        bool accept_routes = false;
        QString exit_node;
        bool exit_node_allow_lan_access = false;
        QStringList advertise_routes;
        bool advertise_exit_node = false;
        bool globalDNS = false;
        // 0: the nearest region.
        int derp_region = 0;
        // host or host:port.
        QStringList derp_servers;
        bool disable_control_derp_servers = false;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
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
        void Validate(Validation::Issues& issues) override;

        // The core's detour carries the control connection only; this sends relayed and direct peer traffic the same way.
        void DetourTraffic(QJsonObject& endpoint) const;
    };

    // A profile's node state, relative to the core's working directory (the config folder); the core accepts no other name.
    QString TailscaleStateFolder(int profileId);

    // For deleted profiles, of any type; a folder the running core still uses waits for TidyTailscaleState at the next launch.
    void RemoveTailscaleState(const QList<int>& profileIds);

    // At startup, before any core runs: gives the node all profiles shared to the oldest Tailscale profile once, drops deleted ones' folders.
    void TidyTailscaleState();

    namespace Checks {
        QString TailscaleControlUrl(const QString& text);
        // One advertised route: a prefix, and not the default route.
        QString TailscaleRoute(const QString& item);
        QString TailscaleExitNode(const QString& exitNode, bool advertiseExitNode);
        QString TailscaleDerpRegion(const QString& text);
        // A pinned region excludes own servers and ignoring the control server's.
        QString TailscaleDerpRegionUse(int region, bool ownServers, bool ignoreControlServers);
    }
}


