#include "include/database/ProfilesRepo.h"
#include <QSemaphore>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <map>

#include "include/database/GroupsRepo.h"
#include "include/configs/common/OutboundFactory.h"
#include "include/configs/outbounds/tailscale.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"


namespace Configs {
    namespace {
        constexpr auto kProfilesRepoUpdateSql = R"(
            UPDATE profiles SET
                type = ?, name = ?, gid = ?, latency = ?, latency_at = ?, dl_speed = ?, ul_speed = ?, test_country = ?,
                ip_out = ?, outbound_json = ?, traffic_dl = ?, traffic_up = ?, endpoint_json = ?, service_checks = ?,
                updated_at = strftime('%s', 'now')
            WHERE id = ?
        )";

        void profilesRepoBindUpdate(SQLite::Statement& stmt, const ProfileInsertRow& row) {
            int i = 1;
            stmt.bind(i++, row.type);
            stmt.bind(i++, row.name);
            stmt.bind(i++, row.gid);
            stmt.bind(i++, row.latency);
            stmt.bind(i++, static_cast<int64_t>(row.latency_at));
            stmt.bind(i++, row.dl_speed);
            stmt.bind(i++, row.ul_speed);
            stmt.bind(i++, row.test_country);
            stmt.bind(i++, row.ip_out);
            stmt.bind(i++, row.outbound_json);
            stmt.bind(i++, static_cast<int64_t>(row.traffic_dl));
            stmt.bind(i++, static_cast<int64_t>(row.traffic_up));
            stmt.bind(i++, row.endpoint_json);
            stmt.bind(i++, row.service_checks);
            stmt.bind(i, row.id);
        }

