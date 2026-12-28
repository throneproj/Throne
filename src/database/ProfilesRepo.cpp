#include "include/database/ProfilesRepo.h"
#include <QSemaphore>
#include <map>

#include "include/database/EntityTable.h"
#include "include/database/GroupsRepo.h"
#include "include/configs/common/OutboundFactory.h"
#include "include/configs/outbounds/tailscale.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"


namespace Configs {
    namespace {
        const EntityTable<Profile>& profilesRepoTable() {
            using Column = EntityColumn<Profile>;
            using Value = Database::Value;
            static const EntityTable<Profile> table("profiles", {
                Column::text<&Profile::type>("type", "TEXT NOT NULL"),
                {"name", "TEXT", [](const Profile& p) { return p.outbound != nullptr ? p.outbound->name.toStdString() : std::string(); }},
                Column::number<&Profile::gid>("gid", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Profile::latency>("latency", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Profile::latency_at>("latency_at", "INTEGER NOT NULL DEFAULT 0"),
                Column::text<&Profile::dl_speed>("dl_speed", "TEXT"),
                Column::text<&Profile::ul_speed>("ul_speed", "TEXT"),
                Column::text<&Profile::test_country>("test_country", "TEXT"),
                Column::text<&Profile::ip_out>("ip_out", "TEXT"),
                {"outbound_json", "TEXT NOT NULL",
                 [](const Profile& p) { return p.outbound != nullptr ? EntityJsonText(p.outbound->ExportToJson()) : std::string(); },
                 // The type and the id are read before it.
                 [](Profile& p, const Value& value) {
                     p.outbound = std::shared_ptr<outbound>(NewOutboundByType(p.type));
                     p.outbound->profile_id = p.id;
                     if (const auto json = EntityJson(value); json.isObject()) p.outbound->ParseFromJson(json.object());
                     p.name = p.outbound->name;
                 }},
                Column::number<&Profile::traffic_downlink>("traffic_dl", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&Profile::traffic_uplink>("traffic_up", "INTEGER NOT NULL DEFAULT 0"),
                {"endpoint_json", "TEXT NOT NULL DEFAULT '{}'", [](const Profile& p) { return EntityJsonText(p.endpoint.ToJson()); },
                 [](Profile& p, const Value& value) { p.endpoint = EndpointSource::FromJson(EntityJson(value).object()); }},
                Column::text<&Profile::service_checks>("service_checks", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&Profile::handshake_via>("handshake_via", "INTEGER NOT NULL DEFAULT -1"),
            }, "FOREIGN KEY(gid) REFERENCES groups(id) ON DELETE CASCADE");
            return table;
        }
    } // namespace

    ProfilesRepo::ProfilesRepo(Database& database) : db(database) {
        writer.setMaxThreadCount(1);
        writer.setExpiryTimeout(-1);
        profilesRepoTable().create(db);
        db.exec("CREATE INDEX IF NOT EXISTS idx_profiles_name ON profiles(name)");
        db.exec("CREATE INDEX IF NOT EXISTS idx_profiles_type ON profiles(type)");
    }

    ProfilesRepo::~ProfilesRepo() {
        writer.waitForDone();
    }

    bool ProfilesRepo::WaitForWrites(int timeoutMs) {
        // The writer is ordered, so once this marker runs, every write queued before it has landed.
        const auto reached = std::make_shared<QSemaphore>();
        writer.start([reached] { reached->release(); });
        return reached->tryAcquire(1, timeoutMs);
    }

    std::shared_ptr<Profile> ProfilesRepo::NewProfile(const QString &type) {
        Configs::outbound* outbound = Configs::NewOutboundByType(type);

        return std::make_shared<Profile>(outbound, type);
    }

    std::shared_ptr<Profile> ProfilesRepo::CloneProfile(const Profile &source) {
        auto clone = NewProfile(source.type);
        if (source.outbound == nullptr || clone->outbound->invalid) return nullptr;
        // Like the loader, whatever it returns: false only tells an importer that something could not be read.
        clone->outbound->ParseFromJson(source.outbound->ExportToJson());
        clone->id = source.id;
        clone->gid = source.gid;
        clone->name = source.name;
        clone->endpoint = source.endpoint;
        clone->handshake_via = source.handshake_via;
        // ResolveVpnCredentials finds the in-memory credential override by the original profile's id.
        clone->outbound->profile_id = source.id >= 0 ? source.id : source.outbound->profile_id;
        return clone;
    }

    bool ProfilesRepo::AddProfile(std::shared_ptr<Profile>& profile, int gid) {
        if (profile->id >= 0) return false;
        QList<std::shared_ptr<Profile>> added{profile};
        if (!AddProfileBatch(added, gid)) return false;
        RepositionLater(added, SortInput::Membership);
        return true;
    }

    bool ProfilesRepo::AddProfileBatch(QList<std::shared_ptr<Profile>>& profiles, int gid) {
        QList<std::shared_ptr<Profile>> toAdd;
        // The rows are made here, before the write, so no other write waits for the JSON.
        std::vector<Database::Row> rows;
        for (const auto& profile : profiles) {
            if (profile->id >= 0) continue;
            profile->gid = gid;
            toAdd << profile;
            rows.push_back(profilesRepoTable().rowOf(*profile));
        }

        QMutexLocker locker(&mutex);
        MemberChange change;
        change.target = gid;
        const bool stored = dataManager->groupsRepo->ChangeMembers("ProfilesRepo::AddProfileBatch", change, [&] {
            int id = db.nextId("profile_last_id", static_cast<int>(rows.size()));
            for (auto& row : rows) {
                row.front() = id;
                change.joining << id++;
            }
            db.writeRows(profilesRepoTable().insert, rows);
        });
        if (!stored) return false;
        for (qsizetype i = 0; i < toAdd.size(); ++i) {
            const auto& profile = toAdd[i];
            profile->id = change.joining[i];
            if (profile->outbound) profile->outbound->profile_id = profile->id;
            identityMap[profile->id] = profile;
        }
        ++revision;
        return true;
    }

    QList<int> ProfilesRepo::MoveProfiles(const QList<std::shared_ptr<Profile>>& profiles, int gid) {
        MemberChange change;
        change.target = gid;
        QMutexLocker locker(&mutex);
        for (const auto& profile : profiles) {
            change.leaving << profile->id;
            change.sources << profile->gid;
        }
        const bool stored = dataManager->groupsRepo->ChangeMembers("ProfilesRepo::MoveProfiles", change, [&] {
            for (const int id : std::as_const(change.leaving)) {
                if (db.execThrow("UPDATE profiles SET gid = ?, updated_at = strftime('%s', 'now') WHERE id = ?", gid, id) > 0) change.joining << id;
            }
        });
        if (!stored) return {};
        for (const auto& profile : profiles) profile->gid = gid;
        ++revision;
        return change.joining;
    }

    std::shared_ptr<Profile> ProfilesRepo::GetProfile(int id) const {
        QMutexLocker locker(&mutex);
        if (auto it = identityMap.find(id); it != identityMap.end()) {
            if (auto shared = it->second.lock()) return shared;
            identityMap.erase(it);
        }
        std::shared_ptr<Profile> profile;
        db.read(profilesRepoTable().select + " WHERE id = ?",
                [&profile](SQLite::Statement& row) { profile = profilesRepoTable().entityOf(Database::rowOf(row)); }, id);
        if (profile) identityMap[id] = profile;
        return profile;
    }

    std::optional<QSet<int>> ProfilesRepo::MissingIds(const QSet<int>& ids) const {
        QSet<int> missing;
        QMutexLocker locker(&mutex);
        for (const int id : ids) {
            if (const auto it = identityMap.find(id); it == identityMap.end() || it->second.expired()) missing.insert(id);
        }
        const bool read = Database::attempt("ProfilesRepo::MissingIds", [&] {
            db.readByIds("SELECT id FROM profiles", missing.values(), [&missing](SQLite::Statement& row) { missing.remove(row.getColumn(0).getInt()); });
        });
        return read ? std::optional(missing) : std::nullopt;
    }

    QList<int> ProfilesRepo::UnavailableAmong(const QList<int>& ids) const {
        QSet<int> unavailable;
        const auto judge = [&](int id, int latency) {
            if (Profile::IsUnavailable(latency)) unavailable.insert(id);
        };
        QList<int> misses;
        QMutexLocker locker(&mutex);
        for (const int id : ids) {
            if (const auto it = identityMap.find(id); it != identityMap.end()) {
                if (const auto profile = it->second.lock()) {
                    judge(id, profile->latency);
                    continue;
                }
            }
            misses.append(id);
        }
        const bool read = Database::attempt("ProfilesRepo::UnavailableAmong", [&] {
            db.readByIds("SELECT id, latency FROM profiles", misses, [&judge](SQLite::Statement& row) {
                judge(row.getColumn(0).getInt(), row.getColumn(1).getInt());
            });
        });
        if (!read) return {};
        QList<int> result;
        for (const int id : ids) {
            if (unavailable.remove(id)) result.append(id);
        }
        return result;
    }

    QList<std::shared_ptr<Profile>> ProfilesRepo::GetProfileBatch(QList<int> ids) {
        std::map<int, std::shared_ptr<Profile>> byId;
        QList<int> missingIds;
        QMutexLocker locker(&mutex);
        for (int id : ids) {
            const auto it = identityMap.find(id);
            if (auto live = it != identityMap.end() ? it->second.lock() : nullptr) byId[id] = std::move(live);
            else missingIds.append(id);
        }
        for (qsizetype off = 0; off < missingIds.size(); off += BATCH_LIMIT_READ) {
            // Copied first, so no write waits for the parsing.
            std::vector<Database::Row> rows;
            db.readByIds(profilesRepoTable().select, missingIds.mid(off, BATCH_LIMIT_READ),
                         [&rows](SQLite::Statement& row) { rows.push_back(Database::rowOf(row)); });
            for (const auto& row : rows) {
                auto profile = profilesRepoTable().entityOf(row);
                identityMap[profile->id] = profile;
                byId[profile->id] = std::move(profile);
            }
        }

        QList<std::shared_ptr<Profile>> profiles;
        for (int id : ids) {
            if (const auto it = byId.find(id); it != byId.end()) profiles << it->second;
        }
        return profiles;
    }

    QList<std::pair<int, QString> > ProfilesRepo::GetProfileIDNameMappedBatch(QList<int> ids) {
        QHash<int, QString> names;
        db.readByIds("SELECT id, name FROM profiles", ids, [&names](SQLite::Statement& row) {
            names.insert(row.getColumn(0).getInt(), QString::fromUtf8(row.getColumn(1).getText()));
        });
        QList<std::pair<int, QString> > result;
        for (int id : ids) {
            if (const auto it = names.constFind(id); it != names.cend()) result.append({id, *it});
        }
        return result;
    }

    QList<ProfilesRepo::Brief> ProfilesRepo::GetProfileBriefs(const QList<int>& ids) const {
        std::map<int, Brief> byId;
        QList<int> missingIds;
        QMutexLocker locker(&mutex);
        for (const int id : ids) {
            if (const auto it = identityMap.find(id); it != identityMap.end()) {
                if (const auto live = it->second.lock()) {
                    byId[id] = {id, live->gid, live->outbound != nullptr ? live->outbound->name : live->name, live->type};
                    continue;
                }
            }
            missingIds.append(id);
        }
        db.readByIds("SELECT id, gid, name, type FROM profiles", missingIds, [&byId](SQLite::Statement& row) {
            const int id = row.getColumn(0).getInt();
            byId[id] = {id, row.getColumn(1).getInt(), QString::fromUtf8(row.getColumn(2).getText()), QString::fromUtf8(row.getColumn(3).getText())};
        });

        QList<Brief> result;
        for (const int id : ids) {
            if (const auto it = byId.find(id); it != byId.end()) result.append(it->second);
        }
        return result;
    }

    std::shared_ptr<Profile> ProfilesRepo::GetProfileByName(const QString& name) {
        int id = -1;
        db.read("SELECT id FROM profiles WHERE name = ? LIMIT 1", [&id](SQLite::Statement& row) { id = row.getColumn(0).getInt(); }, name.toStdString());
        return id < 0 ? nullptr : GetProfile(id);
    }

    QList<std::pair<int, QString> > ProfilesRepo::GetAllProfileIDNameMapped() {
        QList<std::pair<int, QString> > res;
        db.read("SELECT id, name FROM profiles ORDER BY id", [&res](SQLite::Statement& row) {
            res.append({row.getColumn(0).getInt(), QString::fromUtf8(row.getColumn(1).getText())});
        });
        return res;
    }

    bool ProfilesRepo::BatchDeleteProfiles(QList<int>& ids, bool stopRunningProfile, bool interactive, QList<HopReference>* clearedHops,
                                           int onlyIn) {
        for (const int held : Engine::Lifecycle::HeldProfileIds()) {
            if (!ids.contains(held)) continue;
            if (stopRunningProfile) {
                Engine::Lifecycle::StopRunningProfile(false, true, false, interactive, ids);
                break;
            }
            ids.removeAll(held);
        }
        if (ids.isEmpty()) return true;
        MemberChange change;
        const bool deleted = DeleteAndForget([&](QList<int>& deletedIds) {
            QSet<int> moved;
            db.readByIds("SELECT id, gid FROM profiles", ids, [&](SQLite::Statement& row) {
                const int id = row.getColumn(0).getInt(), gid = row.getColumn(1).getInt();
                if (onlyIn >= 0 && gid != onlyIn) {
                    moved << id;
                    return;
                }
                deletedIds << id;
                change.sources << gid;
            });
            ids.removeIf([&moved](int id) { return moved.contains(id); });
            change.leaving = ids;
            change.hops = dataManager->groupsRepo->HopReferences(QSet<int>(deletedIds.cbegin(), deletedIds.cend()));
            return dataManager->groupsRepo->ChangeMembers("ProfilesRepo::BatchDeleteProfiles", change, [&] { db.deleteByIds("profiles", deletedIds); });
        });
        if (!deleted) return false;
        LogClearedHops(change.hops);
        if (clearedHops != nullptr) *clearedHops = std::move(change.hops);
        return true;
    }

    bool ProfilesRepo::DeleteAndForget(const std::function<bool(QList<int>& deletedIds)>& deleteRows) {
        QList<int> deletedIds;
        {
            QMutexLocker locker(&mutex);
            bool deleted = false;
            if (!Database::attempt("ProfilesRepo::DeleteAndForget", [&] { deleted = deleteRows(deletedIds); }) || !deleted) return false;
            for (const int id : deletedIds) identityMap.erase(id);
            ++revision;
        }
        RemoveTailscaleState(deletedIds);
        return true;
    }

    QList<int> ProfilesRepo::GetAllProfileIds() const {
        QList<int> ids;
        db.read("SELECT id FROM profiles ORDER BY id", [&ids](SQLite::Statement& row) { ids << row.getColumn(0).getInt(); });
        return ids;
    }

    QList<int> ProfilesRepo::GetProfileIdsByType(const QString& type) const {
        QList<int> ids;
        db.read("SELECT id FROM profiles WHERE type = ? ORDER BY id", [&ids](SQLite::Statement& row) { ids << row.getColumn(0).getInt(); }, type.toStdString());
        return ids;
    }

    bool ProfilesRepo::Save(const std::shared_ptr<Profile>& profile) {
        if (!profile || profile->id < 0) {
            return false;
        }
        const auto row = profilesRepoTable().rowOf(*profile);

        QMutexLocker locker(&mutex);
        // Under the lock: a row deleted after the UPDATE must not come back through the identity map.
        int changed = 0;
        const bool stored = db.write("ProfilesRepo::Save", [&] { changed = db.writeRows(profilesRepoTable().update, {row}); });
        if (!stored) return false;
        if (changed == 0) {
            locker.unlock();
            LOG_DEBUG(QString("Profile %1 was deleted; not saving it").arg(profile->id));
            return false;
        }
        identityMap[profile->id] = profile;
        ++revision;
        return true;
    }

    bool ProfilesRepo::SaveTraffic(const std::shared_ptr<Profile>& profile) {
        if (!profile || profile->id < 0) {
            return false;
        }
        const int id = profile->id;
        const long long dl = static_cast<long long>(profile->traffic_downlink);
        const long long up = static_cast<long long>(profile->traffic_uplink);
        writer.start([=, this] {
            db.exec("UPDATE profiles SET traffic_dl = ?, traffic_up = ? WHERE id = ?", dl, up, id);
        });
        return true;
    }

    void ProfilesRepo::SaveTrafficBatch(const QList<std::shared_ptr<Profile>>& profiles) {
        QList<std::shared_ptr<Profile>> valid;
        for (const auto& p : profiles) {
            if (p && p->id >= 0) valid.append(p);
        }
        if (valid.isEmpty()) return;
        QMutexLocker locker(&mutex);
        db.write("SaveTrafficBatch", [&] {
            for (const auto& p : valid) {
                db.execThrow("UPDATE profiles SET traffic_dl = ?, traffic_up = ? WHERE id = ?",
                             static_cast<long long>(p->traffic_downlink),
                             static_cast<long long>(p->traffic_uplink),
                             p->id);
            }
        });
    }

    void ProfilesRepo::SaveColumns(const QList<std::shared_ptr<Profile>>& profiles, ProfileColumns columns) {
        if (!columns) return;
        std::string sql = "UPDATE profiles SET ";
        if (columns.testFlag(ProfileColumn::Latency)) sql += "latency = ?, latency_at = ?, ";
        if (columns.testFlag(ProfileColumn::ExitIp)) sql += "ip_out = ?, test_country = ?, ";
        if (columns.testFlag(ProfileColumn::Speed)) sql += "dl_speed = ?, ul_speed = ?, ";
        if (columns.testFlag(ProfileColumn::ServiceChecks)) sql += "service_checks = ?, ";
        sql += "updated_at = strftime('%s', 'now') WHERE id = ?";

        std::vector<Database::Row> rows;
        rows.reserve(profiles.size());
        for (const auto& p : profiles) {
            if (!p || p->id < 0) continue;
            auto& row = rows.emplace_back();
            if (columns.testFlag(ProfileColumn::Latency)) row.insert(row.end(), {p->latency, static_cast<int64_t>(p->latency_at)});
            if (columns.testFlag(ProfileColumn::ExitIp)) row.insert(row.end(), {p->ip_out.toStdString(), p->test_country.toStdString()});
            if (columns.testFlag(ProfileColumn::Speed)) row.insert(row.end(), {p->dl_speed.toStdString(), p->ul_speed.toStdString()});
            if (columns.testFlag(ProfileColumn::ServiceChecks)) row.emplace_back(p->service_checks.toStdString());
            row.emplace_back(p->id);
        }
        if (rows.empty()) return;

        writer.start([this, rows = std::move(rows), sql = std::move(sql), held = profiles] {
            int written = 0;
            const bool ok = db.write("ProfilesRepo::SaveColumns", [&] { written = db.writeRows(sql, rows); });
            if (ok && written > 0) ++revision;
        });
    }
}
