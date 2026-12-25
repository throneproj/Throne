#include "include/api/remote/Router.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QPointer>
#include <QSet>
#include <QStringList>

#include <functional>
#include <utility>

#include "include/database/ProfilesRepo.h"
#include "include/engine/EngineControl.h"
#include "include/engine/tests/ServiceChecks.h"
#include "include/engine/tests/TestRunner.h"
#include "include/global/Configs.hpp"

namespace RemoteApi::RouterJobs {
    constexpr int kDefaultWaitSec = 300;
    constexpr int kCancelWaitMs = 10000;
    constexpr qsizetype kKeptJobs = 32;
}

namespace RemoteApi {
    void Router::postTest(const Request &request, const Responder &respond, int) {
        QJsonObject body;
        Response error;
        std::optional<QString> kind;
        if (!bodyObject(request, true, &body, &error) || !readString(body, QStringLiteral("kind"), &kind, &error)) {
            respond(error);
            return;
        }
        if (kind != QStringLiteral("latency") && kind != QStringLiteral("ip") && kind != QStringLiteral("speed")
            && kind != QStringLiteral("services") && kind != QStringLiteral("compound")) {
            respond(badRequest(QStringLiteral("\"kind\" must be latency, ip, speed, services or compound")));
            return;
        }
        const bool compound = *kind == QStringLiteral("compound");

        // The plan fields belong to kind compound alone.
        if (!compound && (present(body, QStringLiteral("url")) || present(body, QStringLiteral("services"))
                          || present(body, QStringLiteral("speed")) || present(body, QStringLiteral("service_ids")))) {
            respond(badRequest(QStringLiteral("\"url\", \"services\", \"speed\" and \"service_ids\" go with \"compound\"")));
            return;
        }
        QList<int> ids;
        WaitOptions options;
        if (!readSelection(body, &ids, &error) || !readWait(body, false, RouterJobs::kDefaultWaitSec, &options, &error)) {
            respond(error);
            return;
        }
        const auto selectors = Configs::dataManager->profilesRepo->GetProfileIdsByType(QStringLiteral("autoselector"));
        const QSet<int> skipped(selectors.begin(), selectors.end());
        ids.removeIf([&skipped](int id) { return skipped.contains(id); });
        if (ids.isEmpty()) {
            respond(noProfiles());
            return;
        }
        constexpr int limit = Engine::TestRunner::kMaxServiceCheckProfiles;
        if (kind == QStringLiteral("services") && ids.size() > limit) {
            respond(badRequest(QStringLiteral("A service check can test up to %1 profiles at a time").arg(limit)));
            return;
        }

        const auto launchJob = [this, respond, jobKind = *kind, options](const QList<int> &jobIds, qint64 elapsedMs,
                                                                         const std::function<bool(const std::function<void()> &)> &launcher) {
            const auto busy = Response::Error(409, QStringLiteral("busy"), QStringLiteral("A test is already running"));
            if (engine_->testsRunning()) {
                respond(busy);
                return;
            }
            auto job = std::make_shared<Job>();
            job->id = ++lastJobId_;
            job->kind = jobKind;
            job->state = QStringLiteral("running");
            job->profileIds = jobIds;
            job->startedAt = QDateTime::currentSecsSinceEpoch();
            // Runs on the runner's worker thread, or right away when the runner refuses.
            const QPointer<Router> self(this);
            const auto onFinished = [self, engine = engine_, jobId = job->id] {
                const bool stopped = engine->testsStopRequested();
                runOnUiThread([self, jobId, stopped] { if (self != nullptr) self->finishJob(jobId, stopped); });
            };
            if (!launcher(onFinished)) {
                respond(busy);
                return;
            }

            jobs_.prepend(job);
            while (jobs_.size() > RouterJobs::kKeptJobs) jobs_.removeLast();
            noteChanged(Engine::ChangeTopic::Tests);
            if (!options.wait || elapsedMs >= options.timeoutMs) {
                respond(Response::Ok(jobJson(*job, false), 202));
                return;
            }
            job->waiters.append(makeWaiter(respond, static_cast<int>(options.timeoutMs - elapsedMs), [this, job] { return jobResponse(*job); }));
        };

        if (compound) {
            std::optional<bool> urlStep;
            std::optional<bool> servicesStep;
            std::optional<bool> speedStep;
            std::optional<QStringList> serviceIds;
            if (!readBool(body, QStringLiteral("url"), &urlStep, &error) || !readBool(body, QStringLiteral("services"), &servicesStep, &error)
                || !readBool(body, QStringLiteral("speed"), &speedStep, &error)) {
                respond(error);
                return;
            }
            if (present(body, QStringLiteral("service_ids"))) {
                const auto value = body.value(QStringLiteral("service_ids"));
                if (!value.isArray()) {
                    respond(badRequest(QStringLiteral("\"service_ids\" must be an array of strings")));
                    return;
                }
                serviceIds.emplace();
                QSet<QString> seen;
                for (const auto &item : value.toArray()) {
                    if (!item.isString()) {
                        respond(badRequest(QStringLiteral("\"service_ids\" must be an array of strings")));
                        return;
                    }
                    const QString id = item.toString().trimmed();
                    if (id.isEmpty()) {
                        respond(badRequest(QStringLiteral("\"service_ids\" must not hold empty strings")));
                        return;
                    }
                    if (seen.contains(id)) continue;
                    seen.insert(id);
                    serviceIds->append(id);
                }
            }

            // An explicit step wins and the rest default to false; without any, the settings decide.
            Engine::CompoundPlan plan;
            if (urlStep || servicesStep || speedStep) {
                plan.url = urlStep.value_or(false);
                plan.services = servicesStep.value_or(false);
                plan.speed = speedStep.value_or(false);
                if (!plan.url && !plan.services && !plan.speed) {
                    respond(badRequest(QStringLiteral("At least one of \"url\", \"services\" or \"speed\" must be true")));
                    return;
                }
            } else {
                const auto &settings = Configs::dataManager->settingsRepo;
                plan.url = settings->compound_test_url;
                plan.services = settings->compound_test_services;
                plan.speed = settings->compound_test_speed;
                if (!plan.url && !plan.services && !plan.speed) {
                    plan.url = true;
                    plan.speed = true;
                }
            }

            // Saved ids may be stale; only the ids given by the request are strict about unknown ones.
            const bool serviceIdsFromRequest = serviceIds.has_value();

            if (plan.services) {
                if (serviceIds) plan.serviceIds = *serviceIds;
                else plan.serviceIds = Configs::dataManager->settingsRepo->compound_test_service_ids;
                if (plan.serviceIds.isEmpty()) {
                    respond(badRequest(QStringLiteral("\"services\" is on but no service id was given")));
                    return;
                }
            } else if (serviceIds) {
                respond(badRequest(QStringLiteral("\"service_ids\" go with \"services\"")));
                return;
            }

            // A services run without url checks the profiles in one core call, which caps at kMaxServiceCheckProfiles.
            if (plan.services && !plan.url && ids.size() > Engine::TestRunner::kMaxServiceCheckProfiles) {
                respond(badRequest(QStringLiteral("A compound test with services and no url checks at most %1 profiles")
                                       .arg(Engine::TestRunner::kMaxServiceCheckProfiles)));
                return;
            }

            // Creates the job via launchJob; runs on the UI thread, now or after the service check below.
            // The plan is shared so the service check below can drop stale saved ids from what the job runs with.
            const auto sharedPlan = std::make_shared<Engine::CompoundPlan>(plan);
            const auto start = [this, plan = sharedPlan, launchJob](qint64 elapsedMs, const QList<int> &jobIds) {
                launchJob(jobIds, elapsedMs, [this, plan, jobIds](const std::function<void()> &onFinished) {
                    return engine_->runCompoundTests(jobIds, *plan, onFinished);
                });
            };

            if (!plan.services) {
                start(0, ids);
                return;
            }

            // A test may have started already; start() checks again on the UI thread after the load.
            if (engine_->testsRunning()) {
                respond(Response::Error(409, QStringLiteral("busy"), QStringLiteral("A test is already running")));
                return;
            }

            QElapsedTimer elapsed;
            elapsed.start();

            // Current() blocks, so it runs off the UI thread and its answer comes back queued.
            const QPointer<Router> self(this);
            runOnNewThread([self, start, respond, plan = sharedPlan, serviceIdsFromRequest, elapsed, ids] {
                const auto definitions = Engine::ServiceChecks::Current();
                runOnUiThread([self, start, respond, plan, definitions, serviceIdsFromRequest, elapsed, ids] {
                    if (self == nullptr) {
                        respond(Response::Error(503, QStringLiteral("exiting"), QStringLiteral("Throne is shutting down")));
                        return;
                    }
                    const auto &settings = Configs::dataManager->settingsRepo;
                    if (self->restarting_ || (settings->noSave && !settings->prepare_exit)) {
                        respond(Response::Error(503, QStringLiteral("restarting"), QStringLiteral("Throne is restarting")));
                        return;
                    }
                    if (settings->prepare_exit) {
                        respond(Response::Error(503, QStringLiteral("exiting"), QStringLiteral("Throne is shutting down")));
                        return;
                    }
                    if (!definitions.error.isEmpty()) {
                        respond(Response::Error(503, QStringLiteral("service_unavailable"), definitions.error));
                        return;
                    }
                    QSet<QString> known;
                    for (const auto &check : definitions.checks) known.insert(check.id);
                    QStringList unknown;
                    for (const auto &id : plan->serviceIds) {
                        if (!known.contains(id)) unknown.append(id);
                    }
                    if (!unknown.isEmpty()) {
                        if (serviceIdsFromRequest) {
                            respond(badRequest(QStringLiteral("Unknown service ids: %1").arg(unknown.join(QStringLiteral(", ")))));
                            return;
                        }
                        // The saved setting may hold ids no definition knows any more; drop them and keep going.
                        for (const auto &id : unknown) plan->serviceIds.removeAll(id);
                        if (plan->serviceIds.isEmpty()) {
                            respond(badRequest(QStringLiteral("None of the saved compound_test_service_ids match the current definitions")));
                            return;
                        }
                    }
                    // Profiles may be deleted while the definitions load; re-check and keep the caller order.
                    QSet<int> existing;
                    for (const auto &profile : Configs::dataManager->profilesRepo->GetProfileBatch(ids)) {
                        if (profile != nullptr && profile->type != QStringLiteral("autoselector")) existing.insert(profile->id);
                    }
                    QList<int> liveIds;
                    liveIds.reserve(ids.size());
                    for (const int id : ids) {
                        if (existing.contains(id)) liveIds.append(id);
                    }
                    if (liveIds.isEmpty()) {
                        respond(noProfiles());
                        return;
                    }
                    start(elapsed.elapsed(), liveIds);
                });
            });
            return;
        }

        Engine::TestKind testKind = Engine::TestKind::Speed;
        if (kind == QStringLiteral("latency")) testKind = Engine::TestKind::Latency;
        else if (kind == QStringLiteral("ip")) testKind = Engine::TestKind::Ip;
        else if (kind == QStringLiteral("services")) testKind = Engine::TestKind::Service;
        launchJob(ids, 0, [this, testKind, ids](const std::function<void()> &onFinished) {
            return engine_->runTests(testKind, ids, onFinished);
        });
    }