        struct ProfilesRepoColumnRow {
            int id = -1;
            int latency = 0;
            long long latencyAt = 0;
            std::string ipOut;
            std::string testCountry;
            std::string dlSpeed;
            std::string ulSpeed;
            std::string serviceChecks;
        };
    } // namespace

    ProfilesRepo::ProfilesRepo(Database& database) : db(database) {
        writer.setMaxThreadCount(1);
        writer.setExpiryTimeout(-1);
        createTables();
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

    void ProfilesRepo::createTables() const {
        // groups(id) FK: GroupsRepo::createTables() must run before this.
        db.exec(R"(
            CREATE TABLE IF NOT EXISTS profiles (
                id INTEGER PRIMARY KEY,
                type TEXT NOT NULL,
                name TEXT,
                gid INTEGER NOT NULL DEFAULT 0,
                latency INTEGER NOT NULL DEFAULT 0,
                dl_speed TEXT,
                ul_speed TEXT,
                test_country TEXT,
                ip_out TEXT,
                outbound_json TEXT NOT NULL,
                traffic_dl INTEGER NOT NULL DEFAULT 0,
                traffic_up INTEGER NOT NULL DEFAULT 0,
                endpoint_json TEXT NOT NULL DEFAULT '{}',
                service_checks TEXT NOT NULL DEFAULT '',
                created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
                updated_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
                FOREIGN KEY(gid) REFERENCES groups(id) ON DELETE CASCADE
            )
        )");

        if (!profilesColumnExists("latency_at"))
            db.exec("ALTER TABLE profiles ADD COLUMN latency_at INTEGER NOT NULL DEFAULT 0");
        if (!profilesColumnExists("endpoint_json"))
            db.exec("ALTER TABLE profiles ADD COLUMN endpoint_json TEXT NOT NULL DEFAULT '{}'");
        if (!profilesColumnExists("service_checks"))
            db.exec("ALTER TABLE profiles ADD COLUMN service_checks TEXT NOT NULL DEFAULT ''");

        db.exec("CREATE INDEX IF NOT EXISTS idx_profiles_name ON profiles(name)");
        db.exec("CREATE INDEX IF NOT EXISTS idx_profiles_type ON profiles(type)");
    }

    bool ProfilesRepo::profilesColumnExists(const char* columnName) const {
        auto pragma = db.query("PRAGMA table_info(profiles)");
        if (!pragma) return false;
        while (pragma->executeStep()) {
            if (pragma->getColumn(1).getText() == std::string(columnName)) return true;
        }
        return false;
    }

    std::shared_ptr<Profile> ProfilesRepo::profileFromJson(const QJsonObject& json) const {
        auto profile = std::make_shared<Profile>();
        
        profile->type = json["type"].toString();
        profile->name = json["name"].toString();
        profile->id = json["id"].toInt();
        profile->gid = json["gid"].toInt();
        profile->latency = json["latency"].toInt();
        profile->latency_at = json["latency_at"].toVariant().toLongLong();
        profile->dl_speed = json["dl_speed"].toString();
        profile->ul_speed = json["ul_speed"].toString();
        profile->test_country = json["test_country"].toString();
        profile->ip_out = json["ip_out"].toString();
        profile->service_checks = json["service_checks"].toString();
        profile->endpoint = EndpointSource::FromJson(json["endpoint"].toObject());

        Configs::outbound* outbound = Configs::NewOutboundByType(profile->type);

        profile->outbound = std::shared_ptr<Configs::outbound>(outbound);
        profile->outbound->profile_id = profile->id;

        if (json.contains("outbound") && json["outbound"].isObject()) {
            profile->outbound->ParseFromJson(json["outbound"].toObject());
        }
        
        if (json.contains("traffic_dl")) profile->traffic_downlink = json["traffic_dl"].toVariant().toLongLong();
        if (json.contains("traffic_up")) profile->traffic_uplink = json["traffic_up"].toVariant().toLongLong();
        
        profile->name = profile->outbound->name;
        
        return profile;
    }

    void ProfilesRepo::saveToDatabase(const Profile* profile, int id) const {
        QString outboundJson;
        if (profile->outbound) {
            QJsonDocument outboundDoc(profile->outbound->ExportToJson());
            outboundJson = QString::fromUtf8(outboundDoc.toJson(QJsonDocument::Compact));
        }
        QString name = profile->outbound ? profile->outbound->name : QString();
        QString endpointJson = QString::fromUtf8(QJsonDocument(profile->endpoint.ToJson()).toJson(QJsonDocument::Compact));

        db.exec(R"(
            INSERT INTO profiles
            (id, type, name, gid, latency, latency_at, dl_speed, ul_speed, test_country,
            ip_out, outbound_json, traffic_dl, traffic_up, endpoint_json, service_checks)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(id) DO UPDATE SET
                type = excluded.type, name = excluded.name, gid = excluded.gid,
                latency = excluded.latency, latency_at = excluded.latency_at,
                dl_speed = excluded.dl_speed, ul_speed = excluded.ul_speed,
                test_country = excluded.test_country, ip_out = excluded.ip_out,
                outbound_json = excluded.outbound_json,
                traffic_dl = excluded.traffic_dl, traffic_up = excluded.traffic_up,
                endpoint_json = excluded.endpoint_json, service_checks = excluded.service_checks,
                updated_at = strftime('%s', 'now')
        )",
            id,
            profile->type.toStdString(),
            name.toStdString(),
            profile->gid,
            profile->latency,
            static_cast<long long>(profile->latency_at),
            profile->dl_speed.toStdString(),
            profile->ul_speed.toStdString(),
            profile->test_country.toStdString(),
            profile->ip_out.toStdString(),
            outboundJson.toStdString(),
            static_cast<long long>(profile->traffic_downlink),
            static_cast<long long>(profile->traffic_uplink),
            endpointJson.toStdString(),
            profile->service_checks.toStdString()
        );
    }

    ProfileInsertRow ProfilesRepo::profileToInsertRow(const Profile* profile, int id, int gid) const {
        QString outboundJson;
        if (profile->outbound) {
            outboundJson = QString::fromUtf8(QJsonDocument(profile->outbound->ExportToJson()).toJson(QJsonDocument::Compact));
        }
        QString name = profile->outbound ? profile->outbound->name : QString();
        ProfileInsertRow row;
        row.id = id;
        row.type = profile->type.toStdString();
        row.name = name.toStdString();
        row.gid = gid;
        row.latency = profile->latency;
        row.latency_at = static_cast<long long>(profile->latency_at);
        row.dl_speed = profile->dl_speed.toStdString();
        row.ul_speed = profile->ul_speed.toStdString();
        row.test_country = profile->test_country.toStdString();
        row.ip_out = profile->ip_out.toStdString();
        row.outbound_json = outboundJson.toStdString();
        row.traffic_dl = static_cast<long long>(profile->traffic_downlink);
        row.traffic_up = static_cast<long long>(profile->traffic_uplink);
        row.endpoint_json = QJsonDocument(profile->endpoint.ToJson()).toJson(QJsonDocument::Compact).toStdString();
        row.service_checks = profile->service_checks.toStdString();
        return row;
    }

    int ProfilesRepo::updateRow(const ProfileInsertRow& row) const {
        try {
            const auto stmt = db.queryThrow(kProfilesRepoUpdateSql);
            profilesRepoBindUpdate(*stmt, row);
            const int changed = stmt->exec();
            db.countWrites(1);
            return changed;
        } catch (const std::exception& e) {
            NotifyError("ProfilesRepo::Save", e);
            return -1;
        }
    }

    std::shared_ptr<Profile> ProfilesRepo::profileFromRow(SQLite::Statement& stmt) const {
        QJsonObject json;
        json["id"] = stmt.getColumn(0).getInt();
        json["type"] = QString::fromStdString(stmt.getColumn(1).getText());
        json["name"] = QString::fromStdString(stmt.getColumn(2).getText());
        json["gid"] = stmt.getColumn(3).getInt();
        json["latency"] = stmt.getColumn(4).getInt();
        json["latency_at"] = static_cast<qint64>(stmt.getColumn(5).getInt64());
        json["dl_speed"] = QString::fromStdString(stmt.getColumn(6).getText());
        json["ul_speed"] = QString::fromStdString(stmt.getColumn(7).getText());
        json["test_country"] = QString::fromStdString(stmt.getColumn(8).getText());
        json["ip_out"] = QString::fromStdString(stmt.getColumn(9).getText());

        QString outboundJsonStr = QString::fromStdString(stmt.getColumn(10).getText());
        QJsonDocument outboundDoc = QJsonDocument::fromJson(outboundJsonStr.toUtf8());
        if (!outboundDoc.isNull() && outboundDoc.isObject()) {
            json["outbound"] = outboundDoc.object();
        }

        json["traffic_dl"] = static_cast<qint64>(stmt.getColumn(11).getInt64());
        json["traffic_up"] = static_cast<qint64>(stmt.getColumn(12).getInt64());
        if (const auto endpointDoc = QJsonDocument::fromJson(QByteArray(stmt.getColumn(13).getText()));
            endpointDoc.isObject()) {
            json["endpoint"] = endpointDoc.object();
        }
        json["service_checks"] = QString::fromStdString(stmt.getColumn(14).getText());

        return profileFromJson(json);
    }

    std::shared_ptr<Profile> ProfilesRepo::loadFromDatabase(int id) const {
        auto query = db.query(R"(
            SELECT id, type, name, gid, latency, latency_at, dl_speed, ul_speed, test_country,
                   ip_out, outbound_json, traffic_dl, traffic_up, endpoint_json, service_checks
            FROM profiles WHERE id = ?
        )", id);
        if (!query || !query->executeStep()) {
            return nullptr;
        }
        return profileFromRow(*query);
    }

    std::shared_ptr<Profile> ProfilesRepo::NewProfile(const QString &type) {
        Configs::outbound* outbound = Configs::NewOutboundByType(type);

        return std::make_shared<Profile>(outbound, type);
    }

    bool ProfilesRepo::AddProfile(std::shared_ptr<Profile>& profile, int gid) {
        if (profile->id >= 0) return false;
        int newId = NewProfileID();
        profile->id = newId;
        if (profile->outbound) profile->outbound->profile_id = newId;
        profile->gid = gid < 0 ? Configs::dataManager->settingsRepo->current_group : gid;
        {
            QMutexLocker locker(&mutex);
            // DeleteGroup holds this lock while it deletes, so a group found here outlives the insert.
            if (dataManager->groupsRepo->GetGroup(profile->gid) == nullptr) return false;
            identityMap[newId] = std::weak_ptr<Profile>(profile);
            saveToDatabase(profile.get(), profile->id);
            ++revision;
        }
        auto group = dataManager->groupsRepo->GetGroup(profile->gid);
        if (group == nullptr) return false;
        group->AddProfile(profile->id);
        dataManager->groupsRepo->Save(group);
        RepositionLater(QList<std::shared_ptr<Profile>>{profile}, SortInput::Membership);
        return true;
    }

    bool ProfilesRepo::AddProfileBatch(QList<std::shared_ptr<Profile>>& profiles, int gid) {
        gid = gid < 0 ? Configs::dataManager->settingsRepo->current_group : gid;
        auto group = dataManager->groupsRepo->GetGroup(gid);
        if (!group) return false;

        QList<std::shared_ptr<Profile>> toAdd;
        for (auto& profile : profiles) {
            if (profile->id < 0) toAdd.append(profile);
        }
        if (toAdd.isEmpty()) return true;

        int n = toAdd.size();
        int firstId = NewProfileIDRange(n);

        QMutexLocker locker(&mutex);
        if (dataManager->groupsRepo->GetGroup(gid) == nullptr) return false;
        for (int i = 0; i < n; ++i) {
            int id = firstId + i;
            toAdd[i]->id = id;
            if (toAdd[i]->outbound) toAdd[i]->outbound->profile_id = id;
            toAdd[i]->gid = gid;
            identityMap[id] = std::weak_ptr<Profile>(toAdd[i]);
        }

        std::vector<ProfileInsertRow> rows;
        rows.reserve(n);
        for (int i = 0; i < n; ++i) {
            rows.push_back(profileToInsertRow(toAdd[i].get(), toAdd[i]->id, toAdd[i]->gid));
        }
        db.execBatchInsertProfiles(rows);
        ++revision;

        QList<int> profileIDs;
        for (const auto& profile : toAdd) {
            profileIDs << profile->id;
        }
        group->AddProfileBatch(profileIDs);
        dataManager->groupsRepo->Save(group);

        return true;
    }

    std::shared_ptr<Profile> ProfilesRepo::GetProfile(int id) const {
        QMutexLocker locker(&mutex);
        if (auto it = identityMap.find(id); it != identityMap.end()) {
            if (auto shared = it->second.lock()) return shared;
            identityMap.erase(it);
        }
        auto profile = loadFromDatabase(id);
        if (!profile) return nullptr;
        identityMap[id] = std::weak_ptr<Profile>(profile);
        return profile;
    }

    std::optional<QSet<int>> ProfilesRepo::MissingIds(const QSet<int>& ids) const {
        QSet<int> missing;
        QMutexLocker locker(&mutex);
        try {
            std::unique_ptr<SQLite::Statement> exists;
            for (const int id : ids) {
                if (const auto it = identityMap.find(id); it != identityMap.end() && !it->second.expired()) continue;
                if (!exists) exists = db.queryThrow("SELECT 1 FROM profiles WHERE id = ?");
                exists->reset();
                exists->bind(1, id);
                if (!exists->executeStep()) missing.insert(id);
            }
        } catch (const std::exception& e) {
            NotifyError("ProfilesRepo::MissingIds", e);
            return std::nullopt;
        }
        return missing;
    }

    std::optional<QHash<int, int>> ProfilesRepo::GetLatencies(const QList<int>& ids) const {
        QHash<int, int> latencies;
        QList<int> misses;
        QMutexLocker locker(&mutex);
        for (const int id : ids) {
            if (const auto it = identityMap.find(id); it != identityMap.end()) {
                if (const auto profile = it->second.lock()) {
                    latencies.insert(id, profile->latency);
                    continue;
                }
            }
            misses.append(id);
        }
        try {
            for (qsizetype off = 0; off < misses.size(); off += Configs::BATCH_LIMIT_READ) {
                QString idList;
                for (const int id : misses.mid(off, Configs::BATCH_LIMIT_READ)) {
                    if (!idList.isEmpty()) idList += ',';
                    idList += QString::number(id);
                }
                const auto query = db.queryThrow("SELECT id, latency FROM profiles WHERE id IN (" + idList.toStdString() + ")");
                while (query->executeStep()) latencies.insert(query->getColumn(0).getInt(), query->getColumn(1).getInt());
            }
        } catch (const std::exception& e) {
            NotifyError("ProfilesRepo::GetLatencies", e);
            return std::nullopt;
        }
        return latencies;
    }

    std::map<int, std::shared_ptr<Profile>> ProfilesRepo::loadProfilesByIdsChunk(const QList<int>& chunkIds) const {
        std::map<int, std::shared_ptr<Profile>> result;
        if (chunkIds.isEmpty()) return result;
        QString idList;
        for (int i = 0; i < chunkIds.size(); ++i) {
            if (i > 0) idList += ",";
            idList += QString::number(chunkIds[i]);
        }
        std::string sql = "SELECT id, type, name, gid, latency, latency_at, dl_speed, ul_speed, test_country, "
                         "ip_out, outbound_json, traffic_dl, traffic_up, endpoint_json, service_checks FROM profiles WHERE id IN (" +
                         idList.toStdString() + ") ORDER BY id";
        auto query = db.query(sql);
        if (!query) return result;
        while (query->executeStep()) {
            auto profile = profileFromRow(*query);
            result[profile->id] = std::move(profile);
        }
        return result;
    }

    QList<std::shared_ptr<Profile>> ProfilesRepo::GetProfileBatch(QList<int> ids) {
        QList<std::shared_ptr<Profile>> profiles;
        if (ids.isEmpty()) return profiles;

        std::map<int, std::shared_ptr<Profile>> byId;
        QList<int> missingIds;
        QMutexLocker locker(&mutex);
        for (int id : ids) {
            auto it = identityMap.find(id);
            if (it != identityMap.end()) {
                if (auto shared = it->second.lock()) {
                    byId[id] = shared;
                    continue;
                }
                identityMap.erase(it);
            }
            missingIds.append(id);
        }
        if (missingIds.isEmpty()) {
            for (int id : ids) {
                auto it = byId.find(id);
                if (it != byId.end()) profiles.push_back(it->second);
            }
            return profiles;
        }

        for (int off = 0; off < missingIds.size(); off += Configs::BATCH_LIMIT_READ) {
            int end = std::min(off + Configs::BATCH_LIMIT_READ, static_cast<int>(missingIds.size()));
            auto chunk = missingIds.sliced(off, end - off);
            std::map<int, std::shared_ptr<Profile>> loaded = loadProfilesByIdsChunk(chunk);
            for (auto& p : loaded) byId[p.first] = std::move(p.second);
        }
        for (const auto& p : byId) {
            identityMap[p.first] = std::weak_ptr<Profile>(p.second);
        }
        for (int id : ids) {
            auto it = byId.find(id);
            if (it != byId.end()) profiles.push_back(it->second);
        }
        return profiles;
    }

    QList<std::pair<int, QString> > ProfilesRepo::GetProfileIDNameMappedBatch(QList<int> ids) {
        QList<std::pair<int, QString> > result;
        if (ids.isEmpty()) return result;

        std::map<int, QString> idToName;

        for (int off = 0; off < ids.size(); off += Configs::BATCH_LIMIT_READ) {
            const int end = std::min(off + Configs::BATCH_LIMIT_READ, static_cast<int>(ids.size()));
            const auto chunk = ids.sliced(off, end - off);
            if (chunk.isEmpty()) continue;

            QString idList;
            for (int i = 0; i < chunk.size(); ++i) {
                if (i > 0) idList += ",";
                idList += QString::number(chunk[i]);
            }
            const std::string sql = "SELECT id, name FROM profiles WHERE id IN (" + idList.toStdString() + ") ORDER BY id";
            auto query = db.query(sql);
            if (!query) continue;
            while (query->executeStep()) {
                const int id = query->getColumn(0).getInt();
                idToName[id] = QString::fromStdString(query->getColumn(1).getText());
            }
        }

        for (int id : ids) {
            const auto it = idToName.find(id);
            if (it != idToName.end()) {
                result.append({it->first, it->second});
            }
        }
        return result;
    }

    QList<ProfilesRepo::Brief> ProfilesRepo::GetProfileBriefs(const QList<int>& ids) const {
        QList<Brief> result;
        if (ids.isEmpty()) return result;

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
        for (qsizetype off = 0; off < missingIds.size(); off += Configs::BATCH_LIMIT_READ) {
            QString idList;
            for (const int id : missingIds.mid(off, Configs::BATCH_LIMIT_READ)) {
                if (!idList.isEmpty()) idList += ",";
                idList += QString::number(id);
            }
            const std::string sql = "SELECT id, gid, name, type FROM profiles WHERE id IN (" + idList.toStdString() + ")";
            auto query = db.query(sql);
            if (!query) continue;
            while (query->executeStep()) {
                const int id = query->getColumn(0).getInt();
                byId[id] = {id, query->getColumn(1).getInt(), QString::fromStdString(query->getColumn(2).getText()),
                            QString::fromStdString(query->getColumn(3).getText())};
            }
        }
        for (const int id : ids) {
            if (const auto it = byId.find(id); it != byId.end()) result.append(it->second);
        }
        return result;
    }

    std::shared_ptr<Profile> ProfilesRepo::GetProfileByName(const QString& name) {
        auto query = db.query("SELECT id FROM profiles WHERE name = ? LIMIT 1", name.toStdString());
        if (!query || !query->executeStep()) {
            return nullptr;
        }
        
        int id = query->getColumn(0).getInt();
        return GetProfile(id);
    }

    QList<std::pair<int, QString> > ProfilesRepo::GetAllProfileIDNameMapped() {
        auto query = db.query("SELECT id, name FROM profiles ORDER BY id");
        if (!query) return {};
        QList<std::pair<int, QString> > res;
        while (query->executeStep()) {
            res.append({query->getColumn(0).getInt(), QString(query->getColumn(1).getString().c_str())});
        }
        return res;
    }

    QStringList ProfilesRepo::GetAllProfileNames() {
        auto query = db.query("SELECT name FROM profiles ORDER BY id");
        if (!query) return {};
        QStringList names;
        while (query->executeStep()) {
            names.append(QString(query->getColumn(0).getString().c_str()));
        }
        return names;
    }

    bool ProfilesRepo::BatchDeleteProfiles(QList<int>& ids, bool stopRunningProfile, bool interactive, QList<HopReference>* clearedHops) {
        QSet<int> groupIDs;
        if (const int startedId = Engine::Lifecycle::ResumeTargetId(); ids.contains(startedId)) {
            if (stopRunningProfile) Engine::Lifecycle::StopRunningProfile(false, true, false, interactive);
            else ids.removeAll(startedId);
        }
        if (ids.isEmpty()) return true;
        auto profiles = GetProfileBatch(ids);
        QList<int> existing;
        for (const auto& ent : profiles) {
            groupIDs.insert(ent->gid);
            existing << ent->id;
        }
        const std::vector<int> idVec(ids.begin(), ids.end());
        const bool deleted = DeleteAndForget([&](QList<int>& deletedIds) {
            const bool ok = db.transaction("ProfilesRepo::BatchDeleteProfiles", [&] {
                db.execDeleteByIdInThrow("profiles", "id", idVec);
                return true;
            });
            if (ok) deletedIds = existing;
            return ok;
        });
        // Listings change only once the rows are gone, so a failed delete leaves no unlisted rows behind.
        if (!deleted) return false;
        for (auto groupID : groupIDs) {
            auto group = dataManager->groupsRepo->GetGroup(groupID);
            if (!group) {
                MW_show_log("Could not find group with id " + Int2String(groupID) + "; its profiles were deleted anyway");
                continue;
            }
            group->RemoveProfileBatch(ids);
            dataManager->groupsRepo->Save(group);
        }
        auto cleared = dataManager->groupsRepo->ClearHopReferences(QSet<int>(existing.cbegin(), existing.cend()));
        if (clearedHops != nullptr) *clearedHops = std::move(cleared);
        return true;
    }

    bool ProfilesRepo::DeleteAndForget(const std::function<bool(QList<int>& deletedIds)>& deleteRows) {
        QList<int> deletedIds;
        {
            QMutexLocker locker(&mutex);
            if (!deleteRows(deletedIds)) return false;
            for (const int id : deletedIds) identityMap.erase(id);
            ++revision;
        }
        RemoveTailscaleState(deletedIds);
        return true;
    }

    QList<int> ProfilesRepo::GetAllProfileIds() const {
        QList<int> ids;
        auto query = db.query("SELECT id FROM profiles ORDER BY id");
        if (query) {
            while (query->executeStep()) {
                ids.append(query->getColumn(0).getInt());
            }
        }
        return ids;
    }

    QList<int> ProfilesRepo::GetProfileIdsByType(const QString& type) const {
        QList<int> ids;
        auto query = db.query("SELECT id FROM profiles WHERE type = ? ORDER BY id", type.toStdString());
        if (query) {
            while (query->executeStep()) {
                ids.append(query->getColumn(0).getInt());
            }
        }
        return ids;
    }

    QList<int> ProfilesRepo::GetProfileIdsByTypeContaining(const QString& type, const QString& needle) const {
        QList<int> ids;
        auto query = db.query("SELECT id FROM profiles WHERE type = ? AND instr(lower(outbound_json), ?) > 0 ORDER BY id",
                              type.toStdString(), needle.toLower().toStdString());
        if (query) {
            while (query->executeStep()) ids.append(query->getColumn(0).getInt());
        }
        return ids;
    }

    int ProfilesRepo::NewProfileID() const {
        auto query = db.query("UPDATE entity_ids SET profile_last_id = profile_last_id + 1 RETURNING profile_last_id");
        if (query && query->executeStep()) {
            return query->getColumn(0).getInt();
        }
        return 0;
    }

    int ProfilesRepo::NewProfileIDRange(int n) const {
        if (n <= 0) return 0;
        // RETURNING gives the new value (old + n), so the first id is newValue - n + 1.
        auto query = db.query("UPDATE entity_ids SET profile_last_id = profile_last_id + ? RETURNING profile_last_id", n);
        if (query && query->executeStep()) {
            int newValue = query->getColumn(0).getInt();
            return newValue - n + 1;
        }
        return 0;
    }

    bool ProfilesRepo::Save(const std::shared_ptr<Profile>& profile) {
        if (!profile || profile->id < 0) {
            return false;
        }
        const auto row = profileToInsertRow(profile.get(), profile->id, profile->gid);

        QMutexLocker locker(&mutex);
        // Under the lock: a row deleted after the UPDATE must not come back through the identity map.
        const int changed = updateRow(row);
        if (changed > 0) {
            identityMap[profile->id] = std::weak_ptr<Profile>(profile);
            ++revision;
            return true;
        }
        locker.unlock();
        if (changed == 0) LOG_DEBUG(QString("Profile %1 was deleted; not saving it").arg(profile->id));
        return false;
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
        db.transaction("SaveTrafficBatch", [&] {
            for (const auto& p : valid) {
                db.execThrow("UPDATE profiles SET traffic_dl = ?, traffic_up = ? WHERE id = ?",
                             static_cast<long long>(p->traffic_downlink),
                             static_cast<long long>(p->traffic_uplink),
                             p->id);
            }
            return true;
        });
    }

    void ProfilesRepo::SaveBatch(const QList<std::shared_ptr<Profile>>& profiles) {
        QList<std::shared_ptr<Profile>> valid;
        for (const auto& p : profiles) {
            if (p && p->id >= 0) valid.append(p);
        }
        if (valid.isEmpty()) return;
        writer.start([valid, this] {
            std::vector<ProfileInsertRow> rows;
            rows.reserve(valid.size());
            for (const auto& p : valid) {
                rows.push_back(profileToInsertRow(p.get(), p->id, p->gid));
            }
            QList<std::shared_ptr<Profile>> saved;
            QMutexLocker locker(&mutex);
            const bool ok = db.transaction("ProfilesRepo::SaveBatch", [&] {
                const auto stmt = db.queryThrow(kProfilesRepoUpdateSql);
                for (size_t i = 0; i < rows.size(); ++i) {
                    stmt->reset();
                    profilesRepoBindUpdate(*stmt, rows[i]);
                    if (stmt->exec() > 0) saved << valid[static_cast<qsizetype>(i)];
                }
                db.countWrites(static_cast<int>(rows.size()));
                return true;
            });
            if (!ok) return;
            for (const auto& p : saved) identityMap[p->id] = std::weak_ptr<Profile>(p);
            if (!saved.isEmpty()) ++revision;
            locker.unlock();
            if (const auto skipped = valid.size() - saved.size(); skipped > 0) {
                LOG_DEBUG(QString("SaveBatch skipped %1 deleted profiles").arg(skipped));
            }
        });
    }

    void ProfilesRepo::SaveColumns(const QList<std::shared_ptr<Profile>>& profiles, ProfileColumns columns) {
        std::vector<ProfilesRepoColumnRow> rows;
        rows.reserve(profiles.size());
        for (const auto& p : profiles) {
            if (!p || p->id < 0) continue;
            ProfilesRepoColumnRow row;
            row.id = p->id;
            row.latency = p->latency;
            row.latencyAt = static_cast<long long>(p->latency_at);
            if (columns.testFlag(ProfileColumn::ExitIp)) {
                row.ipOut = p->ip_out.toStdString();
                row.testCountry = p->test_country.toStdString();
            }
            if (columns.testFlag(ProfileColumn::Speed)) {
                row.dlSpeed = p->dl_speed.toStdString();
                row.ulSpeed = p->ul_speed.toStdString();
            }
            if (columns.testFlag(ProfileColumn::ServiceChecks)) row.serviceChecks = p->service_checks.toStdString();
            rows.push_back(std::move(row));
        }
        if (rows.empty() || !columns) return;

        std::string sql = "UPDATE profiles SET ";
        if (columns.testFlag(ProfileColumn::Latency)) sql += "latency = ?, latency_at = ?, ";
        if (columns.testFlag(ProfileColumn::ExitIp)) sql += "ip_out = ?, test_country = ?, ";
        if (columns.testFlag(ProfileColumn::Speed)) sql += "dl_speed = ?, ul_speed = ?, ";
        if (columns.testFlag(ProfileColumn::ServiceChecks)) sql += "service_checks = ?, ";
        sql += "updated_at = strftime('%s', 'now') WHERE id = ?";

        writer.start([this, rows = std::move(rows), sql = std::move(sql), columns, held = profiles] {
            int written = 0;
            const bool ok = db.transaction("ProfilesRepo::SaveColumns", [&] {
                const auto stmt = db.queryThrow(sql);
                for (const auto& row : rows) {
                    stmt->reset();
                    int i = 1;
                    if (columns.testFlag(ProfileColumn::Latency)) {
                        stmt->bind(i++, row.latency);
                        stmt->bind(i++, static_cast<int64_t>(row.latencyAt));
                    }
                    if (columns.testFlag(ProfileColumn::ExitIp)) {
                        stmt->bind(i++, row.ipOut);
                        stmt->bind(i++, row.testCountry);
                    }
                    if (columns.testFlag(ProfileColumn::Speed)) {
                        stmt->bind(i++, row.dlSpeed);
                        stmt->bind(i++, row.ulSpeed);
                    }
                    if (columns.testFlag(ProfileColumn::ServiceChecks)) stmt->bind(i++, row.serviceChecks);
                    stmt->bind(i, row.id);
                    written += stmt->exec();
                }
                db.countWrites(static_cast<int>(rows.size()));
                return true;
            });
            if (ok && written > 0) ++revision;
        });
    }
}
