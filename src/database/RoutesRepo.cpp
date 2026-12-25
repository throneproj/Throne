#include "include/database/RoutesRepo.h"
#include "include/database/EntityTable.h"
#include "include/database/GroupsRepo.h"
#include "include/global/Configs.hpp"
#include <QJsonDocument>
#include <QMutexLocker>
#include <QSet>

namespace Configs {
    namespace {
        const EntityTable<RouteProfile>& routesRepoTable() {
            using Column = EntityColumn<RouteProfile>;
            using Value = Database::Value;
            static const EntityTable<RouteProfile> table("route_profiles", {
                Column::text<&RouteProfile::name>("name", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&RouteProfile::defaultOutboundID>("default_outbound_id", "INTEGER NOT NULL DEFAULT -1"),
                Column::number<&RouteProfile::isRaw>("is_raw", "INTEGER NOT NULL DEFAULT 0"),
                Column::text<&RouteProfile::rawRoute>("raw_route", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&RouteProfile::preventModifications>("prevent_modifications", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&RouteProfile::isRemote>("is_remote", "INTEGER NOT NULL DEFAULT 0"),
                Column::text<&RouteProfile::remoteURL>("remote_url", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&RouteProfile::autoUpdate>("auto_update", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&RouteProfile::remoteLastUpdate>("remote_last_update", "INTEGER NOT NULL DEFAULT 0"),
                Column::ids<&RouteProfile::endpointProfileIDs>("endpoint_profile_ids", "TEXT NOT NULL DEFAULT '[]'"),
                Column::ids<&RouteProfile::innerHopEndpointIDs>("inner_hop_endpoint_ids", "TEXT NOT NULL DEFAULT '[]'"),
                {"dns_json", "TEXT NOT NULL DEFAULT ''", [](const RouteProfile& r) { return r.dns ? EntityJsonText(r.dns->ToJson()) : std::string(); },
                 [](RouteProfile& r, const Value& value) {
                     if (const auto json = EntityJson(value); json.isObject()) r.dns = RouteDns::FromJson(json.object());
                 }},
                {"custom_dns", "INTEGER NOT NULL DEFAULT 0", [](const RouteProfile& r) { return static_cast<int64_t>(r.customDns); },
                 [](RouteProfile& r, const Value& value) { r.customDns = EntityNumber(value) != 0 && r.dns.has_value(); }},
                Column::number<&RouteProfile::source_gid>("source_gid", "INTEGER NOT NULL DEFAULT -1"),
                // The places of the remote rules, read once the rules are there; load() expects it in the last cell.
                {"remote_rules", "TEXT", [](const RouteProfile& r) {
                    QList<int> places;
                    for (int i = 0; i < r.Rules.size(); ++i) if (r.Rules[i]->remote) places << i;
                    return EntityIdsText(places);
                }},
                // Rows from before it all hold 0, so they keep their id order.
                {"display_order", "INTEGER NOT NULL DEFAULT 0", {}, {}, "(SELECT COALESCE(MAX(display_order), -1) + 1 FROM route_profiles)"},
            });
            return table;
        }

        std::string routesRepoListText(const QStringList& list) { return EntityJsonText(QListStr2QJsonArray(list)); }
        QStringList routesRepoList(const Database::Value& value) { return QJsonArray2QListString(EntityJson(value).array()); }

        // route_rules after the profile and the place in it: what a rule has by hand, then the attribute table's columns.
        const std::vector<EntityColumn<RouteRule>>& routesRepoRuleColumns() {
            using Column = EntityColumn<RouteRule>;
            using Value = Database::Value;
            static const auto columns = [] {
                std::vector<Column> out = {
                    Column::text<&RouteRule::name>("name", "TEXT NOT NULL DEFAULT ''"),
                    Column::number<&RouteRule::type>("type", "INTEGER NOT NULL DEFAULT 0"),
                    Column::number<&RouteRule::outboundID>("outbound_id", "INTEGER NOT NULL DEFAULT -2"),
                    Column::text<&RouteRule::action>("action", "TEXT NOT NULL DEFAULT 'route'"),
                    {"sniffers_json", "TEXT", [](const RouteRule& r) { return routesRepoListText(r.sniffers); },
                     [](RouteRule& r, const Value& value) { r.sniffers = routesRepoList(value); }},
                    // The editor used to switch endpoint rules off by accident; they cannot be disabled.
                    {"disabled", "INTEGER NOT NULL DEFAULT 0", [](const RouteRule& r) { return static_cast<int64_t>(r.disabled); },
                     [](RouteRule& r, const Value& value) { r.disabled = EntityNumber(value) != 0 && r.type != endpointPreferredBy; }},
                };
                for (const auto& attr : RouteRule::attribute_table()) {
                    if (attr.column == nullptr) continue;
                    const bool flag = std::holds_alternative<bool RouteRule::*>(attr.member);
                    out.push_back({attr.column, flag ? "INTEGER NOT NULL DEFAULT 0" : "TEXT",
                                   [entry = &attr](const RouteRule& r) -> Value {
                                       if (const auto* set = entry->field<bool>(r)) return static_cast<int64_t>(*set);
                                       if (const auto* text = entry->field<QString>(r)) return text->toStdString();
                                       const auto* list = entry->field<QStringList>(r);
                                       return list != nullptr ? routesRepoListText(*list) : std::string();
                                   },
                                   [entry = &attr](RouteRule& r, const Value& value) {
                                       if (auto* set = entry->field<bool>(r)) *set = EntityNumber(value) != 0;
                                       else if (auto* text = entry->field<QString>(r)) *text = EntityText(value);
                                       else if (auto* list = entry->field<QStringList>(r)) *list = routesRepoList(value);
                                   }});
                }
                return out;
            }();
            return columns;
        }

        const std::string& routesRepoRuleNames() {
            static const std::string names = [] {
                std::string out;
                for (const auto& column : routesRepoRuleColumns()) out += (out.empty() ? "" : ", ") + column.name;
                return out;
            }();
            return names;
        }

        // Empty: written before rule origins were kept, or restored from such a backup.
        std::optional<QSet<int>> routesRepoRemoteIndexes(const Database::Value& value) {
            if (EntityText(value).isEmpty()) return std::nullopt;
            QSet<int> indexes;
            for (const auto& index : EntityJson(value).array()) {
                if (index.isDouble()) indexes.insert(index.toInt());
            }
            return indexes;
        }

        // Untracked, a remote-sourced profile's rules all came from its source, as updates used to replace them all.
        void routesRepoMarkRemote(RouteProfile& profile, const std::optional<QSet<int>>& indexes) {
            const bool sourced = profile.isRemote || profile.source_gid >= 0;
            for (int i = 0; i < profile.Rules.size(); ++i) {
                auto& rule = *profile.Rules[i];
                rule.remote = indexes ? indexes->contains(i) : sourced && rule.type != endpointPreferredBy;
            }
        }
    }

    RoutesRepo::RoutesRepo(Database& database) : db(database) {
        createTables();
    }

    void RoutesRepo::createTables() const {
        routesRepoTable().create(db);

        std::vector<std::pair<std::string, std::string>> rules{{"route_profile_id", "INTEGER NOT NULL"}, {"rule_order", "INTEGER NOT NULL"}};
        for (const auto& column : routesRepoRuleColumns()) rules.emplace_back(column.name, column.ddl);
        for (const char* flag : {"tls_fragment", "tls_record_fragment"}) rules.emplace_back(flag, "INTEGER NOT NULL DEFAULT 0");
        db.createTable("route_rules", rules, "PRIMARY KEY (route_profile_id, rule_order), "
                                             "FOREIGN KEY(route_profile_id) REFERENCES route_profiles(id) ON DELETE CASCADE");
        // The flags of builds before sing-box 1.15, which a restored old backup brings back; both on, now refused, becomes segment.
        db.exec("UPDATE route_rules SET tls_fragment_method = CASE WHEN tls_fragment != 0 THEN 'segment' ELSE 'record' END, "
                "tls_fragment = 0, tls_record_fragment = 0 WHERE tls_fragment != 0 OR tls_record_fragment != 0");
    }

    void RoutesRepo::writeRows(const RouteProfile* routeProfile, int id) const {
        auto row = routesRepoTable().rowOf(*routeProfile);
        row.front() = id;
        db.writeRows(routesRepoTable().upsert, {row});

        db.execThrow("DELETE FROM route_rules WHERE route_profile_id = ?", id);
        std::vector<Database::Row> rules;
        for (const auto& rule : routeProfile->Rules) {
            auto& cells = rules.emplace_back(Database::Row{id, static_cast<int64_t>(rules.size())});
            for (const auto& column : routesRepoRuleColumns()) cells.push_back(column.value(*rule));
        }
        std::string marks = "?, ?";
        for (size_t i = 0; i < routesRepoRuleColumns().size(); ++i) marks += ", ?";
        db.writeRows("INSERT INTO route_rules (route_profile_id, rule_order, " + routesRepoRuleNames() + ") VALUES (" + marks + ")", rules);
    }

    std::shared_ptr<RouteProfile> RoutesRepo::live(int id) const {
        const auto it = identityMap.find(id);
        return it != identityMap.end() ? it->second.lock() : nullptr;
    }

    QList<std::shared_ptr<RouteProfile>> RoutesRepo::load(const std::string& where) const {
        QList<std::shared_ptr<RouteProfile>> profiles;
        std::map<int, std::shared_ptr<RouteProfile>> fresh;
        std::map<int, std::optional<QSet<int>>> remoteIndexes;
        db.read(routesRepoTable().select + " " + where + " ORDER BY display_order, id", [&](SQLite::Statement& statement) {
            const int id = statement.getColumn(0).getInt();
            auto profile = live(id);
            if (profile == nullptr) {
                const auto row = Database::rowOf(statement);
                profile = routesRepoTable().entityOf(row);
                identityMap[id] = profile;
                fresh[id] = profile;
                remoteIndexes[id] = routesRepoRemoteIndexes(row.back());
            }
            profiles << profile;
        });

        QList<int> freshIds;
        for (const auto& [id, profile] : fresh) freshIds << id;
        if (freshIds.isEmpty()) return profiles;
        db.read("SELECT " + routesRepoRuleNames() + ", route_profile_id FROM route_rules WHERE route_profile_id IN (" +
                    Database::IdList(freshIds) + ") ORDER BY route_profile_id, rule_order", [&](SQLite::Statement& statement) {
            const auto row = Database::rowOf(statement);
            const auto rule = std::make_shared<RouteRule>();
            size_t index = 0;
            for (const auto& column : routesRepoRuleColumns()) column.read(*rule, row[index++]);
            fresh[static_cast<int>(EntityNumber(row.back()))]->Rules << rule;
        });
        for (const auto& [id, indexes] : remoteIndexes) routesRepoMarkRemote(*fresh[id], indexes);
        return profiles;
    }

    std::shared_ptr<RouteProfile> RoutesRepo::NewRouteProfile() {
        return std::make_shared<RouteProfile>();
    }

    bool RoutesRepo::AddRouteProfile(const std::shared_ptr<RouteProfile>& routeProfile) {
        return routeProfile->id < 0 && UpdateRouteProfiles({routeProfile}, {});
    }

    std::shared_ptr<RouteProfile> RoutesRepo::GetRouteProfile(int id) const {
        QMutexLocker locker(&mutex);
        if (auto profile = live(id)) return profile;
        return load("WHERE id = " + std::to_string(id)).value(0);
    }

    std::optional<RouteDns> RoutesRepo::GetCustomDns(int id) const {
        QMutexLocker locker(&mutex);
        if (const auto profile = live(id)) return profile->ActiveDns();
        std::optional<RouteDns> dns;
        db.read("SELECT dns_json FROM route_profiles WHERE id = ? AND custom_dns != 0", [&dns](SQLite::Statement& row) {
            const auto doc = QJsonDocument::fromJson(QString::fromStdString(row.getColumn(0).getText()).toUtf8());
            if (doc.isObject()) dns = RouteDns::FromJson(doc.object());
        }, id);
        return dns;
    }

    std::optional<QString> RoutesRepo::GetRouteProfileName(int id) const {
        QMutexLocker locker(&mutex);
        if (const auto profile = live(id)) return profile->name;
        std::optional<QString> name;
        db.read("SELECT name FROM route_profiles WHERE id = ?",
                [&name](SQLite::Statement& row) { name = QString::fromStdString(row.getColumn(0).getText()); }, id);
        return name;
    }

    bool RoutesRepo::HasRouteProfile(int id) const {
        if (id < 0) return false;
        QMutexLocker locker(&mutex);
        bool exists = live(id) != nullptr;
        if (!exists) db.read("SELECT 1 FROM route_profiles WHERE id = ?", [&exists](SQLite::Statement&) { exists = true; }, id);
        return exists;
    }

    QList<int> RoutesRepo::OwnedBy(int gid) const {
        QList<int> ids;
        if (gid < 0) return ids;
        db.read("SELECT id FROM route_profiles WHERE source_gid = ? ORDER BY id",
                [&ids](SQLite::Statement& row) { ids << row.getColumn(0).getInt(); }, gid);
        return ids;
    }

    QList<int> RoutesRepo::writeOrder(const QList<int>& wanted) const {
        const auto current = GetAllRouteProfileIds();
        QList<int> order;
        for (const int id : wanted + current) {
            if (current.contains(id) && !order.contains(id)) order << id;
        }
        for (int position = 0; order != current && position < order.size(); ++position) {
            db.execThrow("UPDATE route_profiles SET display_order = ? WHERE id = ?", position, order[position]);
        }
        return order;
    }

    bool RoutesRepo::DeleteRouteProfiles(const QList<int>& ids) {
        return UpdateRouteProfiles({}, ids);
    }

    bool RoutesRepo::UpdateRouteProfiles(const QList<std::shared_ptr<RouteProfile>>& changed, const QList<int>& removedIds,
                                         const QList<std::shared_ptr<RouteProfile>>& order) {
        QSet<int> removed;
        for (const int id : removedIds) if (id >= 0) removed.insert(id);
        for (const auto& profile : changed) removed.remove(profile->id);

        const std::string op = "RoutesRepo::UpdateRouteProfiles";
        QList<int> ids;
        QList<int> sorted;
        MemberChange change;
        const auto writeAll = [&] {
            for (const auto& profile : changed) {
                ids << (profile->id >= 0 ? profile->id : db.nextId("route_profile_last_id"));
                writeRows(profile.get(), ids.last());
            }
            if (!removed.isEmpty()) {
                const std::string doomed = " IN (" + Database::IdList(removed.values()) + ")";
                const auto collect = [](QMap<int, QString>& groups) {
                    return [&groups](SQLite::Statement& row) { groups.insert(row.getColumn(0).getInt(), QString::fromUtf8(row.getColumn(1).getText())); };
                };
                db.read("UPDATE groups SET route_id = -1 WHERE route_id" + doomed + " RETURNING id, name", collect(change.unrouted));
                db.read("UPDATE groups SET import_sub_route = 0 WHERE import_sub_route != 0 AND id IN "
                        "(SELECT source_gid FROM route_profiles WHERE id" + doomed + ") RETURNING id, name", collect(change.notImporting));
                db.deleteByIds("route_profiles", removed.values());
                if (GetAllRouteProfileIds().isEmpty()) writeRows(RouteProfile::GetDefaultChain().get(), db.nextId("route_profile_last_id"));
            }
            QList<int> wanted;
            for (const auto& profile : order) {
                const auto index = changed.indexOf(profile);
                wanted << (index < 0 ? profile->id : ids[index]);
            }
            sorted = writeOrder(wanted);
        };

        QMutexLocker locker(&mutex);
        const bool stored = removed.isEmpty() ? db.write(op, writeAll) : dataManager->groupsRepo->ChangeMembers(op, change, writeAll);
        if (!stored) return false;
        for (qsizetype i = 0; i < changed.size(); ++i) {
            changed[i]->id = ids[i];
            identityMap[ids[i]] = changed[i];
        }
        for (const int id : std::as_const(removed)) identityMap.erase(id);
        ++revision;
        locker.unlock();

        for (const auto& name : std::as_const(change.unrouted)) {
            MW_show_log(QStringLiteral("[Groups] %1: routing profile reset to Default (its profile was deleted)").arg(name));
        }
        for (const auto& name : std::as_const(change.notImporting)) {
            MW_show_log(QStringLiteral("[Groups] %1: stopped importing the subscription's routing profile (it was deleted)").arg(name));
        }
        if (auto& settings = *dataManager->settingsRepo; removed.contains(settings.current_route_id)) {
            settings.current_route_id = sorted.first();
            settings.Save();
        }
        return true;
    }

    QList<int> RoutesRepo::GetAllRouteProfileIds() const {
        QList<int> ids;
        db.read("SELECT id FROM route_profiles ORDER BY display_order, id", [&ids](SQLite::Statement& row) { ids << row.getColumn(0).getInt(); });
        return ids;
    }

    QList<std::shared_ptr<RouteProfile>> RoutesRepo::GetAllRouteProfiles() const {
        QMutexLocker locker(&mutex);
        return load({});
    }

    bool RoutesRepo::Save(const std::shared_ptr<RouteProfile>& routeProfile) {
        return routeProfile != nullptr && routeProfile->id >= 0 && UpdateRouteProfiles({routeProfile}, {});
    }
}
