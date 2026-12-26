#pragma once

#include <QHash>
#include <QList>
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

#include "include/configs/HopPath.h"
#include "include/database/entities/Profile.h"
#include "include/engine/EngineTypes.h"
#include "include/engine/tests/ServiceChecks.h"

namespace Engine {
    class EnginePolicy;
    class TestObserver;
    struct TestRunnerProbe;
    struct TestRunnerSpeedRun;
    struct TestRunnerTarget;

    // Not a QObject: queued signals would reorder the synchronous progress path.
    class TestRunner {
    public:
        // Any thread; the running profile, or null.
        using RunningSnapshot = std::function<std::shared_ptr<Configs::Profile>()>;

        // Main thread, after a profile's URL result is applied and again if it then turns out to stall, never for an
        // inconclusive one; a late result poll can still call it after onFinished.
        using ResultHook = std::function<void(const std::shared_ptr<Configs::Profile>&)>;

        // failed: the profiles this URL test found unavailable, with the settings they failed with; none after a stop.
        using UrlFinish = std::function<void(const Configs::PathKeys& failed)>;

        struct ChainStepResult {
            int hop = -1;
            bool alone = false;
            // Profile::latency semantics.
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
                         const ResultHook& onResult = {}, const TestSkips& skipped = {});

        // Waits out a running session instead of refusing it; returns at once and is safe from any thread.
        void queueUrlTests(const QList<int>& profileIDs, const UrlFinish& onFinished, bool interactive = true);

        bool runIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished = {}, bool interactive = true);

        // queueUrlTests for the IP test.
        void queueIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive = true);

        bool runSpeedTests(const QList<int>& profileIDs, bool testCurrent = false,
                           const std::function<void()>& onFinished = {}, bool interactive = true, const TestSkips& skipped = {});

        // Never automatic: every profile sends about 20 requests to third-party services.
        static constexpr int kMaxServiceCheckProfiles = 100;
        bool runServiceChecks(const QList<int>& profileIDs, const std::function<void()>& onFinished = {}, bool interactive = true);

        // The running profile, through the running core's own proxy outbound.
        bool runCurrentServiceCheck(const std::function<void()>& onFinished = {}, bool interactive = true);

        // Each step tests only the profiles the step before passed: URL test, then service check, then speed test.
        bool runCompoundTests(const QList<int>& profileIDs, const CompoundPlan& plan, const std::function<void()>& onFinished = {},
                              bool interactive = true, const TestSkips& skipped = {});

        // Refused while another test runs. Saves nothing; onDone runs once, on a test thread.
        bool runChainStepTest(const QList<int>& hops, int gid, const std::function<void(const ChainStepReport&)>& onDone);

        void stop();

        bool isRunning();

        bool isTestingCurrent() const { return testingCurrent_.load(); }

        // Whether stop() was called since the latest session started.
        bool stopRequested() const { return stopRequested_.load(); }

    private:
        // False, after telling the user, while another test holds the session; wait blocks until it is free instead.
        bool beginSession(bool interactive, bool wait = false);

        // With the session held and before its thread starts, so a stop() in between still counts.
        void resetSession(bool interactive);

        void endSession(const std::function<void()>& onFinished);

        // Latency or Ip.
        bool runLatencyGroup(TestKind kind, const QList<int>& requestedIDs, const UrlFinish& onFinished,
                             bool waitForSession = false, bool interactive = true, const ResultHook& onResult = {}, const TestSkips& skipped = {});

        bool runServiceSession(const QList<int>& requestedIDs, bool testCurrent, const std::function<void()>& onFinished, bool interactive);

        // The passes run on a session's own thread with the session held; they return the tested ids by group.
        QHash<int, QList<int>> latencyPass(TestKind kind, const QList<int>& profileIDs, const ResultHook& onResult);

        void servicePass(const QList<int>& profileIDs, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                         const QStringList& only);

        QHash<int, QList<int>> speedPass(const QList<int>& profileIDs);

        // Ends early once the tests are stopped or the core is gone.
        QHash<int, QList<int>> runBatches(TestKind kind, const QList<int>& profileIDs, int batchSize,
                                          const std::function<void(const TestRunnerTarget&)>& probe);

        void runPolledProbe(const TestRunnerTarget& target, const TestRunnerProbe& probe);

        void runUrlProbe(const TestRunnerTarget& target, const ResultHook& onResult);

        void runIpProbe(const TestRunnerTarget& target);

        void runServiceProbe(const TestRunnerTarget& target, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                             const QStringList& only);

        void runSpeedProbe(const TestRunnerTarget& target);

        void noteFailed(int id, const QByteArray& pathKey);

        // failed_, or nothing after a stop; empties it for the next session.
        Configs::PathKeys takeFailed();

        void reportProbeFailure(const QString& failedText, const QString& coreError, int contextID) const;

        QString contextName(int entID) const;

        // -1 while nothing runs.
        int runningProfileId() const;
        bool targetStillCurrent(const TestRunnerTarget& target) const;

        bool staleGen(quint64 gen) const { return sessionGen_.load() != gen; }

        void pollSpeedTest(const std::shared_ptr<TestRunnerSpeedRun>& run);

        // Puts back the dl/ul on every polled profile that got no result.
        void restorePolledSpeeds();

        // Tests bypass the clash tracker, so their bytes are counted only here. result holds the test's totals so far.
        void creditTraffic(TestRunnerSpeedRun& run, const std::shared_ptr<Configs::Profile>& profile, const libcore::SpeedTestResult& result);

        // The session worker writes these before onFinished. The API reads them only after it runs.
        TestSkips skipped_;
        void recordSkip(int id, TestKind kind, const QString &reason);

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

        // The profiles the running session's URL test found unavailable, with the settings they failed with.
        QMutex failedMutex_;
        Configs::PathKeys failed_;

        // UI thread: the dl/ul each polled profile had before its speed test showed partial values.
        QHash<int, QPair<QString, QString>> speedBefore_;

        // Last, so it is destroyed first, while the members its probes use still exist.
        QThreadPool pool_;
    };
} // namespace Engine
