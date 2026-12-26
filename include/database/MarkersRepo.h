#pragma once

#include "Database.h"

#include <QString>

namespace Configs {
    // "migration.*" marks a data migration as applied, "notice.*" a warning dismissed for good.
    namespace Markers {
        inline constexpr auto TunPrivateRangesIPv6 = "migration.tun_private_ranges_ipv6";
        inline constexpr auto DefaultIpLists = "migration.default_ip_lists";
        inline constexpr auto DefaultResolverLists = "migration.default_resolver_lists";
        inline constexpr auto WarpMasqueRanges = "migration.warp_masque_ranges";
        inline constexpr auto TorPsiphonLeftovers = "migration.tor_psiphon_leftovers";
        inline constexpr auto RetiredScanKinds = "migration.retired_scan_kinds";
        inline constexpr auto RetiredWarpScans = "migration.retired_warp_scans";
        inline constexpr auto ListSeedsNov2026 = "migration.list_seeds_2026_11";
        inline constexpr auto SimpleDownload5mb = "migration.simple_dl_url_5mb";
        inline constexpr auto UrlTestTimeout5s = "migration.url_test_timeout_5s";
        inline constexpr auto TailscaleStatePerProfile = "migration.tailscale_state_per_profile";
        inline constexpr auto DefguardDevices = "migration.defguard_devices";
    }

    class MarkersRepo {
    private:
        Database &db;

        void createTables() const;

    public:
        explicit MarkersRepo(Database &database);

        [[nodiscard]] bool IsMarked(const QString &key) const;

        void Mark(const QString &key);
    };
}
