#include "include/global/RunningProfiles.hpp"

#include <core/gen/libcore.pb.h>
#include <QMutex>
#include <QMutexLocker>

#include <atomic>

#include "include/database/GroupsRepo.h"
#include "include/database/RoutesRepo.h"
#include "include/global/Configs.hpp"

namespace Configs {
    namespace {
        QMutex runningProfilesMu;
        QSet<int> runningProfiles;
        QSet<int> startingProfiles;
        RunningRouteRules runningRouteRules;
        std::atomic<int> runningRoute{-1};
        thread_local int buildRoute = -1;
        thread_local bool buildsStart = false;
    }

    void SetRunningProfiles(const QSet<int> &profileIDs)
    {
        QMutexLocker lk(&runningProfilesMu);
        runningProfiles.clear();
        for (const auto id : profileIDs) {
            if (id < 0) continue;
            runningProfiles.insert(id);
        }
    }

    void ClearRunningProfiles()
    {
        QMutexLocker lk(&runningProfilesMu);
        runningProfiles.clear();
        runningRouteRules = {};
        runningRoute = -1;
    }

    bool RunningUsesProfile(int profileID)
    {
        if (profileID < 0) return false;
        QMutexLocker lk(&runningProfilesMu);
        return runningProfiles.contains(profileID) || startingProfiles.contains(profileID);
    }

    void NoteBuildReads(int profileID)
    {
        if (!buildsStart || profileID < 0) return;
        QMutexLocker lk(&runningProfilesMu);
        startingProfiles.insert(profileID);
    }

    void ClearStartingProfiles()
    {
        QMutexLocker lk(&runningProfilesMu);
        startingProfiles.clear();
    }

    bool BuildingStart() { return buildsStart; }

    ScopedStartBuild::ScopedStartBuild()
    {
        buildsStart = true;
    }

    ScopedStartBuild::~ScopedStartBuild()
    {
        buildsStart = false;
    }

    void SetRunningRoute(int routeId)
    {
        runningRoute = routeId;
    }

    int RunningRouteId()
    {
        return runningRoute;
    }

    void ConfigureMainDefguardLatency(libcore::TestReq &request) {
        const auto rules = GetRunningRouteRules();
        const auto it = rules.defguardProbes.constFind(QStringLiteral("proxy"));
        if (it == rules.defguardProbes.cend()) return;
        request.outbound_tags = {"proxy"};
        it->configureLatency(request);
    }

    void SetRunningRouteRules(const RunningRouteRules &rules)
    {
        QMutexLocker lk(&runningProfilesMu);
        runningRouteRules = rules;
    }

    RunningRouteRules GetRunningRouteRules()
    {
        QMutexLocker lk(&runningProfilesMu);
        return runningRouteRules;
    }

    int ResolveRouteId(int groupRouteId)
    {
        if (groupRouteId >= 0 && dataManager->routesRepo->HasRouteProfile(groupRouteId)) return groupRouteId;
        return dataManager->settingsRepo->current_route_id;
    }

    int RouteIdFor(int gid)
    {
        const auto group = gid >= 0 ? dataManager->groupsRepo->GetGroup(gid) : nullptr;
        return ResolveRouteId(group != nullptr ? group->route_id : -1);
    }

    int ActiveRouteId()
    {
        if (buildRoute >= 0) return buildRoute;
        if (const int running = runningRoute; running >= 0) return running;
        return dataManager->settingsRepo->current_route_id;
    }

    ScopedBuildRoute::ScopedBuildRoute(int routeId) : previous(buildRoute)
    {
        buildRoute = routeId;
    }

    ScopedBuildRoute::~ScopedBuildRoute()
    {
        buildRoute = previous;
    }
}