    void Router::getTests(const Request &, const Responder &respond, int) {
        QJsonArray jobs;
        for (const auto &job : jobs_) jobs.append(jobJson(*job, false));
        respond(Response::Ok(QJsonObject{{"jobs", jobs}}));
    }

    void Router::getTest(const Request &, const Responder &respond, int id) {
        const auto job = findJob(id);
        if (job == nullptr) {
            respond(notFound(QStringLiteral("Unknown test %1").arg(id)));
            return;
        }
        respond(Response::Ok(jobJson(*job, true)));
    }

    void Router::deleteTest(const Request &, const Responder &respond, int id) {
        const auto job = findJob(id);
        if (job == nullptr) {
            respond(notFound(QStringLiteral("Unknown test %1").arg(id)));
            return;
        }
        if (job->state != QStringLiteral("running")) {
            respond(jobResponse(*job));
            return;
        }
        job->cancelRequested = true;
        job->waiters.append(makeWaiter(respond, RouterJobs::kCancelWaitMs, [this, job] { return jobResponse(*job); }));
        // stop() asks the core over a blocking RPC.
        runOnNewThread([engine = engine_] { engine->stopTests(); });
    }

    void Router::deleteResults(const Request &request, const Responder &respond, int) {
        QJsonObject body;
        Response error;
        QList<int> ids;
        if (!bodyObject(request, true, &body, &error) || !readSelection(body, &ids, &error)) {
            respond(error);
            return;
        }
        if (ids.isEmpty()) {
            respond(noProfiles());
            return;
        }
        respond(Response::Ok(QJsonObject{{"cleared", engine_->clearTestResults(ids)}}));
    }

