#pragma once

#include <QHash>
#include <QMap>
#include <QSet>

#include "include/configs/RouteRuleOrigin.h"

namespace Configs
{
    // Every profile the running config was built from: the started one, its chain hops, the group's
    // front/landing proxies, route-profile outbounds and endpoint hops, auto-selector members.
    void SetRunningProfiles(const QSet<int> &profileIDs);

    // Clears the running route and its rule info too, but not the profiles of a start in flight.
    void ClearRunningProfiles();

    // Also true for a profile that the start in flight has read for its config.
    bool RunningUsesProfile(int profileID);

    // Every lookup of a build calls this before it reads the profile; only the build of a start keeps it.
    void NoteBuildReads(int profileID);

    // When the start ends, whatever became of it.
    void ClearStartingProfiles();

    bool BuildingStart();

    // While alive, the build on this thread is that of a start.
    class ScopedStartBuild {
    public:
        ScopedStartBuild();
        ~ScopedStartBuild();
        ScopedStartBuild(const ScopedStartBuild &) = delete;
        ScopedStartBuild &operator=(const ScopedStartBuild &) = delete;
    };

    // The routing profile the running config was built with; -1 when none (stopped, or a custom full config).
    void SetRunningRoute(int routeId);

    int RunningRouteId();

    // What names the running config's route rules and outbounds, from its BuildConfigResult.
    struct RunningRouteRules {
        QList<RouteRuleOrigin> origins;
        QHash<QString, QString> outboundNames;
        QMap<QString, int> vpnEndpointProfiles;
    };

    void SetRunningRouteRules(const RunningRouteRules &rules);

    RunningRouteRules GetRunningRouteRules();

    // A group override naming a routing profile that still exists, else the global one (current_route_id).
    int ResolveRouteId(int groupRouteId);

    // The routing profile a profile of group gid is built with.
    int RouteIdFor(int gid);

    // The routing profile in effect: the one a config is being built with on this thread, else the running
    // config's, else the global one. For "which route applies"; the user's global choice stays current_route_id.
    int ActiveRouteId();

    // While alive, ActiveRouteId() on this thread answers routeId, so the build's readers (RouteDns::Current) follow it.
    class ScopedBuildRoute {
    public:
        explicit ScopedBuildRoute(int routeId);
        ~ScopedBuildRoute();
        ScopedBuildRoute(const ScopedBuildRoute &) = delete;
        ScopedBuildRoute &operator=(const ScopedBuildRoute &) = delete;

    private:
        int previous;
    };
}
