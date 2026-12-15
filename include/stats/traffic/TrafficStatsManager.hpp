#pragma once

#include <QString>
#include <QHash>
#include <QMutex>
#include <atomic>

#include "include/database/TrafficStatsRepo.h"

namespace Stats {
    // Direct (non-proxied) egress; negative so it cannot collide with a real profile id.
    constexpr int DIRECT_STAT_PROFILE_ID = -101;

    // Speed-test bytes bypass the clash tracker, so they are credited explicitly under this synthetic app.
    inline const QString SPEEDTEST_APP_NAME = QStringLiteral("Speedtest");

    class TrafficStatsManager {
    public:
        // Idempotent; requires the database manager to already exist.
        void Init();

        void AddConfigDelta(int profileId, long long up, long long down);

        void AddAppDelta(const QString& processName, const QString& path,
                         long long up, long long down, bool direct);

        void Flush();

        void SnapshotConfigMeta(int profileId, const QString& name, const QString& groupName,
                                const QString& type, const QString& serverAddress);
        void EnsureDirectMeta();

    private:
        struct Delta { long long up = 0; long long down = 0; };
        struct AppDelta { Delta proxy; Delta direct; };

        QMutex mu; // guards the accumulators + currentBucket
        QHash<int, Delta> configAccum;
        QHash<QString, AppDelta> appAccum;
        QHash<QString, QString> appMetaSeen; // process name -> last path written to app_meta
        long long currentBucket = 0; // minute-aligned epoch secs; 0 = nothing yet

        std::atomic<bool> started{false};

        // Caller holds mu.
        void drainLocked(long long bucket, QList<Configs::ConfigTrafficRow>& cfg,
                         QList<Configs::AppTrafficRow>& app);
        // Call off-lock.
        void writeRows(const QList<Configs::ConfigTrafficRow>& cfg,
                       const QList<Configs::AppTrafficRow>& app);

        void runRollupOnce();

        [[nodiscard]] static bool aggregationDisabled();
    };

    extern TrafficStatsManager* trafficStatsManager;
}
