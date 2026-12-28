#pragma once

#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

#include "include/configs/HopPath.h"
#include "include/configs/generate.h"

namespace Stats
{
    struct AutoSelectorMemberView
    {
        QString tag;
        int profileID = -1;
        QString name;
        int rank = 0;
        QString state; // ok | degraded | untested | dead | cooldown | suspect | stalled
        bool selected = false;
        bool selectedUDP = false;
        bool pinned = false;
        bool qualified = false;
        bool active = false;
        int averageMs = 0;
        int deviationMs = 0;
        int minMs = 0;
        int maxMs = 0;
        int samples = 0;
        int failures = 0;
        int probes = 0;
        int dialTotal = 0;
        int dialFail = 0;
        qint64 lastOKms = 0;
        qint64 lastProbeMs = 0;
        qint64 cooldownUntilMs = 0;
        QString lastError;
        int priority = 0; // tier index, 0 = most preferred
        int streak = 0;   // successful checks in a row since the last failure
        qint64 lastFailureMs = 0;
        // Passive scoring, from the real connections the member carried.
        int firstByteMs = 0; // time-weighted average, 0 = none yet
        int passiveAnswered = 0;
        int passiveFailed = 0;
        // Decayed and rounded: what the suspect rule weighs.
        int recentAnswered = 0;
        int recentFailed = 0;
        qint64 suspectUntilMs = 0;
        // When a poll first found it stalled; the core does not say when it checked.
        qint64 stalledSinceMs = 0;

        [[nodiscard]] bool isDead() const { return state == "dead"; }
        [[nodiscard]] bool isUsable() const { return state == "ok" || state == "degraded"; }
        // Passes its probes, but recent real connections mostly fail.
        [[nodiscard]] bool isSuspect() const { return state == "suspect"; }
        // Passes its probes, but froze when the core loaded more through it.
        [[nodiscard]] bool isStalled() const { return state == "stalled"; }

        [[nodiscard]] bool hasProblem() const
        {
            return state == "dead" || state == "cooldown" || state == "degraded" || state == "suspect" || state == "stalled";
        }
    };

    struct AutoSelectorView
    {
        bool valid = false;
        QString groupTag;
        int profileID = -1;
        QString name;
        // Only routing rules use it. Such a selector keeps up with a part of its profiles at a time and rests while unused.
        bool forRule = false;
        QString phase; // starting | probing | searching | ready | idle | suspended
        QString selectedTag;
        QString selectedName;
        int selectedProfileID = -1;
        // May differ from selectedTag: the pin is a preference, ranking still overrides an unhealthy member.
        QString pinnedTag;
        QString pinnedName;
        bool balance = false;
        QString balanceMode;
        // Core froze its ranking (local network down); nothing may be judged broken while this is set.
        bool suspended = false;
        qint64 suspendedSinceMs = 0;
        // Members dial through chain hops in front of the selector.
        bool upstream = false;
        int membersTotal = 0;
        int membersProbed = 0;
        int membersAlive = 0;
        int membersQualified = 0;
        int membersCooldown = 0;
        int probesInFlight = 0;
        int roundsCompleted = 0;
        qint64 lastRoundMs = 0;
        qint64 nextRoundMs = 0;
        qint64 lastSwitchMs = 0;
        QString lastSwitchReason;
        qint64 updatedAtMs = 0;
        qint64 exhaustedSinceMs = 0;
        QList<AutoSelectorMemberView> members;
        QString strategy; // latency | priority
        // What a recovered higher-tier member must pass before the selector moves back up to it.
        int failbackChecks = 0;
        qint64 failbackDelayMs = 0;
        // Indexed by priority; the last entry names the members that match no tier.
        QStringList tierLabels;
        bool passive = false;
        // Sites holding the member that last answered them.
        int sitesRemembered = 0;

        [[nodiscard]] QString summary() const;

        [[nodiscard]] QString detail() const;

        [[nodiscard]] bool prioritized() const { return strategy == "priority"; }

        [[nodiscard]] QString tierLabel(int priority) const;

        // -1 while no member is selected.
        [[nodiscard]] int selectedPriority() const;
    };

    class AutoSelectorMonitor : public QObject
    {
        Q_OBJECT

    public:
        // Without any selector the monitor goes back to sleep.
        void SetBuild(const QList<Configs::AutoSelectorBuildInfo> &main, const QList<Configs::AutoSelectorBuildInfo> &rules);

        void Clear();

        // Runs on its own thread; polls only while a selector is running.
        void Loop();

        // The main profile's first, then those of the routing rules.
        [[nodiscard]] QList<AutoSelectorView> Snapshots() const;

        [[nodiscard]] bool Active() const;

        // UI thread. Both return at once; done runs there with the error, empty on success.
        void RequestRecheck(const QString &groupTag, const std::function<void(const QString &error)> &done) const;

        // An empty `member` restores automatic selection.
        void RequestSelect(const QString &groupTag, const QString &member, const std::function<void(const QString &error)> &done = {});

        void PersistHealth();

    signals:
        void updated();
        // For the main profile's selector only. Emitted once every member has been unusable for the grace period while the local network is fine.
        void poolExhausted(int profileID);

    private:
        struct Selector
        {
            AutoSelectorView view;
            QHash<QString, int> tagToProfile;
            QHash<QString, QString> tagToName;
            // See AutoSelectorBuildInfo.
            Configs::PathKeys pathKeys;
            QSet<int> warmed;
        };

        void poll();

        // Under mutex. Whether the pool has been down long enough to be rebuilt now.
        bool noteExhaustion(AutoSelectorView &view, qint64 now);

        mutable QMutex mutex;
        QList<Selector> selectors;

        qint64 exhaustedSince = 0;
        qint64 lastRebuildRequest = 0;
        int rebuildBackoffSecs = 0;
        // Until then a usable member does not reset the backoff.
        qint64 backoffHeldUntil = 0;
        qint64 lastHealthPersist = 0;
    };

    extern AutoSelectorMonitor *autoSelectorMonitor;

    constexpr int kPoolExhaustedGraceSecs = 20;
    // Doubled on each consecutive rebuild, up to the max.
    constexpr int kRebuildBackoffMinSecs = 60;
    constexpr int kRebuildBackoffMaxSecs = 600;
    constexpr int kHealthPersistSecs = 60;
} // namespace Stats
