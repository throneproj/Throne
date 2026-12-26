#include "include/engine/tests/TestRunner.h"

#include "include/api/RPC.h"
#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/HopPath.h"
#include "include/configs/common/DnsTunnel.h"
#include "include/configs/generate.h"
#include "include/configs/outbounds/autoselector.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/engine/EnginePolicy.h"
#include "include/engine/EngineTr.h"
#include "include/engine/services/AssetUpdates.h"
#include "include/engine/services/ProfileService.h"
#include "include/engine/tests/TestObserver.h"
#include "include/global/Configs.hpp"
#include "include/global/ExitLookup.hpp"
#include "include/global/Notice.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/stats/traffic/TrafficStatsManager.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QSemaphore>
#include <QSet>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace Engine {
    // What one core test runs: a config of its own, or the one that a batch's other profiles share.
    struct TestRunnerTarget {
        QString coreConfig;
        QString xrayConfig;
        QStringList xrayFullConfigs;
        QStringList outboundTags;
        QStringList vpnExitTags;
        QMap<QString, int> tag2entID;
        // Taken before the build reads the settings, so that any later change shows.
        Configs::PathKeys pathKeys;
        QString xrayDnsStrategy;
        int entID = -1;
        // Not derivable from an empty outboundTags: a test-current run leaves both empty but wants "proxy".
        bool useDefaultOutbound = false;
        bool testCurrent = false;
        // A live route endpoint must be measured by its exact tag, including on a secondary path.
        QString defguardTag;
        Configs::DefguardProbe defguardProbe;
        quint64 connectionGeneration = 0;
    };

    // One profile's result, the same for every polled probe.
    struct TestRunnerAnswer {
        QString tag;
        TestOutcome outcome;
        // Goes to the log.
        QString error;
        // Null leaves the profile as it is.
        std::function<void(Configs::Profile&)> set;
        bool inconclusive = false;
    };

    // What tells the polled probes apart.
    struct TestRunnerProbe {
        Configs::ProfileColumn column;
        QString failedText; // %1: why nothing was tested
        QString errorText;  // %1: the profile, %2: its error
        std::function<QList<TestRunnerAnswer>(bool* ok, QString* coreError)> run;
        // Owns what it uses, as a poll can outlive its probe.
        std::function<QList<TestRunnerAnswer>(bool* ok)> poll;
        TestRunner::ResultHook onResult;
    };

    // One speed test, shared by its polls and its reply.
    struct TestRunnerSpeedRun {
        TestRunnerTarget target;
        quint64 gen = 0;
        // What the core reported ahead of this test, and still does until the first sample of this one.
        libcore::SpeedTestResult before;
        QMutex creditMu;
        // The bytes credited so far.
        qint64 up = 0;
        qint64 down = 0;
    };

    namespace {
        constexpr int kTestRunnerBatchSize = 100;
        constexpr int kTestRunnerLatencyPollIntervalMs = 200;
        constexpr int kTestRunnerSpeedPollIntervalMs = 100;
        constexpr int kTestRunnerPoolThreads = 10;

        QList<int> testRunnerWithoutAutoSelectors(const QList<int>& profileIDs) {
            const auto selectors = Configs::dataManager->profilesRepo->GetProfileIdsByType("autoselector");
            if (selectors.isEmpty()) return profileIDs;
            const QSet<int> skip(selectors.begin(), selectors.end());
            QList<int> filtered;
            filtered.reserve(profileIDs.size());
            for (int id : profileIDs) {
                if (!skip.contains(id)) filtered << id;
            }
            return filtered;
        }

        bool testRunnerIsTestAborted(const QString& error) {
            return error.contains("test aborted") || error.contains("context canceled");
        }

        // Mirror the core's URLTestTimeout, TunnelStartupTimeout, TunnelHandshakeTimeout, normalizeConcurrency and stallTimeout.
        constexpr int kTestRunnerCoreDefaultTimeoutMs = 5000;
        constexpr int kTestRunnerTunnelStartupMs = 5000;
        constexpr int kTestRunnerTunnelHandshakeMs = 10000;
        constexpr int kTestRunnerCoreMaxConcurrency = 100;
        constexpr int kTestRunnerStallCheckMs = 15000;
        constexpr int kTestRunnerRpcSlackMs = 30000;

        // Test/IPTest answer only once the whole batch is done, so the deadline covers its worst case.
        int testRunnerBatchRpcTimeoutMs(const TestRunnerTarget& target, int requestsPerTag, int startupAllowanceMs, bool checkStall = false) {
            const auto& settings = Configs::dataManager->settingsRepo;
            int concurrency = settings->test_concurrent;
            if (concurrency <= 0 || concurrency >= 500) concurrency = kTestRunnerCoreMaxConcurrency;
            qint64 timeoutMs = settings->url_test_timeout_ms > 0 ? settings->url_test_timeout_ms : kTestRunnerCoreDefaultTimeoutMs;
            if (!target.xrayConfig.isEmpty() || !target.xrayFullConfigs.isEmpty()) timeoutMs = qMax<qint64>(timeoutMs, Configs::kFinalMaskTestMinTimeoutMs);
            const qint64 rounds = (qMax<qsizetype>(target.outboundTags.size(), 1) + concurrency - 1) / concurrency;
            const qint64 total = rounds * (kTestRunnerTunnelHandshakeMs + requestsPerTag * timeoutMs + kTestRunnerTunnelStartupMs + startupAllowanceMs) +
                                 (checkStall ? kTestRunnerStallCheckMs : 0) + kTestRunnerRpcSlackMs;
            return static_cast<int>(qMin<qint64>(total, std::numeric_limits<int>::max()));
        }

        int testRunnerStartupAllowanceMs(const TestRunnerTarget& target) {
            const auto& repo = Configs::dataManager->profilesRepo;
            const auto slowest = [&repo](const auto& ids) {
                int allowance = 0;
                for (const int id : ids) allowance = qMax(allowance, Configs::DnsTunnelStartupAllowanceMs(repo->GetProfile(id)));
                return allowance;
            };
            if (target.entID < 0) return slowest(target.tag2entID);
            const auto ent = repo->GetProfile(target.entID);
            // The core also waits for the member the running selector is on; copied, as a rebuild replaces the list.
            const auto selectorEnt = Configs::RunningSelectorOf(ent);
            const auto* selector = selectorEnt != nullptr ? selectorEnt->AutoSelector() : nullptr;
            const auto members = selector != nullptr ? selector->lastBuilt : QList<int>{};
            return Configs::DnsTunnelStartupAllowanceMs(ent) + slowest(members);
        }

        int testRunnerResolveEntID(const QMap<QString, int>& tag2entID, const QString& tag, int fallback) {
            return tag2entID.isEmpty() ? fallback : tag2entID.value(tag, -1);
        }

        // Mirror the core's FetchServersTimeout, its server pings and speedtestTimeout; the slack covers building and closing
        // the test box.
        constexpr int kTestRunnerSpeedServerListMs = 8000;
        constexpr int kTestRunnerSpeedPingMs = 4000;
        constexpr int kTestRunnerSpeedPhaseMs = 5000;
        constexpr int kTestRunnerSpeedSlackMs = 20000;
        constexpr int kTestRunnerSpeedStopWaitMs = 5000;

        // A deadline short of the core's own leaves it testing under the tag the next profile reuses.
        int testRunnerSpeedRpcTimeoutMs(const libcore::SpeedTestRequest& req, int startupAllowanceMs) {
            const bool simple = req.simple_download.value();
            const qint64 phaseMs = req.timeout_ms.value() > 0 ? req.timeout_ms.value()
                                   : simple                   ? kTestRunnerCoreDefaultTimeoutMs
                                                              : kTestRunnerSpeedPhaseMs;
            qint64 total = kTestRunnerTunnelHandshakeMs + kTestRunnerTunnelStartupMs + startupAllowanceMs + kTestRunnerSpeedSlackMs;
            if (simple) {
                total += phaseMs;
            } else {
                total += kTestRunnerSpeedServerListMs + kTestRunnerSpeedPingMs;
                if (req.test_download.value()) total += phaseMs;
                if (req.test_upload.value()) total += phaseMs;
            }
            return static_cast<int>(qMin<qint64>(total, std::numeric_limits<int>::max()));
        }

        bool testRunnerSameSample(const libcore::SpeedTestResult& a, const libcore::SpeedTestResult& b) {
            return a.outbound_tag.value() == b.outbound_tag.value() && a.server_name.value() == b.server_name.value() &&
                   a.dl_bytes.value() == b.dl_bytes.value() && a.ul_bytes.value() == b.ul_bytes.value();
        }

        // For a speed test the GUI gave up on: cancels it and waits, bounded, until the core reports it over.
        void testRunnerStopSpeedTest() {
            bool ok = false;
            API::defaultClient->StopTests(&ok);
            if (!ok) return;
            const QDeadlineTimer deadline(kTestRunnerSpeedStopWaitMs);
            while (!deadline.hasExpired()) {
                bool queried = false;
                const auto state = API::defaultClient->QueryCurrentSpeedTests(&queried);
                if (!queried || !state.is_running.value()) return;
                QThread::msleep(kTestRunnerSpeedPollIntervalMs);
            }
        }

        constexpr int kTestRunnerResultsWaitMs = 15000;

        // Returns once the results queued to the main thread before the call are set and saved; bounded, as a main thread
        // that is shutting down never gets to them.
        void testRunnerAwaitResults() {
            auto* app = QCoreApplication::instance();
            if (app == nullptr || QThread::currentThread() == app->thread()) return;
            if (!runOnUiThreadAndWait([] {}, kTestRunnerResultsWaitMs)) return;
            // What runs after a test may load a profile from the database instead of the identity map.
            Configs::dataManager->profilesRepo->WaitForWrites(kTestRunnerResultsWaitMs);
        }

        // Those of failed in groups that drop their unavailable profiles after a URL test.
        Configs::PathKeys testRunnerAutoClearable(const QHash<int, QList<int>>& tested, const Configs::PathKeys& failed) {
            Configs::PathKeys clearable;
            for (auto it = tested.cbegin(); it != tested.cend(); ++it) {
                const auto group = Configs::dataManager->groupsRepo->GetGroup(it.key());
                if (group == nullptr || !group->auto_clear_unavailable) continue;
                for (const int id : it.value()) {
                    if (failed.contains(id)) clearable.insert(id, failed.value(id));
                }
            }
            return clearable;
        }

        // byGroup: a setting of their groups asks for it, so one that was moved to a group without it meanwhile stays.
        void testRunnerClearUnavailable(const Configs::PathKeys& clearable, bool byGroup) {
            if (clearable.isEmpty()) return;
            MW_show_log("URL test finished, clearing unavailable profiles...");
            // Compared here, as loading a big group would block the main thread.
            const auto ids = clearable.keys();
            QHash<int, QByteArray> otherHops;
            QSet<int> doomed;
            for (qsizetype i = 0; i < ids.size(); i += kTestRunnerBatchSize) {
                for (const auto& profile : Configs::dataManager->profilesRepo->GetProfileBatch(ids.mid(i, kTestRunnerBatchSize))) {
                    if (Configs::PathKey(profile, &otherHops) == clearable.value(profile->id)) doomed.insert(profile->id);
                }
            }
            runOnUiThread([doomed, byGroup]() mutable {
                if (byGroup) {
                    for (const auto& profile : Configs::dataManager->profilesRepo->GetProfileBriefs(doomed.values())) {
                        const auto group = Configs::dataManager->groupsRepo->GetGroup(profile.gid);
                        if (group == nullptr || !group->auto_clear_unavailable) doomed.remove(profile.id);
                    }
                }
                ProfileService::RemoveUnavailable(doomed.values());
            });
        }

        void testRunnerLogInconclusive(int inconclusive) {
            if (inconclusive <= 0) return;
            MW_show_log(MainWindowTr::tr("%n profile(s) could not be tested because the network was unavailable.", nullptr, inconclusive));
        }

        // A profile's new result fields, decided on a test thread and set on the main thread.
        struct TestRunnerUpdate {
            std::shared_ptr<Configs::Profile> ent;
            QByteArray pathKey;
            std::function<void(Configs::Profile&)> set;
            bool inconclusive = false;
            quint64 connectionGeneration = 0;
        };

        using TestRunnerUpdates = QList<TestRunnerUpdate>;

        // Queued, never waited for: a pool thread blocked on the main thread can deadlock the pool's shutdown.
        void testRunnerApply(TestObserver* observer, TestRunnerUpdates updates, Configs::ProfileColumns columns,
                             const TestRunner::ResultHook& onResult = {}) {
            if (updates.isEmpty()) return;
            runOnUiThread([observer, updates = std::move(updates), columns, onResult]() mutable {
                QHash<int, QByteArray> otherHops;
                // The settings were changed under the test, so the result is not theirs.
                updates.removeIf([&](const TestRunnerUpdate& update) {
                    return (update.connectionGeneration && Configs::GetRunningRouteRules().connectionGeneration != update.connectionGeneration) ||
                           Configs::PathKey(update.ent, &otherHops) != update.pathKey;
                });
                if (updates.isEmpty()) return;
                QList<std::shared_ptr<Configs::Profile>> applied;
                QList<int> ids;
                for (const auto& update : updates) {
                    update.set(*update.ent);
                    applied << update.ent;
                    ids << update.ent->id;
                }
                Configs::dataManager->profilesRepo->SaveColumns(applied, columns);
                observer->testedProfilesChanged(ids);
                if (!onResult) return;
                // A ranking sweep must not count a no-network result as measured.
                for (const auto& update : updates) {
                    if (!update.inconclusive) onResult(update.ent);
                }
            });
        }

        // A poll and the final reply can both carry a finished profile; whichever comes first counts it, and whichever first
        // knows its verdict applies it.
        class TestRunnerClaimedTags {
        public:
            bool count(const QString& tag) { return addNew(counted_, tag); }

            bool claim(const QString& tag) { return addNew(claimed_, tag); }

            // Every profile behind an Xray full config that does not start fails with its geo error; the first one reports it.
            bool claimGeoNotice(const AssetUpdates::GeoError& geo) {
                return addNew(geoNotices_, geo.missingCategory ? geo.whichFile + QLatin1Char(':') + geo.needed : QString());
            }

        private:
            bool addNew(QSet<QString>& known, const QString& key) {
                QMutexLocker locker(&mu_);
                const auto before = known.size();
                known.insert(key);
                return known.size() > before;
            }

            QMutex mu_;
            QSet<QString> counted_;
            QSet<QString> claimed_;
            QSet<QString> geoNotices_;
        };

        void testRunnerLogError(EnginePolicy* policy, bool interactive, TestRunnerClaimedTags& claimed, const QString& text,
                                const std::shared_ptr<Configs::Profile>& ent, const QString& error) {
            const auto name = ent->outbound->DisplayTypeAndName();
            if (const auto geo = AssetUpdates::ClassifyGeoError(error); geo.isGeo) {
                if (claimed.claimGeoNotice(geo)) AssetUpdates::HandleXrayGeoError(policy, error, name, interactive);
                return;
            }
            MW_show_log(text.arg(name, error));
        }

        // set is left out for an aborted probe, which says nothing about the profile.
        TestRunnerAnswer testRunnerAnswer(const auto& res, const std::function<void(Configs::Profile&)>& set, int latencyMs = 0) {
            const auto tag = QString::fromStdString(res.outbound_tag.value());
            const auto error = QString::fromStdString(res.error.value());
            if (testRunnerIsTestAborted(error)) return {tag, {TestOutcome::Verdict::Skipped}};
            if (!error.isEmpty()) return {tag, {TestOutcome::Verdict::Failed}, error, set};
            return {tag, {TestOutcome::Verdict::Passed, latencyMs}, {}, set};
        }

        // The VPN profiles whose tunnel was up although their test failed.
        QSet<QString> testRunnerConnectedVpns(const libcore::TestResp& resp) {
            QSet<QString> tags;
            for (const auto& st : resp.vpn_status) {
                if (st.connected.value()) tags.insert(QString::fromStdString(st.tag.value()));
            }
            return tags;
        }

        // In Profile::latency's terms; not for an aborted result.
        int testRunnerLatency(const libcore::URLTestResp& res, const QSet<QString>& connectedVpns) {
            if (res.stalled.value()) return Configs::kLatencyStalled;
            if (res.error.value().empty()) return res.latency_ms.value();
            if (connectedVpns.contains(QString::fromStdString(res.outbound_tag.value()))) return Configs::kLatencyConnectOnly;
            if (res.inconclusive.value()) return Configs::kLatencyInconclusive;
            return -1;
        }

        QList<TestRunnerAnswer> testRunnerUrlAnswers(const std::vector<libcore::URLTestResp>& results, const QSet<QString>& connectedVpns) {
            QList<TestRunnerAnswer> answers;
            for (const auto& res : results) {
                const int latency = testRunnerLatency(res, connectedVpns);
                auto answer = testRunnerAnswer(res, [latency](Configs::Profile& p) { p.SetLatency(latency); }, res.latency_ms.value());
                if (latency == Configs::kLatencyStalled) answer.outcome.verdict = TestOutcome::Verdict::Stalled;
                // Neither a connected VPN nor a dead network is an error of the profile.
                if (latency != -1) answer.error.clear();
                answer.inconclusive = latency == Configs::kLatencyInconclusive;
                answers << answer;
            }
            return answers;
        }

        QList<TestRunnerAnswer> testRunnerIpAnswers(const std::vector<libcore::IPTestRes>& results) {
            QList<TestRunnerAnswer> answers;
            for (const auto& res : results) {
                // A failed lookup clears the old exit.
                const bool failed = !res.error.value().empty();
                const auto ip = failed ? QString() : QString::fromStdString(res.ip.value());
                const auto country = failed ? QString() : QString::fromStdString(res.country_code.value());
                answers << testRunnerAnswer(res, [ip, country](Configs::Profile& p) {
                    p.ip_out = ip;
                    p.test_country = country;
                });
            }
            return answers;
        }

        QList<TestRunnerAnswer> testRunnerServiceAnswers(const std::vector<libcore::ServiceTestResult>& results,
                                                         const QList<ServiceChecks::Category>& categories) {
            QList<TestRunnerAnswer> answers;
            for (const auto& res : results) {
                const auto json = ServiceChecks::ResultJson(res, categories, QDateTime::currentSecsSinceEpoch());
                answers << testRunnerAnswer(res, [json](Configs::Profile& p) { p.service_checks = json; });
            }
            return answers;
        }

        constexpr int kTestRunnerServiceBatchSize = 25;
        constexpr int kTestRunnerServiceConcurrency = 4;
        constexpr int kTestRunnerServiceRequestTimeoutMs = 10000;
        constexpr qint64 kTestRunnerServiceRoundMs = 200000;
        constexpr qint64 kTestRunnerServiceSlackMs = 60000;

        int testRunnerServiceRpcTimeoutMs(qsizetype tagCount) {
            const qint64 rounds = (qMax<qsizetype>(tagCount, 1) + kTestRunnerServiceConcurrency - 1) / kTestRunnerServiceConcurrency;
            return static_cast<int>(qMin<qint64>(rounds * kTestRunnerServiceRoundMs + kTestRunnerServiceSlackMs, std::numeric_limits<int>::max()));
        }

        template <typename Req>
        void testRunnerFillCommonTestReq(Req& req, const TestRunnerTarget& target) {
            for (const auto& tag : target.outboundTags) req.outbound_tags.push_back(tag.toStdString());
            req.config = target.coreConfig.toStdString();
            req.use_default_outbound = target.useDefaultOutbound;
            req.xray_config = target.xrayConfig.toStdString();
            req.need_xray = !target.xrayConfig.isEmpty();
            req.xray_outbound_dns_strategy = target.xrayDnsStrategy.toStdString();
            for (const auto& xc : target.xrayFullConfigs) req.xray_full_configs.push_back(xc.toStdString());
        }

        libcore::TestReq testRunnerUrlRequest(const TestRunnerTarget& target) {
            const auto& settings = Configs::dataManager->settingsRepo;
            libcore::TestReq req;
            testRunnerFillCommonTestReq(req, target);
            req.test_current = target.testCurrent;
            req.url = settings->test_latency_url.toStdString();
            req.max_concurrency = settings->test_concurrent;
            req.test_timeout_ms = settings->url_test_timeout_ms;
            req.check_stall = settings->url_test_check_stall;
            if (!target.defguardTag.isEmpty()) target.defguardProbe.configureLatency(req);
            // The test box dies with the RPC, so the verdict has to be asked for up front.
            for (const auto& tag : target.vpnExitTags) req.vpn_endpoint_tags.push_back(tag.toStdString());
            return req;
        }

        TestRunnerTarget testRunnerSharedTarget(const Configs::BuildTestConfigResult& build) {
            TestRunnerTarget target;
            target.coreConfig = QJsonObject2QString(build.coreConfig, false);
            target.xrayConfig = build.isXrayNeeded ? QJsonObject2QString(build.xrayConfig, false) : "";
            target.xrayFullConfigs = build.xrayFullConfigs;
            target.outboundTags = build.outboundTags;
            target.vpnExitTags = build.vpnExitTags;
            target.tag2entID = build.tag2entID;
            target.xrayDnsStrategy = build.xrayDnsStrategy;
            return target;
        }

        QList<TestRunnerTarget> testRunnerTargets(const Configs::BuildTestConfigResult& build, const Configs::PathKeys& pathKeys) {
            QList<TestRunnerTarget> targets;
            for (auto it = build.fullConfigs.cbegin(); it != build.fullConfigs.cend(); ++it) {
                TestRunnerTarget target;
                target.coreConfig = it.value();
                target.useDefaultOutbound = true;
                target.entID = it.key();
                targets << target;
            }
            if (!build.outboundTags.isEmpty()) targets << testRunnerSharedTarget(build);
            for (auto& target : targets) target.pathKeys = pathKeys;
            return targets;
        }

        // Without a named endpoint the running core tests its whole primary path.
        TestRunnerTarget testRunnerLiveTarget(int entID, const Configs::RunningRouteRules& rules = {}) {
            TestRunnerTarget target;
            target.testCurrent = true;
            target.entID = entID;
            target.defguardTag = rules.defguardTestTags.value(entID);
            if (!target.defguardTag.isEmpty()) {
                target.outboundTags << target.defguardTag;
                target.defguardProbe = rules.defguardProbes.value(target.defguardTag);
                target.connectionGeneration = rules.connectionGeneration;
            }
            if (const auto ent = Configs::dataManager->profilesRepo->GetProfile(entID)) target.pathKeys.insert(entID, Configs::PathKey(ent));
            return target;
        }

        bool testRunnerUsesDefguard(const std::shared_ptr<Configs::Profile>& profile, const QSet<int>& defguardIds) {
            if (defguardIds.isEmpty()) return false;
            // Like BuildTestConfig, a complete sing-box config ignores the group's proxies.
            if (const auto* custom = profile->Custom(); custom && custom->type == Configs::Custom::CustomFullConfig) return false;
            const auto group = Configs::dataManager->groupsRepo->GetGroup(profile->gid);
            const auto hops = Configs::WithGroupHops(Configs::OwnHops(profile), group);
            return std::any_of(hops.cbegin(), hops.cend(), [&](int id) { return defguardIds.contains(id); });
        }

        // For a run that does not start: a caller may be blocked on onFinished.
        bool testRunnerRefuse(const std::function<void()>& onFinished) {
            if (onFinished) onFinished();
            return false;
        }

        TestRunner::UrlFinish testRunnerPlainFinish(const std::function<void()>& onFinished) {
            return [onFinished](const Configs::PathKeys&) {
                if (onFinished) onFinished();
            };
        }

        // Stopping does not join: the poll may itself sit in a 30s RPC and must not stall the batch.
        class TestRunnerResultPoller {
        public:
            TestRunnerResultPoller(std::function<void()> tick, int intervalMs)
                : stop_(std::make_shared<std::atomic<bool>>(false)) {
                runOnNewThread([stop = stop_, tick = std::move(tick), intervalMs] {
                    while (!stop->load()) {
                        QThread::msleep(intervalMs);
                        if (stop->load()) break;
                        tick();
                    }
                });
            }

            ~TestRunnerResultPoller() { stop_->store(true); }

            TestRunnerResultPoller(const TestRunnerResultPoller&) = delete;
            TestRunnerResultPoller& operator=(const TestRunnerResultPoller&) = delete;

        private:
            std::shared_ptr<std::atomic<bool>> stop_;
        };

        class TestRunnerNullObserver final : public TestObserver {
        public:
            void testPanelSeeded(TestKind, int, const QList<int>&) override {}
            void testProgressed(const TestOutcome&) override {}
            void testPanelsCleared(bool) override {}
            void testViewChanged(bool) override {}
            void speedTestProgress(const QString&, const libcore::SpeedTestResult&) override {}
            void testedProfilesChanged(const QList<int>&) override {}
        };

        TestObserver* testRunnerNullObserver() {
            static TestRunnerNullObserver observer;
            return &observer;
        }
    } // namespace

    TestRunner::TestRunner(EnginePolicy* policy, TestObserver* observer, RunningSnapshot runningSnapshot)
        : policy_(policy),
          observer_(observer != nullptr ? observer : testRunnerNullObserver()),
          runningSnapshot_(std::move(runningSnapshot)) {
        pool_.setMaxThreadCount(kTestRunnerPoolThreads);
    }

    bool TestRunner::isRunning() {
        if (!session_.tryLock()) return true;
        session_.unlock();
        return false;
    }

    void TestRunner::stop() {
        stopRequested_.store(true);
        bool ok;
        API::defaultClient->StopTests(&ok);

        if (!ok) {
            MW_show_log(MainWindowTr::tr("Failed to stop tests"));
        }
    }

    QString TestRunner::contextName(int entID) const {
        if (entID != -1) {
            if (auto e = Configs::dataManager->profilesRepo->GetProfile(entID)) return e->outbound->DisplayTypeAndName();
        }
        return MainWindowTr::tr("a tested profile");
    }

    int TestRunner::runningProfileId() const {
        const auto running = runningSnapshot_();
        return running ? running->id : -1;
    }

    bool TestRunner::targetStillCurrent(const TestRunnerTarget& target) const {
        if (!target.testCurrent) return true;
        const auto running = runningProfileId();
        if (target.defguardTag.isEmpty()) return running == target.entID;
        return running >= 0 && Configs::GetRunningRouteRules().matchesDefguard(
            target.entID, target.defguardTag, target.connectionGeneration);
    }

    void TestRunner::recordSkip(int id, TestKind kind, const QString &reason) {
        if (skipped_) skipped_->append({id, kind, reason});
    }

    void TestRunner::noteFailed(int id, const QByteArray& pathKey) {
        QMutexLocker locker(&failedMutex_);
        failed_.insert(id, pathKey);
    }

    Configs::PathKeys TestRunner::takeFailed() {
        QMutexLocker locker(&failedMutex_);
        const auto failed = std::exchange(failed_, {});
        return stopRequested_.load() ? Configs::PathKeys{} : failed;
    }

    void TestRunner::reportProbeFailure(const QString& failedText, const QString& coreError, int contextID) const {
        if (testRunnerIsTestAborted(coreError)) return;
        if (AssetUpdates::HandleXrayGeoError(policy_, coreError, contextName(contextID), interactive_.load())) return;
        MW_show_log(failedText.arg(coreError.isEmpty() ? MainWindowTr::tr("The core did not answer the test") : coreError));
    }

    void TestRunner::runPolledProbe(const TestRunnerTarget& target, const TestRunnerProbe& probe) {
        if (stopRequested_.load()) {
            MW_show_log(MainWindowTr::tr("Profile test aborted"));
            return;
        }

        const auto claimed = std::make_shared<TestRunnerClaimedTags>();
        const auto take = [this, claimed, tag2entID = target.tag2entID, pathKeys = target.pathKeys, entID = target.entID, column = probe.column,
                           errorText = probe.errorText, onResult = probe.onResult,
                           connectionGeneration = target.connectionGeneration](const QList<TestRunnerAnswer>& answers, bool isReply) {
            TestRunnerUpdates updates;
            for (const auto& answer : answers) {
                const int id = testRunnerResolveEntID(tag2entID, answer.tag, entID);
                const auto ent = id == -1 ? nullptr : Configs::dataManager->profilesRepo->GetProfile(id);
                if (ent == nullptr) {
                    // A poll also gets the results of the batch's other probes and of the live ping.
                    if (!isReply) continue;
                    MW_show_log(id == -1 ? MainWindowTr::tr("Something is very wrong, the subject ent cannot be found!")
                                         : MainWindowTr::tr("Profile manager data is corrupted, try again."));
                    continue;
                }
                const bool stalled = answer.outcome.verdict == TestOutcome::Verdict::Stalled;
                if (claimed->count(answer.tag)) {
                    observer_->testProgressed(stalled ? TestOutcome{TestOutcome::Verdict::Passed, answer.outcome.latencyMs} : answer.outcome);
                }
                if (stalled) observer_->testProgressed(answer.outcome);
                // A stall follows the pass that a poll may have applied.
                if (answer.set == nullptr || (!claimed->claim(answer.tag) && !stalled)) continue;
                if (!answer.error.isEmpty()) {
                    testRunnerLogError(policy_, interactive_.load(), *claimed, errorText, ent, answer.error);
                    // An unreachable test URL need not mean a split-tunnel location is unusable.
                    if (column == Configs::ProfileColumn::Latency && !connectionGeneration) noteFailed(id, pathKeys.value(id));
                }
                if (answer.inconclusive) inconclusive_.fetch_add(1);
                updates.append({ent, pathKeys.value(id), answer.set, answer.inconclusive, connectionGeneration});
            }
            testRunnerApply(observer_, std::move(updates), column, onResult);
            // The reply comes on a pool thread, which must not wait for the main thread as this can.
            if (!isReply) observer_->testViewChanged(false);
        };

        bool rpcOK = false;
        QString coreError;
        QList<TestRunnerAnswer> answers;
        {
            std::optional<TestRunnerResultPoller> poller;
            // A config tested on its own has one result, which its reply carries.
            if (!target.tag2entID.isEmpty()) {
                poller.emplace([this, gen = sessionGen_.load(), poll = probe.poll, take] {
                    if (staleGen(gen)) return;
                    bool ok = false;
                    const auto polled = poll(&ok);
                    // Checked again: this poll can sit in the RPC while its batch ends and the tags are reused.
                    if (ok && !polled.isEmpty() && !staleGen(gen)) take(polled, false);
                }, kTestRunnerLatencyPollIntervalMs);
            }
            answers = probe.run(&rpcOK, &coreError);
        }

        if (!rpcOK) {
            if (!target.defguardTag.isEmpty()) recordSkip(target.entID, TestKind::Latency, QStringLiteral("live_probe_unavailable"));
            reportProbeFailure(probe.failedText, coreError, target.entID);
            return;
        }
        // The live instance changed under the test, so its answers may describe another exit.
        if (!targetStillCurrent(target)) {
            if (!target.defguardTag.isEmpty()) recordSkip(target.entID, TestKind::Latency, QStringLiteral("connection_changed"));
            return;
        }
        // Do not attribute another outbound’s result to this live location.
        if (!target.defguardTag.isEmpty() && (answers.size() != 1 || answers.first().tag != target.defguardTag)) {
            recordSkip(target.entID, TestKind::Latency, QStringLiteral("live_probe_unavailable"));
            MW_show_log(MainWindowTr::tr("The core did not test the requested Defguard endpoint. Update ThroneCore."));
            observer_->testProgressed({TestOutcome::Verdict::Skipped});
            return;
        }
        take(answers, true);
    }

    void TestRunner::runUrlProbe(const TestRunnerTarget& target, const ResultHook& onResult) {
        const auto req = testRunnerUrlRequest(target);
        const int timeoutMs = testRunnerBatchRpcTimeoutMs(target, 2, testRunnerStartupAllowanceMs(target), req.check_stall.value());

        runPolledProbe(target, {
            .column = Configs::ProfileColumn::Latency,
            .failedText = MainWindowTr::tr("URL test failed: %1"),
            .errorText = MainWindowTr::tr("[%1] test error: %2"),
            .run = [&](bool* ok, QString* coreError) {
                const auto resp = API::defaultClient->Test(ok, req, coreError, timeoutMs);
                return testRunnerUrlAnswers(resp.results, testRunnerConnectedVpns(resp));
            },
            .poll = [](bool* ok) {
                auto answers = testRunnerUrlAnswers(API::defaultClient->QueryURLTest(ok).results, {});
                // Only the reply tells a failed profile from a failed local network.
                for (auto& answer : answers) {
                    if (!answer.error.isEmpty()) answer.set = nullptr;
                }
                return answers;
            },
            .onResult = onResult,
        });
    }

    void TestRunner::runIpProbe(const TestRunnerTarget& target) {
        const auto& settings = Configs::dataManager->settingsRepo;
        const auto provider = settings->exit_lookup_provider;
        libcore::IPTestRequest req;
        testRunnerFillCommonTestReq(req, target);
        req.max_concurrency = settings->test_concurrent;
        req.test_timeout_ms = settings->url_test_timeout_ms;
        req.provider = provider.toStdString();
        const int timeoutMs = testRunnerBatchRpcTimeoutMs(target, Configs_network::ExitLookupRequestCount(provider), testRunnerStartupAllowanceMs(target));

        runPolledProbe(target, {
            .column = Configs::ProfileColumn::ExitIp,
            .failedText = MainWindowTr::tr("Exit IP test failed: %1"),
            .errorText = MainWindowTr::tr("[%1] Exit IP test error: %2"),
            .run = [&](bool* ok, QString* coreError) { return testRunnerIpAnswers(API::defaultClient->IPTest(ok, req, coreError, timeoutMs).results); },
            .poll = [](bool* ok) { return testRunnerIpAnswers(API::defaultClient->QueryIPTest(ok).results); },
        });
    }

    void TestRunner::runServiceProbe(const TestRunnerTarget& target, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                                     const QStringList& only) {
        // An empty list would run every check.
        if (only.isEmpty()) return;
        libcore::ServiceTestRequest req;
        testRunnerFillCommonTestReq(req, target);
        req.max_concurrency = kTestRunnerServiceConcurrency;
        req.test_timeout_ms = kTestRunnerServiceRequestTimeoutMs;
        req.checks = definitions->text.toStdString();
        for (const auto& id : only) req.only.push_back(id.toStdString());
        req.test_current = target.testCurrent;
        const int timeoutMs = testRunnerServiceRpcTimeoutMs(target.outboundTags.size());

        runPolledProbe(target, {
            .column = Configs::ProfileColumn::ServiceChecks,
            .failedText = MainWindowTr::tr("Service check failed: %1"),
            .errorText = MainWindowTr::tr("[%1] service check error: %2"),
            .run = [&](bool* ok, QString* coreError) {
                return testRunnerServiceAnswers(API::defaultClient->ServiceTest(ok, req, coreError, timeoutMs).results, definitions->categories);
            },
            .poll = [definitions](bool* ok) {
                return testRunnerServiceAnswers(API::defaultClient->QueryServiceTest(ok).results, definitions->categories);
            },
        });
    }

    bool TestRunner::beginSession(bool interactive, bool wait) {
        if (wait) {
            session_.lock();
        } else if (!session_.tryLock()) {
            const auto text = MainWindowTr::tr("Another test is still running. Wait for it to finish, or stop it first.");
            // Auto-selector ranking calls in from a worker thread, where no widget may be created.
            if (interactive && QThread::currentThread() == QCoreApplication::instance()->thread()) policy_->testSessionBusy(text);
            else MW_show_log(text);
            return false;
        }
        resetSession(interactive);
        return true;
    }

    void TestRunner::resetSession(bool interactive) {
        sessionGen_.fetch_add(1);
        stopRequested_.store(false);
        interactive_.store(interactive);
    }

    void TestRunner::endSession(const std::function<void()>& onFinished) {
        observer_->testPanelsCleared(interactive_.load());
        observer_->testViewChanged(true);
        skipped_.reset();
        session_.unlock();
        if (onFinished) onFinished();
    }

    QHash<int, QList<int>> TestRunner::runBatches(TestKind kind, const QList<int>& profileIDs, int batchSize,
                                                  const std::function<void(const TestRunnerTarget&)>& probe) {
        QHash<int, QList<int>> tested;
        Configs::TestBuildRun buildRun{.stopped = [this] { return stopRequested_.load(); }};
        QSet<int> defguardIds;
        if (kind == TestKind::Latency || kind == TestKind::Speed || kind == TestKind::Service) {
            const auto ids = Configs::dataManager->profilesRepo->GetProfileIdsByType("defguard");
            defguardIds = QSet<int>(ids.cbegin(), ids.cend());
        }
        const auto liveRules = !defguardIds.isEmpty() && (kind == TestKind::Latency || kind == TestKind::Speed)
                                   ? Configs::GetRunningRouteRules() : Configs::RunningRouteRules{};
        const int currentID = defguardIds.isEmpty() ? -1 : runningProfileId();
        for (int i = 0; i < profileIDs.length() && !stopRequested_.load(); i += batchSize) {
            const auto ids = profileIDs.mid(i, batchSize);
            const auto batch = Configs::dataManager->profilesRepo->GetProfileBatch(ids);
            QList<std::shared_ptr<Configs::Profile>> profiles;
            profiles.reserve(batch.size());
            Configs::PathKeys pathKeys;
            QHash<int, QByteArray> otherHops;
            QList<TestRunnerTarget> liveTargets;
            for (const auto& profile : batch) {
                // The session keys stay in the running core. Only a complete route endpoint
                // can be measured separately. A chain can still be tested as the primary path.
                if (testRunnerUsesDefguard(profile, defguardIds)) {
                    if (currentID < 0 || (currentID != profile->id && !liveRules.defguardTestTags.contains(profile->id))) {
                        const auto reason = kind == TestKind::Service
                            ? MainWindowTr::tr("Cannot test %1 with Defguard: connect it as the main profile first.")
                            : MainWindowTr::tr("Cannot test %1: connect the Defguard profile first.");
                        MW_show_log(reason.arg(profile->outbound->DisplayTypeAndName()));
                        if (kind != TestKind::Service) recordSkip(profile->id, kind, QStringLiteral("defguard_not_connected"));
                        observer_->testProgressed({TestOutcome::Verdict::Skipped});
                        continue;
                    }
                    liveTargets << testRunnerLiveTarget(profile->id, liveRules);
                } else {
                    profiles << profile;
                    pathKeys.insert(profile->id, Configs::PathKey(profile, &otherHops));
                }
                tested[profile->gid] << profile->id;
            }
            // Per batch, not per probe: a batch's probes share it, and tags restart each batch.
            sessionGen_.fetch_add(1);
            for (const auto& target : liveTargets) {
                if (stopRequested_.load() || !API::defaultClient->IsConnected()) break;
                testingCurrent_.store(true);
                if (targetStillCurrent(target)) probe(target);
                else {
                    if (!target.defguardTag.isEmpty()) recordSkip(target.entID, kind, QStringLiteral("connection_changed"));
                    observer_->testProgressed({TestOutcome::Verdict::Skipped});
                }
                testingCurrent_.store(false);
            }
            if (!liveTargets.isEmpty() && (stopRequested_.load() || !API::defaultClient->IsConnected())) break;
            if (profiles.isEmpty()) continue;
            const auto build = Configs::BuildTestConfig(profiles, &buildRun);
            if (kind == TestKind::Latency) {
                TestRunnerUpdates rejected;
                for (const int id : build->rejected) {
                    const auto ent = Configs::dataManager->profilesRepo->GetProfile(id);
                    if (ent == nullptr) continue;
                    rejected.append({ent, pathKeys.value(id), [](Configs::Profile& p) { p.SetLatency(-1); }});
                    noteFailed(id, pathKeys.value(id));
                }
                // Without the hook, like an inconclusive result: a rejected member was not measured.
                testRunnerApply(observer_, std::move(rejected), Configs::ProfileColumn::Latency);
            }
            if (!build->error.isEmpty()) MW_show_log(MainWindowTr::tr("Failed to build test config for batch: ") + build->error);
            const auto targets = build->error.isEmpty() ? testRunnerTargets(*build, pathKeys) : QList<TestRunnerTarget>{};
            if (kind == TestKind::Speed) {
                // One by one, and not in the pool: this probe waits for the main thread.
                for (const auto& target : targets) probe(target);
            } else if (!targets.isEmpty()) {
                QSemaphore batchDone;
                for (const auto& target : targets) {
                    pool_.start([&probe, &target, &batchDone] {
                        const QSemaphoreReleaser releaser(batchDone);
                        probe(target);
                    });
                }
                batchDone.acquire(static_cast<int>(targets.size()));
                if (kind == TestKind::Latency) MW_show_log("URL test for batch done.");
                if (kind == TestKind::Ip) MW_show_log("Exit IP test for batch done.");
                runOnUiThread([this, ids] { observer_->testedProfilesChanged(ids); });
                observer_->testViewChanged(false);
            }
            if (!API::defaultClient->IsConnected()) break;
        }
        return tested;
    }

    bool TestRunner::runUrlTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive,
                                 const ResultHook& onResult, const TestSkips& skipped) {
        return runLatencyGroup(TestKind::Latency, profileIDs, testRunnerPlainFinish(onFinished), false, interactive, onResult, skipped);
    }

    void TestRunner::queueUrlTests(const QList<int>& profileIDs, const UrlFinish& onFinished, bool interactive) {
        runOnNewThread([=, this] { runLatencyGroup(TestKind::Latency, profileIDs, onFinished, true, interactive); });
    }

    bool TestRunner::runIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive) {
        return runLatencyGroup(TestKind::Ip, profileIDs, testRunnerPlainFinish(onFinished), false, interactive);
    }

    void TestRunner::queueIpTests(const QList<int>& profileIDs, const std::function<void()>& onFinished, bool interactive) {
        runOnNewThread([=, this] { runLatencyGroup(TestKind::Ip, profileIDs, testRunnerPlainFinish(onFinished), true, interactive); });
    }

    bool TestRunner::runChainStepTest(const QList<int>& hops, int gid, const std::function<void(const ChainStepReport&)>& onDone) {
        if (!session_.tryLock()) return false;
        resetSession(true);

        runOnNewThread([this, hops, gid, onDone] {
            ChainStepReport report;
            const auto build = Configs::BuildChainStepTestConfig(hops, gid);
            report.error = build.error;
            report.invalidHops = build.invalidHops;
            report.hasLanding = build.hasLanding;
            if (build.error.isEmpty() && build.build != nullptr && !build.build->outboundTags.isEmpty()) {
                const auto target = testRunnerSharedTarget(*build.build);
                const auto req = testRunnerUrlRequest(target);

                const auto path = Configs::ProfilesRepo::NewProfile("chain");
                path->Chain()->list = hops;
                path->gid = gid;
                const int timeoutMs = testRunnerBatchRpcTimeoutMs(target, 2, Configs::DnsTunnelStartupAllowanceMs(path), req.check_stall.value());
                bool rpcOK = false;
                QString coreError;
                const auto result = API::defaultClient->Test(&rpcOK, req, &coreError, timeoutMs);
                if (!rpcOK) report.error = coreError.isEmpty() ? MainWindowTr::tr("The core did not answer the test") : coreError;

                const auto connectedVpns = testRunnerConnectedVpns(result);
                for (const auto& res : result.results) {
                    const auto probe = build.tag2probe.constFind(QString::fromStdString(res.outbound_tag.value()));
                    if (probe == build.tag2probe.cend()) continue;
                    const auto error = QString::fromStdString(res.error.value());
                    if (testRunnerIsTestAborted(error)) {
                        report.aborted = true;
                        continue;
                    }
                    ChainStepResult step{probe->hop, probe->alone, testRunnerLatency(res, connectedVpns)};
                    if (step.latency == -1 || step.latency == Configs::kLatencyInconclusive) step.error = error;
                    report.results << step;
                }
            }
            session_.unlock();
            if (onDone) onDone(report);
        });
        return true;
    }

    bool TestRunner::runLatencyGroup(TestKind kind, const QList<int>& requestedIDs, const UrlFinish& onFinished,
                                     bool waitForSession, bool interactive, const ResultHook& onResult, const TestSkips& skipped) {
        const auto profileIDs = testRunnerWithoutAutoSelectors(requestedIDs);
        if (profileIDs.isEmpty() || !beginSession(interactive, waitForSession)) return testRunnerRefuse([&onFinished] { onFinished({}); });

        skipped_ = skipped;
        runOnNewThread([this, kind, profileIDs, onFinished, onResult] {
            const bool isUrl = kind == TestKind::Latency;
            const auto tested = latencyPass(kind, profileIDs, onResult);
            // Results are set on the main thread, and everything below reads them.
            testRunnerAwaitResults();
            // Once the run is over, so rows do not jump while results stream in.
            Configs::RepositionLater(tested, Configs::SortInput::TestResult);
            const int inconclusive = inconclusive_.exchange(0);
            // Read before the session ends: the next one resets stopRequested_. A hook means ranking, which never deletes members.
            const auto failed = takeFailed();
            const auto clearable = onResult ? Configs::PathKeys{} : testRunnerAutoClearable(tested, failed);

            endSession([&onFinished, &failed] { onFinished(failed); });
            testRunnerClearUnavailable(clearable, true);
            testRunnerLogInconclusive(inconclusive);
            MW_show_log(isUrl ? MainWindowTr::tr("URL test finished!") : MainWindowTr::tr("Exit IP test finished!"));
        });
        return true;
    }

    QHash<int, QList<int>> TestRunner::latencyPass(TestKind kind, const QList<int>& profileIDs, const ResultHook& onResult) {
        observer_->testPanelSeeded(kind, profileIDs.size(), profileIDs);
        observer_->testViewChanged(true);
        return runBatches(kind, profileIDs, kTestRunnerBatchSize, [&](const TestRunnerTarget& target) {
            if (kind == TestKind::Latency) runUrlProbe(target, onResult);
            else runIpProbe(target);
        });
    }

    bool TestRunner::runServiceChecks(const QList<int>& requestedIDs, const std::function<void()>& onFinished, bool interactive) {
        return runServiceSession(requestedIDs, false, onFinished, interactive);
    }

    bool TestRunner::runCurrentServiceCheck(const std::function<void()>& onFinished, bool interactive) {
        const auto running = runningSnapshot_();
        if (running == nullptr) return testRunnerRefuse(onFinished);
        return runServiceSession({running->id}, true, onFinished, interactive);
    }

    bool TestRunner::runServiceSession(const QList<int>& requestedIDs, bool testCurrent, const std::function<void()>& onFinished,
                                       bool interactive) {
        const auto profileIDs = testRunnerWithoutAutoSelectors(requestedIDs);
        if (profileIDs.isEmpty()) return testRunnerRefuse(onFinished);
        // The menus and the API ask first.
        if (profileIDs.size() > kMaxServiceCheckProfiles) {
            MW_show_log(MainWindowTr::tr("A service check can test up to 100 profiles at a time. Select fewer profiles."));
            return testRunnerRefuse(onFinished);
        }
        if (!beginSession(interactive)) return testRunnerRefuse(onFinished);

        runOnNewThread([this, profileIDs, testCurrent, onFinished] {
            observer_->testPanelSeeded(TestKind::Service, profileIDs.size(), profileIDs);
            observer_->testViewChanged(true);

            const auto definitions = std::make_shared<const ServiceChecks::Definitions>(ServiceChecks::Prepare());
            if (!definitions->error.isEmpty()) MW_show_log(MainWindowTr::tr("Service check failed: %1").arg(definitions->error));
            const auto only = definitions->error.isEmpty() ? ServiceChecks::Enabled(*definitions) : QStringList{};
            const bool runnable = !only.isEmpty();
            if (definitions->error.isEmpty() && !runnable) {
                MW_show_log(MainWindowTr::tr("No services are selected for the service check. Choose them in Basic Settings."));
            }

            if (testCurrent && runnable) {
                runServiceProbe(testRunnerLiveTarget(profileIDs.first()), definitions, only);
                runOnUiThread([=, this] { observer_->testedProfilesChanged(profileIDs); });
            } else if (runnable) {
                servicePass(profileIDs, definitions, only);
            }

            // Results are set on the main thread, and onFinished may read them.
            testRunnerAwaitResults();
            endSession(onFinished);
            if (runnable) MW_show_log(MainWindowTr::tr("Service check finished!"));
        });
        return true;
    }

    void TestRunner::servicePass(const QList<int>& profileIDs, const std::shared_ptr<const ServiceChecks::Definitions>& definitions,
                                 const QStringList& only) {
        runBatches(TestKind::Service, profileIDs, kTestRunnerServiceBatchSize,
                   [&](const TestRunnerTarget& target) { runServiceProbe(target, definitions, only); });
    }

    bool TestRunner::runSpeedTests(const QList<int>& requestedIDs, bool testCurrent, const std::function<void()>& onFinished,
                                   bool interactive, const TestSkips& skipped) {
        // A live-connection test stays valid for a selector: it measures whichever member carries traffic.
        const auto liveRules = testCurrent ? Configs::GetRunningRouteRules() : Configs::RunningRouteRules{};
        const auto profileIDs = testCurrent ? QList<int>{runningProfileId()} : testRunnerWithoutAutoSelectors(requestedIDs);
        if (profileIDs.value(0, -1) == -1 || !beginSession(interactive)) return testRunnerRefuse(onFinished);
        testingCurrent_.store(testCurrent);

        skipped_ = skipped;
        runOnNewThread([this, profileIDs, testCurrent, liveRules, onFinished] {
            QHash<int, QList<int>> tested;
            if (testCurrent) {
                observer_->testPanelSeeded(TestKind::Speed, 1, profileIDs);
                observer_->testViewChanged(true);
                runSpeedProbe(testRunnerLiveTarget(profileIDs.first(), liveRules));
                testingCurrent_.store(false);
                if (const auto ent = Configs::dataManager->profilesRepo->GetProfile(profileIDs.first())) tested[ent->gid] << ent->id;
            } else {
                tested = speedPass(profileIDs);
            }
            // Results are set on the main thread, and everything below reads them.
            testRunnerAwaitResults();
            // A speed test also credits the traffic it moved.
            Configs::RepositionLater(tested, Configs::SortInput::TestResult);
            Configs::RepositionLater(tested, Configs::SortInput::Traffic);
            endSession(onFinished);
            runOnUiThread([=, this] {
                observer_->testedProfilesChanged(profileIDs);
                MW_show_log(MainWindowTr::tr("Speed test finished!"));
            });
        });
        return true;
    }

    QHash<int, QList<int>> TestRunner::speedPass(const QList<int>& profileIDs) {
        observer_->testPanelSeeded(TestKind::Speed, profileIDs.size(), profileIDs);
        observer_->testViewChanged(true);
        return runBatches(TestKind::Speed, profileIDs, 1, [this](const TestRunnerTarget& target) { runSpeedProbe(target); });
    }

    bool TestRunner::runCompoundTests(const QList<int>& requestedIDs, const CompoundPlan& plan, const std::function<void()>& onFinished,
                                      bool interactive, const TestSkips& skipped) {
        const auto profileIDs = testRunnerWithoutAutoSelectors(requestedIDs);
        if (profileIDs.isEmpty() || (!plan.url && !plan.services && !plan.speed)) return testRunnerRefuse(onFinished);
        if (plan.services && plan.serviceIds.isEmpty()) {
            MW_show_log(MainWindowTr::tr("Choose at least one service for the compound test's service check."));
            return testRunnerRefuse(onFinished);
        }
        // Without a URL test first, every profile goes on to the service check.
        if (plan.services && !plan.url && profileIDs.size() > kMaxServiceCheckProfiles) {
            MW_show_log(MainWindowTr::tr("A service check can test up to 100 profiles at a time. Select fewer profiles."));
            return testRunnerRefuse(onFinished);
        }
        if (!beginSession(interactive)) return testRunnerRefuse(onFinished);

        skipped_ = skipped;
        runOnNewThread([this, profileIDs, plan, onFinished] {
            const auto& repo = Configs::dataManager->profilesRepo;
            QList<int> passed = profileIDs;
            QHash<int, QList<int>> urlTested;
            QHash<int, QList<int>> speedTested;
            Configs::PathKeys clearable;
            const qint64 startedAt = QDateTime::currentSecsSinceEpoch();

            if (plan.url) {
                urlTested = latencyPass(TestKind::Latency, passed, {});
                // The steps below pick their profiles from the results set on the main thread.
                testRunnerAwaitResults();
                const auto failed = takeFailed();
                clearable = plan.removeUnavailable ? failed : testRunnerAutoClearable(urlTested, failed);
                QSet<int> attempted;
                for (const auto &ids : std::as_const(urlTested)) {
                    for (const int id : ids) attempted.insert(id);
                }
                QList<int> working;
                for (const int id : passed) {
                    const auto ent = repo->GetProfile(id);
                    // A profile whose batch failed to build keeps an older verdict.
                    if (ent != nullptr && attempted.contains(id) && ent->latency_at >= startedAt && ent->IsWorking()) working << id;
                }
                MW_show_log(MainWindowTr::tr("Compound test: %1 of %2 profiles passed the URL test.").arg(working.size()).arg(passed.size()));
                passed = working;
            }

            if (plan.services && !stopRequested_.load() && !passed.isEmpty()) {
                if (passed.size() > kMaxServiceCheckProfiles) {
                    const auto latencyKey = [&repo](int id) {
                        const auto ent = repo->GetProfile(id);
                        return ent != nullptr && ent->latency > 0 ? ent->latency : std::numeric_limits<int>::max();
                    };
                    std::stable_sort(passed.begin(), passed.end(), [&latencyKey](int a, int b) { return latencyKey(a) < latencyKey(b); });
                    MW_show_log(MainWindowTr::tr("Compound test: only the %1 fastest of %2 profiles go on to the service check.")
                                    .arg(kMaxServiceCheckProfiles).arg(passed.size()));
                    passed = passed.mid(0, kMaxServiceCheckProfiles);
                }
                observer_->testPanelSeeded(TestKind::Service, passed.size(), passed);
                observer_->testViewChanged(true);

                const auto definitions = std::make_shared<const ServiceChecks::Definitions>(ServiceChecks::Prepare());
                QStringList only;
                if (!definitions->error.isEmpty()) {
                    MW_show_log(MainWindowTr::tr("Service check failed: %1").arg(definitions->error));
                } else {
                    for (const auto& check : definitions->checks) {
                        if (plan.serviceIds.contains(check.id)) only << check.id;
                    }
                    if (only.isEmpty()) MW_show_log(MainWindowTr::tr("None of the compound test's services are in the current service list."));
                }

                QList<int> reached;
                if (!only.isEmpty()) {
                    const qint64 since = QDateTime::currentSecsSinceEpoch();
                    servicePass(passed, definitions, only);
                    testRunnerAwaitResults();
                    for (const int id : passed) {
                        const auto ent = repo->GetProfile(id);
                        if (ent != nullptr && ent->ServiceCheckedAt() >= since && ent->ReachOf(only) == Configs::ServiceReach::Reached) reached << id;
                    }
                    MW_show_log(MainWindowTr::tr("Compound test: %1 of %2 profiles reach the chosen services.").arg(reached.size()).arg(passed.size()));
                }
                passed = reached;
            }

            if (plan.speed && !stopRequested_.load() && !passed.isEmpty()) {
                speedTested = speedPass(passed);
                testRunnerAwaitResults();
            }

            // A speed-tested profile was URL-tested too whenever the URL step ran.
            Configs::RepositionLater(plan.url ? urlTested : speedTested, Configs::SortInput::TestResult);
            Configs::RepositionLater(speedTested, Configs::SortInput::Traffic);
            const int inconclusive = inconclusive_.exchange(0);

            endSession(onFinished);
            testRunnerClearUnavailable(clearable, !plan.removeUnavailable);
            testRunnerLogInconclusive(inconclusive);
            runOnUiThread([this, passed, speedRan = !speedTested.isEmpty()] {
                if (speedRan) observer_->testedProfilesChanged(passed);
                MW_show_log(MainWindowTr::tr("Compound test finished!"));
            });
        });
        return true;
    }

    void TestRunner::creditTraffic(TestRunnerSpeedRun& run, const std::shared_ptr<Configs::Profile>& profile, const libcore::SpeedTestResult& result)
    {
        QMutexLocker lk(&run.creditMu);
        const qint64 dUp = qMax<qint64>(0, result.ul_bytes.value() - run.up);
        const qint64 dDown = qMax<qint64>(0, result.dl_bytes.value() - run.down);
        if (dUp == 0 && dDown == 0) return;
        run.up += dUp;
        run.down += dDown;

        Stats::trafficStatsManager->AddConfigDelta(profile->id, dUp, dDown);
        Stats::trafficStatsManager->AddAppDelta(Stats::SPEEDTEST_APP_NAME, "", dUp, dDown, false);

        profile->traffic_uplink += dUp;
        profile->traffic_downlink += dDown;
        Configs::dataManager->profilesRepo->SaveTraffic(profile);
        runOnUiThread([this, id = profile->id] { observer_->testedProfilesChanged({id}); });
    }

    void TestRunner::pollSpeedTest(const std::shared_ptr<TestRunnerSpeedRun>& run)
    {
        bool ok = false;
        const auto res = API::defaultClient->QueryCurrentSpeedTests(&ok);
        if (staleGen(run->gen) || !ok || !res.is_running.value()) return;
        const libcore::SpeedTestResult result = res.result.value();
        if (testRunnerSameSample(result, run->before)) return;
        const auto tag = QString::fromStdString(result.outbound_tag.value());
        if (!run->target.defguardTag.isEmpty() && (tag != run->target.defguardTag || !targetStillCurrent(run->target))) return;
        const auto profile = Configs::dataManager->profilesRepo->GetProfile(testRunnerResolveEntID(run->target.tag2entID, tag, run->target.entID));
        if (profile == nullptr) return;
        creditTraffic(*run, profile, result);
        runOnUiThread([this, run, profile, result]
        {
            if (staleGen(run->gen) || !targetStillCurrent(run->target)) return;
            observer_->speedTestProgress(profile->outbound->name, result);
            observer_->testViewChanged(false);

            if (result.error.value().empty() && !result.cancelled.value() && Configs::PathKey(profile) == run->target.pathKeys.value(profile->id))
            {
                // Without any speed, its results were cleared since, and the cleared ones must not come back.
                if (!speedBefore_.contains(profile->id) || (profile->dl_speed.isEmpty() && profile->ul_speed.isEmpty())) {
                    speedBefore_.insert(profile->id, {profile->dl_speed, profile->ul_speed});
                }
                if (!result.dl_speed.value().empty()) profile->dl_speed = QString::fromStdString(result.dl_speed.value());
                if (!result.ul_speed.value().empty()) profile->ul_speed = QString::fromStdString(result.ul_speed.value());
                observer_->testedProfilesChanged({profile->id});
            }
        });
    }

    void TestRunner::runSpeedProbe(const TestRunnerTarget& target)
    {
        if (stopRequested_.load()) {
            MW_show_log(MainWindowTr::tr("Profile speed test aborted"));
            return;
        }

        sessionGen_.fetch_add(1);

        auto speedtestConf = Configs::dataManager->settingsRepo->speed_test_mode;
        // Also catches the removed "Only Country" mode (4).
        if (speedtestConf < Configs::TestConfig::FULL || speedtestConf > Configs::TestConfig::SIMPLEDL) speedtestConf = Configs::TestConfig::FULL;
        libcore::SpeedTestRequest req;
        testRunnerFillCommonTestReq(req, target);
        req.test_download = speedtestConf == Configs::TestConfig::FULL || speedtestConf == Configs::TestConfig::DL;
        req.test_upload = speedtestConf == Configs::TestConfig::FULL || speedtestConf == Configs::TestConfig::UL;
        req.simple_download = speedtestConf == Configs::TestConfig::SIMPLEDL;
        req.simple_download_addr = Configs::dataManager->settingsRepo->simple_dl_url.toStdString();
        req.test_current = target.testCurrent;
        req.timeout_ms = Configs::dataManager->settingsRepo->speed_test_timeout_ms;
        if (!target.defguardTag.isEmpty()) {
            if (const auto error = target.defguardProbe.configureSpeed(req); !error.isEmpty()) {
                MW_show_log(MainWindowTr::tr("Speed test failed: %1").arg(error));
                recordSkip(target.entID, TestKind::Speed, QStringLiteral("simple_download_url_required"));
                if (interactive_.load()) PostNotice({NoticeLevel::Warning, MainWindowTr::tr("Speed test"), error});
                observer_->testProgressed({TestOutcome::Verdict::Skipped});
                return;
            }
        }

        observer_->testProgressed({TestOutcome::Verdict::Passed});
        observer_->testViewChanged(false);

        const auto run = std::make_shared<TestRunnerSpeedRun>();
        run->target = target;
        run->gen = sessionGen_.load();
        bool rpcOK = false;
        run->before = API::defaultClient->QueryCurrentSpeedTests(&rpcOK).result.value_or(libcore::SpeedTestResult{});
        if (!targetStillCurrent(target)) {
            if (!target.defguardTag.isEmpty()) recordSkip(target.entID, TestKind::Speed, QStringLiteral("connection_changed"));
            return;
        }

        QString coreError;
        libcore::SpeedTestResponse result;
        {
            TestRunnerResultPoller poller([this, run] { pollSpeedTest(run); }, kTestRunnerSpeedPollIntervalMs);
            result = API::defaultClient->SpeedTest(&rpcOK, req, &coreError, testRunnerSpeedRpcTimeoutMs(req, testRunnerStartupAllowanceMs(target)));
        }
        // A tick still in flight must not show partial speeds after the result.
        sessionGen_.fetch_add(1);

        if (!rpcOK) {
            testRunnerStopSpeedTest();
            restorePolledSpeeds();
            if (!target.defguardTag.isEmpty()) recordSkip(target.entID, TestKind::Speed, QStringLiteral("live_probe_unavailable"));
            reportProbeFailure(MainWindowTr::tr("Speed test failed: %1"), coreError, target.entID);
            return;
        }

        // The live instance changed under the test, so its speeds may describe another exit.
        const bool exitChanged = !targetStillCurrent(target);
        if (!target.defguardTag.isEmpty()) {
            if (exitChanged) {
                recordSkip(target.entID, TestKind::Speed, QStringLiteral("connection_changed"));
                restorePolledSpeeds();
                return;
            }
            if (result.results.size() != 1 || QString::fromStdString(result.results.front().outbound_tag.value()) != target.defguardTag) {
                recordSkip(target.entID, TestKind::Speed, QStringLiteral("live_probe_unavailable"));
                MW_show_log(MainWindowTr::tr("The core did not test the requested Defguard endpoint. Update ThroneCore."));
                restorePolledSpeeds();
                return;
            }
        }
        TestRunnerUpdates updates;
        TestRunnerClaimedTags claimed;
        for (const auto& res : result.results) {
            const auto tag = QString::fromStdString(res.outbound_tag.value());
            const int entid = testRunnerResolveEntID(target.tag2entID, tag, target.entID);
            if (entid == -1) {
                MW_show_log(MainWindowTr::tr("Something is very wrong, the subject ent cannot be found!"));
                continue;
            }

            auto ent = Configs::dataManager->profilesRepo->GetProfile(entid);
            if (ent == nullptr) {
                MW_show_log(MainWindowTr::tr("Profile manager data is corrupted, try again."));
                continue;
            }

            creditTraffic(*run, ent, res);

            const auto error = QString::fromStdString(res.error.value());
            // A stop during the server lookup comes back with neither an error nor a speed.
            const bool measured = !error.isEmpty() || !res.dl_speed.value().empty() || !res.ul_speed.value().empty();
            if (exitChanged || res.cancelled.value() || testRunnerIsTestAborted(error) || !measured) continue;
            QString dl = QStringLiteral("N/A");
            QString ul = dl;
            if (error.isEmpty()) {
                dl = QString::fromStdString(res.dl_speed.value());
                ul = QString::fromStdString(res.ul_speed.value());
            } else {
                testRunnerLogError(policy_, interactive_.load(), claimed, MainWindowTr::tr("[%1] speed test error: %2"), ent, error);
            }
            updates.append({ent, target.pathKeys.value(entid), [this, dl, ul](Configs::Profile& p) {
                speedBefore_.remove(p.id);
                p.dl_speed = dl;
                p.ul_speed = ul;
            }, false, target.connectionGeneration});
        }
        testRunnerApply(observer_, std::move(updates), Configs::ProfileColumn::Speed);
        restorePolledSpeeds();
    }

    void TestRunner::restorePolledSpeeds()
    {
        // Queued behind the poll's own updates, so nothing it showed outlives this.
        runOnUiThread([this] {
            QList<std::shared_ptr<Configs::Profile>> restored;
            QList<int> ids;
            for (auto it = speedBefore_.cbegin(); it != speedBefore_.cend(); ++it) {
                const auto ent = Configs::dataManager->profilesRepo->GetProfile(it.key());
                // Without any speed, its results were cleared since.
                if (ent != nullptr && (!ent->dl_speed.isEmpty() || !ent->ul_speed.isEmpty())) {
                    ent->dl_speed = it.value().first;
                    ent->ul_speed = it.value().second;
                    restored << ent;
                    ids << ent->id;
                }
            }
            speedBefore_.clear();
            if (restored.isEmpty()) return;
            // A save during the test stored the partial speeds as well.
            Configs::dataManager->profilesRepo->SaveColumns(restored, Configs::ProfileColumn::Speed);
            observer_->testedProfilesChanged(ids);
        });
    }
} // namespace Engine
