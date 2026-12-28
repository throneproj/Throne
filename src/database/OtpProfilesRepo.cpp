#include "include/database/OtpProfilesRepo.h"

#include <QMutexLocker>

#include "include/database/EntityTable.h"

namespace Configs {
    namespace {
        const EntityTable<OtpProfile> &otpProfilesRepoTable() {
            using Column = EntityColumn<OtpProfile>;
            static const EntityTable<OtpProfile> table("otp_profiles", {
                Column::text<&OtpProfile::name>("name", "TEXT NOT NULL DEFAULT ''"),
                Column::text<&OtpProfile::issuer>("issuer", "TEXT NOT NULL DEFAULT ''"),
                Column::text<&OtpProfile::secret>("secret", "TEXT NOT NULL DEFAULT ''"),
                Column::number<&OtpProfile::algorithm>("algorithm", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&OtpProfile::type>("type", "INTEGER NOT NULL DEFAULT 0"),
                Column::number<&OtpProfile::digits>("digits", "INTEGER NOT NULL DEFAULT 6"),
                Column::number<&OtpProfile::period>("period", "INTEGER NOT NULL DEFAULT 30"),
                Column::number<&OtpProfile::counter>("counter", "INTEGER NOT NULL DEFAULT 0"),
                {"sort_order", "INTEGER NOT NULL DEFAULT 0", {}, {}, "(SELECT COALESCE(MAX(sort_order), 0) + 1 FROM otp_profiles)"},
            });
            return table;
        }
    }

    OtpProfilesRepo::OtpProfilesRepo(Database &database) : db(database) {
        otpProfilesRepoTable().create(db);
    }

    std::shared_ptr<OtpProfile> OtpProfilesRepo::otpProfileFromRow(SQLite::Statement &stmt) const {
        auto &known = identityMap[stmt.getColumn(0).getInt()];
        auto profile = known.lock();
        if (profile == nullptr) known = profile = otpProfilesRepoTable().entityOf(Database::rowOf(stmt));
        return profile;
    }

    std::shared_ptr<OtpProfile> OtpProfilesRepo::NewOtpProfile() {
        return std::make_shared<OtpProfile>();
    }

    bool OtpProfilesRepo::AddOtpProfile(std::shared_ptr<OtpProfile> &profile) {
        if (!profile || profile->id >= 0) return false;
        QMutexLocker locker(&mutex);
        int id = -1;
        const bool added = db.write("OtpProfilesRepo::AddOtpProfile", [&] {
            auto row = otpProfilesRepoTable().rowOf(*profile);
            row.front() = id = db.nextId("otp_profile_last_id");
            db.writeRows(otpProfilesRepoTable().upsert, {row});
        });
        if (!added) return false;
        profile->id = id;
        identityMap[id] = profile;
        return true;
    }

    std::shared_ptr<OtpProfile> OtpProfilesRepo::GetOtpProfile(int id) const {
        QMutexLocker locker(&mutex);
        if (const auto it = identityMap.find(id); it != identityMap.end()) {
            if (auto living = it->second.lock()) return living;
        }
        std::shared_ptr<OtpProfile> profile;
        db.read(otpProfilesRepoTable().select + " WHERE id = ?", [&](SQLite::Statement &row) { profile = otpProfileFromRow(row); }, id);
        return profile;
    }

    bool OtpProfilesRepo::DeleteOtpProfile(int id) {
        QMutexLocker locker(&mutex);
        if (!db.write("OtpProfilesRepo::DeleteOtpProfile", [&] { db.deleteByIds("otp_profiles", {id}); })) return false;
        identityMap.erase(id);
        return true;
    }

    QList<std::shared_ptr<OtpProfile>> OtpProfilesRepo::GetAllOtpProfiles() const {
        QList<std::shared_ptr<OtpProfile>> profiles;
        QMutexLocker locker(&mutex);
        db.read(otpProfilesRepoTable().select + " ORDER BY sort_order, id", [&](SQLite::Statement &row) { profiles << otpProfileFromRow(row); });
        return profiles;
    }

    bool OtpProfilesRepo::Save(const std::shared_ptr<OtpProfile> &profile) {
        if (!profile || profile->id < 0) return false;
        QMutexLocker locker(&mutex);
        const auto row = otpProfilesRepoTable().rowOf(*profile);
        if (!db.write("OtpProfilesRepo::Save", [&] { db.writeRows(otpProfilesRepoTable().upsert, {row}); })) return false;
        identityMap[profile->id] = profile;
        return true;
    }

    bool OtpProfilesRepo::UpdateOtpProfilesOrder(const QList<int> &idsInOrder) {
        return db.write("OtpProfilesRepo::UpdateOtpProfilesOrder", [&] {
            for (int i = 0; i < idsInOrder.size(); ++i) {
                db.execThrow("UPDATE otp_profiles SET sort_order = ? WHERE id = ?", i + 1, idsInOrder[i]);
            }
        });
    }
} // namespace Configs
