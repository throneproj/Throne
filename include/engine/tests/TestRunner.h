#pragma once

#include <QHash>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include <atomic>
#include <functional>
#include <memory>

#ifndef Q_MOC_RUN
#include <core/gen/libcore.pb.h>
#endif

#include "include/database/entities/Profile.h"
#include "include/engine/tests/ServiceChecks.h"

namespace Configs {
    class BuildTestConfigResult;
}

namespace Engine {
    class EnginePolicy;
    class TestObserver;

    // Not a QObject: queued signals would reorder the synchronous progress path.
    class TestRunner {
    public:
        // Any thread; the running profile, or null.
        using RunningSnapshot = std::function<std::shared_ptr<Configs::Profile>()>;

        // Main thread, once per profile after its URL result is applied, never for an inconclusive one; a late result poll
        // can still call it after onFinished.
        using ResultHook = std::function<void(const std::shared_ptr<Configs::Profile>&)>;

        struct ChainStepResult {
            int hop = -1;
            bool alone = false;
            // Profile::latency semantics: ms, -1 failed, or kLatencyConnectOnly.
            int latency = 0;
            QString error;
        };

        struct ChainStepReport {
            QString error;
            QSet<int> invalidHops;
            bool hasLanding = false;
            bool aborted = false;
            QList<ChainStepResult> results;
        };

        // policy and observer outlive the runner; a null observer gets a no-op stand-in (headless).
        TestRunner(EnginePolicy* policy, TestObserver* observer, RunningSnapshot runningSnapshot);

        TestRunner(const TestRunner&) = delete;
        TestRunner& operator=(const TestRunner&) = delete;

        // The run* calls return whether a session started; onFinished fires either way, on a refusal before they return.
        bool runUrlTests(const QList<int>& profileIDs, const std::function<void()>& onFinished = {}, bool interactive = true,
                         const ResultHook& onResult = {});

        // Status bar only. On success starting a session, onDone runs once on the main thread.
        bool runCurrentUrlTest(int profileId, const std::function<void(const QString&)>& onDone);

        // Waits out a running session instead of refusing it; returns at once and is safe from any thread.
        void queueUrlTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive = true);

        bool runIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished = {}, bool interactive = true);

        // queueUrlTests for the IP test.
        void queueIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive = true);

        bool runSpeedTests(const QList<int>& profileIDs, bool testCurrent = false,
                           const std::function<void()>& onFinished = {}, bool interactive = true);

        // Never automatic: every profile sends about 20 requests to third-party services.
        static constexpr int kMaxServiceCheckProfiles = 100;
        bool runServiceChecks(const QList<int>& profileIDs, const std::function<void()>& onFinished = {}, bool interactive = true);

        // The running profile, through the running core's own proxy outbound.
        bool runCurrentServiceCheck(const std::function<void()>& onFinished = {}, bool interactive = true);

        struct CompoundPlan {
            bool url = true;
            bool removeUnavailable = false;
            bool services = false;
            bool speed = true;
            // A profile passes the service step only if it reaches every one of these.
            QStringList serviceIds;
        };

        // Each step tests only the profiles the step before passed: URL test, then service check, then speed test.
        bool runCompoundTests(const QList<int>& profileIDs, const CompoundPlan& plan, const std::function<void()>& onFinished = {},
                              bool interactive = true);

        // Refused while another test runs. Saves nothing; onDone runs once, on a test thread.
        bool runChainStepTest(const QList<int>& hops, int gid, const std::function<void(const ChainStepReport&)>& onDone);

        void stop();

        bool isRunning();

        bool isTestingCurrent() const { return testingCurrent_.load(); }

        // Whether stop() was called since the latest session started.
        bool stopRequested() const { return stopRequested_.load(); }

    private:
        enum class LatencyKind { Url, Ip };

        struct Target {
            QString coreConfig;
            QString xrayConfig;
            QStringList xrayFullConfigs;
            QStringList outboundTags;
            QMap<QString, int> tag2entID;
            QString xrayDnsStrategy;
            int entID = -1;
            // Not derivable from an empty outboundTags: a test-current run leaves both empty but wants "proxy".
            bool useDefaultOutbound = false;
            bool testCurrent = false;
            ResultHook onResult;
        };

        bool runLatencyGroup(LatencyKind kind, const QList<int>& requestedIDs,
                             const std::function<void()>& onFinished, bool waitForSession = false, bool interactive = true,
                             const ResultHook& onResult = {});

        // The passes run on a session's own thread with the session held; they return the tested ids by group.
        QHash<int, QList<int>> latencyPass(LatencyKind kind, const QList<int>& profileIDs, const ResultHook& onResult);

        void servicePass(const QList<int>& profileIDs, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                         const QStringList& only);

        QHash<int, QList<int>> speedPass(const QList<int>& profileIDs);

        static QList<Target> latencyTargets(const Configs::BuildTestConfigResult& build);

        bool runUrlProbe(const Target& target, bool reportProgress = true);

        void runIpProbe(const Target& target);

        void runSpeedProbe(const Target& target);

        bool runServiceSession(const QList<int>& requestedIDs, bool testCurrent, const std::function<void()>& onFinished, bool interactive);

        void runServiceProbe(const Target& target, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                             const QStringList& only);

        void reportSessionBusy(bool interactive) const;

        void reportProbeFailure(const QString& failedText, const QString& coreError, int contextID) const;

        QString contextName(int entID) const;

        // -1 while nothing runs.
        int runningProfileId() const;

        bool staleGen(quint64 gen) const { return sessionGen_.load() != gen; }

        void pollSpeedTest(const QMap<QString, int>& tag2entID, bool testCurrent, quint64 gen);

        // Puts back the dl/ul a poll showed on every polled profile outside `stored`.
        void restorePolledSpeeds(const QSet<int>& stored);

        void creditTraffic(const std::shared_ptr<Configs::Profile>& profile, const QString& tag,
                           qint64 curUp, qint64 curDown);

        EnginePolicy* policy_;
        TestObserver* observer_;
        RunningSnapshot runningSnapshot_;

        // Held for a whole sweep, so it must never double as a per-batch latch.
        QMutex session_;
        // A poll thread is not joined, so a late tick must not drain the next batch.
        std::atomic<quint64> sessionGen_ = 0;
        std::atomic<bool> stopRequested_ = false;
        std::atomic<bool> testingCurrent_ = false;
        // The running session's flag: an unattended session never prompts for geo assets.
        std::atomic<bool> interactive_ = true;

        // How many of the running URL session's failures the core put down to the local network.
        std::atomic<int> inconclusive_ = 0;

        // Tests bypass the clash tracker, so their bytes are counted only here, diffed per tag.
        QMutex creditMu_;
        QHash<QString, QPair<qint64, qint64>> credited_;

        // UI thread: the dl/ul each polled profile had before its speed test showed partial values.
        QHash<int, QPair<QString, QString>> speedBefore_;

        // Last, so it is destroyed first, while the members its probes use still exist.
        QThreadPool pool_;
    };
} // namespace Engine
