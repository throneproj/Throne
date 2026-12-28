#pragma once

#include "Database.h"
#include "include/database/entities/Profile.h"
#include <3rdparty/SQLiteCpp/include/SQLiteCpp.h>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <QFlags>
#include <QSet>
#include <QString>
#include <QThreadPool>

namespace Configs {
    struct HopReference;

    // Test-result columns for ProfilesRepo::SaveColumns.
    enum class ProfileColumn {
        Latency = 0x1,       // latency, latency_at
        ExitIp = 0x2,        // ip_out, test_country
        Speed = 0x4,         // dl_speed, ul_speed
        ServiceChecks = 0x8, // service_checks
    };
    Q_DECLARE_FLAGS(ProfileColumns, ProfileColumn)
    Q_DECLARE_OPERATORS_FOR_FLAGS(ProfileColumns)

    class ProfilesRepo {
    private:
        Database& db;
        mutable std::mutex mutex;
        mutable std::map<int, std::weak_ptr<Profile>> identityMap;
        std::atomic<quint64> revision{0};

        // One thread, so queued writes land in the order they were queued; drained by the destructor.
        QThreadPool writer;

    public:
        explicit ProfilesRepo(Database& database);

        ~ProfilesRepo();

        ProfilesRepo(const ProfilesRepo&) = delete;
        ProfilesRepo& operator=(const ProfilesRepo&) = delete;

        // Not saved yet: id stays -1 until AddProfile.
        [[nodiscard]] static std::shared_ptr<Profile> NewProfile(const QString &type);

        // A private copy under the same id, without the results and counters; nullptr for a type this version does not know.
        [[nodiscard]] static std::shared_ptr<Profile> CloneProfile(const Profile &source);

        // To the end of group gid. False when the group is gone or it could not be stored; its id is still -1 then.
        bool AddProfile(std::shared_ptr<Profile>& profile, int gid);
        
        // AddProfile for those with id -1, all or none of them; leaves a kept sort to the caller.
        bool AddProfileBatch(QList<std::shared_ptr<Profile>>& profiles, int gid);

        // To the end of group gid, all or none of them. The moved ids; empty when the group is gone or nothing could be stored.
        QList<int> MoveProfiles(const QList<std::shared_ptr<Profile>>& profiles, int gid);
        
        std::shared_ptr<Profile> GetProfile(int id) const;

        // The ids GetProfile would not find, without loading the others; nullopt after a reported database error.
        std::optional<QSet<int>> MissingIds(const QSet<int>& ids) const;

        // Those of ids whose URL test failed, each once and in ids order. Loads no profile; a live one answers from memory, so
        // results still queued on the writer count. Empty after a reported database error.
        QList<int> UnavailableAmong(const QList<int>& ids) const;

        QList<std::shared_ptr<Profile>> GetProfileBatch(QList<int> ids);

        QList<std::pair<int, QString> > GetProfileIDNameMappedBatch(QList<int> ids);

        struct Brief {
            int id = -1;
            int gid = -1;
            QString name;
            QString type;
        };

        // The ids that exist, in ids order, without loading a profile: live objects as they are, the rest from their rows.
        QList<Brief> GetProfileBriefs(const QList<int>& ids) const;

        std::shared_ptr<Profile> GetProfileByName(const QString &name);

        QList<std::pair<int, QString> > GetAllProfileIDNameMapped();

        // A running profile in ids is stopped (interactive per the flag) when stopRunningProfile, else dropped from ids.
        // Their groups lose them from the lists and as front or landing proxy in the same step. False when nothing could be deleted.
        // onlyIn: the group ids was read from; a profile moved to another one since is dropped from ids too.
        bool BatchDeleteProfiles(QList<int>& ids, bool stopRunningProfile = false, bool interactive = true,
                                 QList<HopReference>* clearedHops = nullptr, int onlyIn = -1);

        // Runs deleteRows under this repo's lock; when it returns true, the ids it filled leave the identity map, and once the lock
        // is released their Tailscale and NetBird state folders go too. Lock order: this repo, then GroupsRepo.
        bool DeleteAndForget(const std::function<bool(QList<int>& deletedIds)>& deleteRows);
        
        QList<int> GetAllProfileIds() const;

        QList<int> GetProfileIdsByType(const QString& type) const;

        // Updates the existing row only: false for id < 0, for a deleted id, which is not written back, and when it could not
        // be stored.
        bool Save(const std::shared_ptr<Profile>& profile);

        // Queued on the writer with the values of now; a deleted id matches no row.
        bool SaveTraffic(const std::shared_ptr<Profile>& profile);

        void SaveTrafficBatch(const QList<std::shared_ptr<Profile>>& profiles);

        // Only these columns, with the values of now, in one transaction on the writer; skips null profiles, id < 0 and
        // deleted ids, and leaves the identity map alone. Holds the profiles until the commit, for UnavailableAmong.
        void SaveColumns(const QList<std::shared_ptr<Profile>>& profiles, ProfileColumns columns);

        // Returns once the writes queued before the call have landed, false after timeoutMs. The repo is never destroyed, so
        // exit waits here too.
        bool WaitForWrites(int timeoutMs);

        // Any thread; moves with every write except the traffic-only ones (SaveTraffic, SaveTrafficBatch).
        quint64 Revision() const { return revision.load(); }
    };
}
