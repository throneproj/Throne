#pragma once

#include "Database.h"
#include "include/database/entities/RouteProfile.h"
#include <3rdparty/SQLiteCpp/include/SQLiteCpp.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <QString>
#include <QJsonDocument>
#include <QJsonArray>
#include <QMutex>

namespace Configs {
    class RoutesRepo {
    private:
        Database& db;
        mutable std::mutex mutex;
        mutable std::map<int, std::weak_ptr<RouteProfile>> identityMap;
        std::atomic<quint64> revision{0};

        // The profile and its rules. Throws, like writeOrder; for a transaction's body.
        void writeRows(const RouteProfile* routeProfile, int id) const;

        // Unknown ids are skipped, and the ones wanted lacks follow in their current order; returns all ids in the new one.
        QList<int> writeOrder(const QList<int>& wanted) const;

        // nullptr when nobody holds the profile; the lock is held, as for load().
        std::shared_ptr<RouteProfile> live(int id) const;

        // The profiles a WHERE clause picks, in the user's order; live ones as they are.
        QList<std::shared_ptr<RouteProfile>> load(const std::string& where) const;

        void createTables() const;

    public:
        explicit RoutesRepo(Database& database);
        
        // Not saved yet: id stays -1 until AddRouteProfile.
        [[nodiscard]] static std::shared_ptr<RouteProfile> NewRouteProfile();

        // False when it could not be stored; its id is still -1 then.
        bool AddRouteProfile(const std::shared_ptr<RouteProfile>& routeProfile);

        std::shared_ptr<RouteProfile> GetRouteProfile(int id) const;

        // Without loading the rules; nullopt when the profile follows the global DNS settings or does not exist.
        std::optional<RouteDns> GetCustomDns(int id) const;

        // Without loading the rules; nullopt when the profile does not exist.
        std::optional<QString> GetRouteProfileName(int id) const;

        // Without loading it.
        bool HasRouteProfile(int id) const;

        // The routing profiles group gid's subscription imports into (source_gid), lowest id first.
        QList<int> OwnedBy(int gid) const;

        // UpdateRouteProfiles for a delete alone.
        bool DeleteRouteProfiles(const QList<int>& ids);

        // All or nothing. New profiles get their ids, those order lacks go last, and the groups and current_route_id let go of deleted ones.
        bool UpdateRouteProfiles(const QList<std::shared_ptr<RouteProfile>>& changed, const QList<int>& removedIds,
                                 const QList<std::shared_ptr<RouteProfile>>& order = {});

        // In the user's order, which every list and menu of routing profiles follows.
        QList<int> GetAllRouteProfileIds() const;

        QList<std::shared_ptr<RouteProfile>> GetAllRouteProfiles() const;

        // False for id < 0 and when it could not be stored; brings back a deleted profile.
        bool Save(const std::shared_ptr<RouteProfile>& routeProfile);

        // Any thread; moves with every write.
        quint64 Revision() const { return revision.load(); }
    };
}
