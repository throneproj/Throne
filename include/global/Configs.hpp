#pragma once

#include "Const.hpp"
#include "Utils.hpp"
#include "include/database/DatabaseManager.h"

#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace API {
    struct PrivilegeInfo;
}

namespace Configs {
    void initDB(const std::string& dbPath);

    QString FindCoreRealPath();

    // Whether the core is privileged for Tun and the kill switch: euid 0 or the Tun capabilities (Linux/macOS), an elevated token
    // (Windows). Unless cached, a blocking RPC to the connected core; false while none answers. Windows: true at once in an
    // elevated Throne, whose core inherits its token.
    bool IsAdmin(bool forceRenew=false);

    // The cached IsAdmin answer without an RPC; empty while unknown. Windows: also true in an elevated Throne. Main thread.
    std::optional<bool> KnownAdmin();

    // Caches an answer IsAdmin would have fetched, such as the core's privilege probe. Main thread.
    void SetKnownAdmin(bool admin);

    // The core's last privilege report (the probe stores it next to SetKnownAdmin); empty while unknown. Main thread.
    std::optional<API::PrivilegeInfo> KnownCapabilities();

    void SetKnownCapabilities(const API::PrivilegeInfo &info);

    // Main thread, before refusing Tun on a cached tun_device == false (the device may appear while the core runs): asks the
    // connected core again within timeoutMs and updates both caches. No-op otherwise and on Windows.
    void RefreshStaleTunDevice(int timeoutMs);

    bool isSetuidSet(const std::string& path);

    // Set once at startup to the resolved data dir; before that GetBasePath() falls back to the old guess.
    void SetBasePath(const QString &path);

    QString GetBasePath();

    // The arguments with which another start uses this data dir. They go last: the word after -appdata is always taken as its folder.
    QStringList DataDirArguments();
} // namespace Configs

#define ROUTES_PREFIX_NAME QString("route_profiles")
#define ROUTES_PREFIX QString(ROUTES_PREFIX_NAME + "/")