    void Router::finishJob(int jobId, bool stopped) {
        const auto job = findJob(jobId);
        if (job == nullptr || job->state != QStringLiteral("running")) return;
        job->state = stopped || job->cancelRequested ? QStringLiteral("cancelled") : QStringLiteral("done");
        job->finishedAt = QDateTime::currentSecsSinceEpoch();
        noteChanged(Engine::ChangeTopic::Tests | Engine::ChangeTopic::Profiles);
        const auto response = jobResponse(*job);
        for (const auto &waiter : std::exchange(job->waiters, {})) answer(waiter, response);
    }

    std::shared_ptr<Router::Job> Router::findJob(int jobId) const {
        for (const auto &job : jobs_) {
            if (job->id == jobId) return job;
        }
        return nullptr;
    }

    QJsonObject Router::jobJson(const Job &job, bool withResults) const {
        QJsonArray ids;
        for (const int id : job.profileIds) ids.append(id);
        QJsonObject json{
            {"id", job.id},
            {"kind", job.kind},
            {"state", job.state},
            {"profile_ids", ids},
            {"started_at", job.startedAt},
            {"finished_at", job.finishedAt},
        };
        if (withResults && job.state != QStringLiteral("running")) {
            QJsonArray results;
            for (const auto &profile : Configs::dataManager->profilesRepo->GetProfileBatch(job.profileIds)) results.append(profileJson(profile));
            json.insert(QStringLiteral("results"), results);
        }
        return json;
    }

    Response Router::jobResponse(const Job &job) const {
        return Response::Ok(jobJson(job, true), job.state == QStringLiteral("running") ? 202 : 200);
    }
}
