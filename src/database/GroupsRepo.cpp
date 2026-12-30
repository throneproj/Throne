#include "include/database/entities/Group.h"
#include "include/database/EntityTable.h"
#include "include/database/GroupsRepo.h"
#include "include/global/Utils.hpp"
#include <QJsonDocument>
#include <QMutexLocker>
#include <QSet>
#include <algorithm>

#include "include/database/ProfilesRepo.h"
#include "include/engine/EngineEvents.h"
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"


namespace Configs {
    namespace {
        const EntityTable<Group>& groupsRepoTable() {
            using Column = EntityColumn<Group>;
            using Value = Database::Value;
            static const EntityTable<Group> table("groups", {
                Column::number<&Group::archive>("archive", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Group::skip_auto_update>("skip_auto_update", "INTEGER NOT NULL DEFAULT 0"),
                Column::text<&Group::name>("name", "TEXT NOT NULL DEFAULT ''"),
                Column::text<&Group::url>("url", "TEXT"),
                Column::text<&Group::info>("info", "TEXT"),
                Column::number<&Group::sub_last_update>("sub_last_update", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Group::front_proxy_id>("front_proxy_id", "INTEGER NOT NULL DEFAULT -1"),
                Column::number<&Group::landing_proxy_id>("landing_proxy_id", "INTEGER NOT NULL DEFAULT -1"),
                {"column_width_json", "TEXT", [](const Group& g) { return EntityIdsText(g.column_width); },
                 [](Group& g, const Value& value) {
                     auto widths = EntityIds(value);
                     // From before the test result column was split into three.
                     if (widths.size() == 5) widths = {widths[0], widths[1], widths[2], 0, 0, 0, widths[4]};
                     g.column_width = widths;
                 }},
                Column::ids<&Group::profiles>("profiles_json", "TEXT NOT NULL DEFAULT '[]'"),
                Column::number<&Group::scroll_last_profile>("scroll_last_profile", "INTEGER NOT NULL DEFAULT -1"),
                Column::number<&Group::auto_clear_unavailable>("auto_clear_unavailable", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Group::test_sort_by>("test_sort_by", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Group::traffic_sort_by>("traffic_sort_by", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Group::type_sort_by>("type_sort_by", "INTEGER NOT NULL DEFAULT 0"),
                {"sub_options_json", "TEXT NOT NULL DEFAULT '{}'", [](const Group& g) { return EntityJsonText(g.sub_options.ToJson()); },
                 [](Group& g, const Value& value) { g.sub_options = SubscriptionOptions::FromJson(EntityJson(value).object()); }},
                {"sub_metadata_json", "TEXT NOT NULL DEFAULT '{}'", [](const Group& g) { return EntityJsonText(g.sub_info.toJson()); },
                 [](Group& g, const Value& value) {
                     g.sub_info = SubUserInfo::fromJson(EntityJson(value).object());
                     // Rows written before this column keep the raw Subscription-UserInfo header in `info`.
                     if (!g.sub_info.valid && !g.info.isEmpty()) g.sub_info = ParseSubUserInfo(g.info);
                 }},
                {"sort_method", "INTEGER NOT NULL DEFAULT 0", [](const Group& g) { return static_cast<int64_t>(g.sort.method); },
                 [](Group& g, const Value& value) {
                     const auto method = EntityNumber(value);
                     if (method > 0 && method <= GroupSortMethod::ByLatency) g.sort.method = static_cast<GroupSortMethod::GroupSortMethod>(method);
                 }},
                {"sort_descending", "INTEGER NOT NULL DEFAULT 0", [](const Group& g) { return static_cast<int64_t>(g.sort.descending); },
                 [](Group& g, const Value& value) { g.sort.descending = g.sort.method != GroupSortMethod::Raw && EntityNumber(value) != 0; }},
                Column::number<&Group::route_id>("route_id", "INTEGER NOT NULL DEFAULT -1"),
                Column::text<&Group::server_dns>("server_dns", "TEXT NOT NULL DEFAULT ''"),
                Column::text<&Group::server_dns_suffix>("server_dns_suffix", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&Group::import_sub_route>("import_sub_route", "INTEGER NOT NULL DEFAULT 0"),
                Column::ids<&Group::pinned>("pinned_json", "TEXT NOT NULL DEFAULT '[]'"),
                Column::number<&Group::show_services>("show_services", "INTEGER NOT NULL DEFAULT 1"),
                Column::number<&Group::visible_columns>("visible_columns", "INTEGER NOT NULL DEFAULT 79"),
                Column::ids<&Group::custom_order>("custom_order_json", "TEXT NOT NULL DEFAULT '[]'"),
            });
            return table;
        }
    }

    GroupsRepo::GroupsRepo(Database& database) : db(database) {
        createTables();
    }

    void GroupsRepo::createTables() const {
        const auto added = groupsRepoTable().create(db);
        // The old combined column always showed latency, plus the exit IP and speed test_items_to_show kept.
        if (added.contains("visible_columns") && db.columnNames("groups").contains("test_items_to_show"))
            db.execThrow("UPDATE groups SET visible_columns = CASE test_items_to_show WHEN 0 THEN 127 WHEN 2 THEN 95 WHEN 3 THEN 111 ELSE 79 END");

        db.execThrow(R"(
            CREATE TABLE IF NOT EXISTS groups_order (
                group_id INTEGER NOT NULL PRIMARY KEY,
                display_order INTEGER NOT NULL
            )
        )");

        db.execThrow(R"(
            CREATE TABLE IF NOT EXISTS sub_country_verdicts (
                gid INTEGER NOT NULL PRIMARY KEY,
                verdicts_json TEXT NOT NULL DEFAULT '{}'
            )
        )");
    }

    QHash<QByteArray, QString> GroupsRepo::CountryVerdicts(int gid) const {
        QHash<QByteArray, QString> verdicts;
        QJsonObject json;
        db.read("SELECT verdicts_json FROM sub_country_verdicts WHERE gid = ?", [&json](SQLite::Statement& row) {
            json = QJsonDocument::fromJson(QByteArray(row.getColumn(0).getText())).object();
        }, gid);
        for (auto it = json.constBegin(); it != json.constEnd(); ++it) {
            const auto key = QByteArray::fromBase64(it.key().toLatin1());
            if (const auto country = it.value().toString(); !key.isEmpty() && !country.isEmpty()) verdicts.insert(key, country);
        }
        return verdicts;
    }

    void GroupsRepo::SetCountryVerdicts(int gid, const QHash<QByteArray, QString>& verdicts) const {
        if (verdicts.isEmpty()) {
            db.exec("DELETE FROM sub_country_verdicts WHERE gid = ?", gid);
            return;
        }
        QJsonObject json;
        for (auto it = verdicts.constBegin(); it != verdicts.constEnd(); ++it) json.insert(QString::fromLatin1(it.key().toBase64()), it.value());
        // The group can be deleted while its profiles are tested; nothing would ever clear a row written after that.
        db.exec(R"(
            INSERT INTO sub_country_verdicts (gid, verdicts_json) SELECT id, ? FROM groups WHERE id = ?
            ON CONFLICT(gid) DO UPDATE SET verdicts_json = excluded.verdicts_json
        )", EntityJsonText(json), gid);
    }

    void GroupsRepo::writeRow(Group& group, int id) const {
        QMutexLocker locker(&group.mutex);
        auto row = groupsRepoTable().rowOf(group);
        locker.unlock();
        row.front() = id;
        db.writeRows(groupsRepoTable().upsert, {row});
    }

    void GroupsRepo::load() const {
        QList<std::shared_ptr<Group>> groups;
        QSet<int> missing;
        db.read(groupsRepoTable().select, [&](SQLite::Statement& row) {
            if (memMap.contains(row.getColumn(0).getInt())) return;
            groups << groupsRepoTable().entityOf(Database::rowOf(row));
            for (const int id : std::as_const(groups.last()->profiles)) missing.insert(id);
        });
        const auto found = [&missing](SQLite::Statement& row) { missing.remove(row.getColumn(0).getInt()); };
        db.read("SELECT id FROM profiles", found);
        // An index answers that one alone; only the table itself settles that a listed profile is gone.
        db.readByIds("SELECT id FROM profiles", missing.values(), found);

        QList<std::shared_ptr<Group>> repaired;
        for (const auto& group : std::as_const(groups)) {
            // Older builds could delete the rows and stop before the list, and list an id once per identical server (#1775).
            QSet<int> dropped = missing;
            QList<int> kept;
            kept.reserve(group->profiles.size());
            for (const int id : std::as_const(group->profiles)) {
                if (dropped.contains(id)) continue;
                dropped.insert(id);
                kept << id;
            }
            const bool shorter = kept.size() != group->profiles.size();
            if (shorter) group->profiles = std::move(kept);
            // A wholesale rewrite can remove profiles that were pinned.
            if (group->NormalizePins() || shorter) repaired << group;
        }
        if (!repaired.isEmpty()) {
            db.write("GroupsRepo::load", [&] { for (const auto& group : std::as_const(repaired)) writeRow(*group, group->id); });
        }
        for (const auto& group : std::as_const(groups)) memMap[group->id] = group;
        loaded = true;
    }

    void GroupsRepo::NoteRestored() {
        QMutexLocker locker(&mutex);
        loaded = false;
    }

    std::shared_ptr<Group> GroupsRepo::NewGroup() {
        return std::make_shared<Group>();
    }

    bool GroupsRepo::AddGroup(std::shared_ptr<Group>& group) {
        QMutexLocker locker(&mutex);
        if (group->id >= 0) return false;
        int id = -1;
        const bool added = db.write("GroupsRepo::AddGroup", [&] {
            id = db.nextId("group_last_id");
            writeRow(*group, id);
            db.execThrow("INSERT INTO groups_order (group_id, display_order) SELECT ?, COALESCE(MAX(display_order), 0) + 1 FROM groups_order", id);
        });
        if (!added) return false;
        group->id = id;
        memMap[id] = group;
        ++revision;
        return true;
    }

    std::shared_ptr<Group> GroupsRepo::GetGroup(int id) const {
        QMutexLocker locker(&mutex);
        if (!loaded) load();
        const auto it = memMap.find(id);
        return it != memMap.end() ? it->second : nullptr;
    }

    std::shared_ptr<Group> GroupsRepo::CurrentGroup() const {
        if (!Configs::dataManager || !Configs::dataManager->settingsRepo) {
            return nullptr;
        }
        
        int currentGroupId = Configs::dataManager->settingsRepo->current_group;
        
        return GetGroup(currentGroupId);
    }

    bool GroupsRepo::DeleteGroup(int id) {
        MemberChange change;
        // Runs under ProfilesRepo's lock, so no profile Save lands between the delete and the tombstones.
        const bool deleted = dataManager->profilesRepo->DeleteAndForget([&](QList<int>& deletedIds) {
            const auto group = GetGroup(id);
            const QList<int> listed = group != nullptr ? group->Profiles() : QList<int>{};
            QSet<int> profileIds(listed.cbegin(), listed.cend());
            db.read("SELECT id FROM profiles WHERE gid = ?", [&](SQLite::Statement& row) { profileIds.insert(row.getColumn(0).getInt()); }, id);
            deletedIds = profileIds.values();
            change.leaving = deletedIds;
            change.hops = HopReferences(profileIds, id);
            return ChangeMembers("GroupsRepo::DeleteGroup", change, [&] {
                db.execThrow("DELETE FROM groups_order WHERE group_id = ?", id);
                db.deleteByIds("profiles", deletedIds);
                db.execThrow("DELETE FROM sub_country_verdicts WHERE gid = ?", id);
                db.execThrow("DELETE FROM groups WHERE id = ?", id);
            }, [&] {
                memMap.erase(id);
                // Only an id that existed: ids past the counter are still to be handed out.
                if (group != nullptr) tombstones.insert(id);
            });
        });
        if (deleted) LogClearedHops(change.hops);
        return deleted;
    }

    QList<int> GroupsRepo::GetAllGroupIds() const {
        QList<int> ids;
        db.read("SELECT id FROM groups ORDER BY id", [&ids](SQLite::Statement& row) { ids << row.getColumn(0).getInt(); });
        return ids;
    }

    QList<int> GroupsRepo::GetGroupsTabOrder() const {
        QList<int> order;
        db.read(R"(
            SELECT g.id FROM groups g LEFT JOIN groups_order o ON o.group_id = g.id
            ORDER BY o.display_order IS NULL, o.display_order, g.id
        )", [&order](SQLite::Statement& row) { order << row.getColumn(0).getInt(); });
        return order;
    }

    bool GroupsRepo::SetGroupsTabOrder(const QList<int>& order) {
        QMutexLocker locker(&mutex);
        const bool stored = db.write("GroupsRepo::SetGroupsTabOrder", [&] {
            // A group added while a tab was being dragged is not in `order`.
            const auto existing = GetGroupsTabOrder();
            QSet<int> unplaced(existing.cbegin(), existing.cend());
            int position = 0;
            db.execThrow("DELETE FROM groups_order");
            for (const int id : order + existing) {
                if (unplaced.remove(id)) db.execThrow("INSERT INTO groups_order (group_id, display_order) VALUES (?, ?)", id, position++);
            }
        });
        if (stored) ++revision;
        return stored;
    }

    bool GroupsRepo::Save(const std::shared_ptr<Group>& group) {
        if (!group) {
            return false;
        }
        
        if (group->id < 0) {
            return false;
        }
        
        {
            QMutexLocker locker(&mutex);
            if (!tombstones.contains(group->id)) {
                if (!db.write("GroupsRepo::Save", [&] { writeRow(*group, group->id); })) return false;
                memMap[group->id] = group;
                ++revision;
                return true;
            }
        }
        LOG_DEBUG(QString("Group %1 was deleted; not saving it").arg(group->id));
        return false;
    }

    bool GroupsRepo::SaveView(const std::shared_ptr<Group>& group) {
        if (!group || group->id < 0) return false;
        {
            QMutexLocker locker(&mutex);
            if (!tombstones.contains(group->id)) {
                const bool saved = db.write("GroupsRepo::SaveView", [&] {
                    db.execThrow(R"(
                        UPDATE groups SET column_width_json = ?, visible_columns = ?, show_services = ?, scroll_last_profile = ?,
                            updated_at = strftime('%s', 'now')
                        WHERE id = ?
                    )",
                        EntityIdsText(group->column_width),
                        group->visible_columns,
                        group->show_services ? 1 : 0,
                        group->scroll_last_profile,
                        group->id
                    );
                });
                if (!saved) return false;
                memMap[group->id] = group;
                ++revision;
                return true;
            }
        }
        LOG_DEBUG(QString("Group %1 was deleted; not saving it").arg(group->id));
        return false;
    }

    bool GroupsRepo::ChangeMembers(const std::string& op, MemberChange& change, const std::function<void()>& writeRows,
                                   const std::function<void()>& whenStored) {
        QList<std::shared_ptr<Group>> groups;
        const bool read = Database::attempt(op, [&] {
            for (const int gid : change.sources + QSet<int>{change.target}) {
                if (const auto group = gid < 0 ? nullptr : GetGroup(gid); group != nullptr) groups << group;
            }
        });
        if (!read) return false;
        const bool targetGone = std::none_of(groups.cbegin(), groups.cend(), [&change](const auto& group) { return group->id == change.target; });
        if (change.target >= 0 && targetGone) return false;
        const QSet<int> leaving(change.leaving.cbegin(), change.leaving.cend());

        QMutexLocker locker(&mutex);
        const bool stored = db.write(op, [&] {
            writeRows();
            for (const auto& group : std::as_const(groups)) {
                QList<int> members, pinned, customOrder;
                {
                    QMutexLocker groupLocker(&group->mutex);
                    members = group->profiles;
                    pinned = group->pinned;
                    customOrder = group->custom_order;
                }
                for (auto* ids : {&members, &pinned, &customOrder}) ids->removeIf([&leaving](int id) { return leaving.contains(id); });
                if (group->id == change.target) {
                    const QSet<int> present(members.cbegin(), members.cend());
                    for (const int id : std::as_const(change.joining)) if (!present.contains(id)) members << id;
                }
                db.execThrow(R"(
                    UPDATE groups SET profiles_json = ?, pinned_json = ?, custom_order_json = ?, updated_at = strftime('%s', 'now')
                    WHERE id = ?
                )", EntityIdsText(members), EntityIdsText(pinned), EntityIdsText(customOrder), group->id);
            }
            for (const auto& hop : std::as_const(change.hops)) {
                const std::string column = hop.role == HopRole::Front ? "front_proxy_id" : "landing_proxy_id";
                db.execThrow("UPDATE groups SET " + column + " = -1 WHERE id = ? AND " + column + " = ?", hop.groupId, hop.profileId);
            }
        });
        if (!stored) return false;
        for (const auto& group : std::as_const(groups)) {
            group->RemoveProfileBatch(change.leaving);
            if (group->id == change.target) group->AddProfileBatch(change.joining);
        }
        for (const auto& hop : std::as_const(change.hops)) {
            const auto it = memMap.find(hop.groupId);
            if (it == memMap.end()) continue;
            int& proxyId = hop.role == HopRole::Front ? it->second->front_proxy_id : it->second->landing_proxy_id;
            if (proxyId == hop.profileId) proxyId = -1;
        }
        for (const auto& [gid, group] : memMap) {
            if (change.unrouted.contains(gid)) group->route_id = -1;
            if (change.notImporting.contains(gid)) group->import_sub_route = false;
        }
        if (whenStored) whenStored();
        ++revision;
        return true;
    }

    QList<HopReference> GroupsRepo::HopReferences(const QSet<int>& profileIds, int exceptGroup) const {
        QList<HopReference> refs;
        if (profileIds.isEmpty()) return refs;
        for (const int gid : GetAllGroupIds()) {
            if (gid == exceptGroup) continue;
            const auto group = GetGroup(gid);
            if (group == nullptr) continue;
            if (profileIds.contains(group->front_proxy_id)) refs.append({gid, group->name, HopRole::Front, group->front_proxy_id});
            if (profileIds.contains(group->landing_proxy_id)) refs.append({gid, group->name, HopRole::Landing, group->landing_proxy_id});
        }
        return refs;
    }

    void LogClearedHops(const QList<HopReference>& hops) {
        for (const auto& hop : hops) {
            MW_show_log(hop.role == HopRole::Front
                            ? QStringLiteral("[Groups] %1: front proxy removed (its profile was deleted)").arg(hop.groupName)
                            : QStringLiteral("[Groups] %1: landing proxy removed (its profile was deleted)").arg(hop.groupName));
        }
    }

    namespace {
        struct PendingSort {
            QSet<int> changed;
            bool full = false;
        };

        QMutex sortQueueMutex;
        QHash<int, PendingSort> pendingSorts;
        bool sortWorkerRunning = false;

        void drainSorts() {
            for (;;) {
                QHash<int, PendingSort> batch;
                {
                    QMutexLocker locker(&sortQueueMutex);
                    if (pendingSorts.isEmpty()) {
                        sortWorkerRunning = false;
                        return;
                    }
                    batch.swap(pendingSorts);
                }
                QList<int> moved;
                for (auto it = batch.cbegin(); it != batch.cend(); ++it) {
                    const auto group = dataManager->groupsRepo->GetGroup(it.key());
                    if (group == nullptr) continue;
                    const bool reordered = it->full ? group->Resort() : group->Reposition(it->changed.values());
                    if (reordered) dataManager->groupsRepo->Save(group);
                    if (reordered || it->full) moved << it.key();
                }
                if (!moved.isEmpty()) Engine::EngineEvents::GroupOrderChanged(moved);
            }
        }

        // Requests landing while a sort runs merge into one job per group.
        void enqueueSort(int gid, SortInput input, const QList<int> &changed, bool full) {
            if (!dataManager || !dataManager->groupsRepo) return;
            const auto group = dataManager->groupsRepo->GetGroup(gid);
            if (group == nullptr || !group->SortReads(input)) return;
            QMutexLocker locker(&sortQueueMutex);
            auto &pending = pendingSorts[gid];
            pending.full = pending.full || full;
            if (!pending.full) {
                for (int id : changed) pending.changed.insert(id);
            }
            if (sortWorkerRunning) return;
            sortWorkerRunning = true;
            runOnNewThread(drainSorts);
        }
    }

    void ResortLater(int gid) {
        enqueueSort(gid, SortInput::Membership, {}, true);
    }

    void RepositionLater(const QHash<int, QList<int>>& changedByGroup, SortInput input) {
        for (auto it = changedByGroup.cbegin(); it != changedByGroup.cend(); ++it) {
            enqueueSort(it.key(), input, it.value(), false);
        }
    }

    void RepositionLater(const QList<std::shared_ptr<Profile>>& profiles, SortInput input) {
        QHash<int, QList<int>> changedByGroup;
        for (const auto& profile : profiles) {
            if (profile != nullptr) changedByGroup[profile->gid] << profile->id;
        }
        RepositionLater(changedByGroup, input);
    }
}
