#pragma once

#include <QList>
#include <QString>

class QFileInfo;

namespace Configs::NodeState {
    // The core's tailscaleStateDirectory and netbirdStateDirectory, relative to its working directory (the config folder). It
    // falls back to these, and accepts no other folder than Folder() below them.
    inline constexpr auto kTailscaleRoot = "tailscale";
    inline constexpr auto kNetBirdRoot = "netbird";

    // Where a profile's node keeps its keys.
    QString Folder(const char* root, int profileId);

    bool IsLink(const QFileInfo& info);

    // For deleted profiles, of any type; a folder the running core still uses waits for Tidy at the next launch.
    void Remove(const QList<int>& profileIds);

    // At startup, before any core runs: drops deleted profiles' folders.
    void Tidy();
}
