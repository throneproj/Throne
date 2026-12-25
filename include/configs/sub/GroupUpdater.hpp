#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QStringList>

#include <functional>
#include <memory>

#include "include/configs/HopPath.h"
#include "include/configs/sub/ImportReport.hpp"
#include "include/database/entities/Group.h"
#include "include/global/DeviceDetailsHelper.hpp"

namespace Subscription {
    struct RequestIdentity {
        QString userAgent;
        bool sendHwid = false;
        DeviceDetails device;
        Configs::subTlsVersion tlsVersion = Configs::subTlsVersion::automatic;
        Configs::subHttpVersion httpVersion = Configs::subHttpVersion::automatic;
    };

    // The global subscription settings under the group's overrides; nullptr resolves the globals alone.
    RequestIdentity ResolveIdentity(const Configs::Group *group);

    // A panel's answer about the device ID: Remnawave's and 3x-ui's x-hwid-* headers, PasarGuard's 403 texts.
    struct HwidAnswer {
        bool active = false;
        bool notSupported = false;
        bool limitReached = false;
        bool blocked = false;
        int status = 0;

        // The panel serves only clients that send their HWID.
        [[nodiscard]] bool required() const { return notSupported || (active && status >= 400 && status < 500); }
        // The body is a placeholder or an error, never the subscription.
        [[nodiscard]] bool refused() const { return required() || limitReached || blocked; }
    };

    // What a download said besides its body and subscription info.
    struct FetchAnswer {
        // The "routing" header (a Happ routing link), empty when absent.
        QString routing;
        // Content-Disposition's file name without its extension; empty when absent or generic.
        QString fileName;
        HwidAnswer hwid;
    };

    // A refresh's or a quiet import's result. Nothing was applied unless ok().
    struct UpdateOutcome {
        enum class Failure {
            None,
            // The group is gone or archived.
            NoGroup,
            // The download failed; error is free of URLs.
            Fetch,
            // Nothing usable was found; a refresh leaves the group untouched.
            Empty,
            Database,
            Internal,
        };

        int gid = -1;
        Failure failure = Failure::None;
        QString error;
        // An import's stored profiles, in document order.
        QList<int> addedIds;
        // A refresh's reconcile counts.
        int added = 0;
        int updated = 0;
        int removed = 0;
        int kept = 0;
        ImportReport report;

        [[nodiscard]] bool ok() const { return failure == Failure::None; }
    };

    // An imported file's text; name is its base name, empty for text that did not come from a file.
    struct ImportFile {
        QString text;
        QString name;
    };

    // Jobs run one at a time on a background worker, in FIFO order.
    class GroupUpdater : public QObject {
        Q_OBJECT

    public:
        using Finish = std::function<void()>;
        // Runs on the worker thread, or at once on the caller's thread for a request refused before queuing.
        using OutcomeFinish = std::function<void(const UpdateOutcome &)>;
        // failed: the profiles the test found unavailable, with the settings they failed with; none after a stop.
        using UrlFinish = std::function<void(const Configs::PathKeys &failed)>;
        // Must return at once; done may fire on any thread.
        // interactive: the update was started by the user in the window (Surface Diff or Report).
        using UrlTester = std::function<void(const QList<int> &profileIDs, bool interactive, const UrlFinish &done)>;
        using CountryTester = std::function<void(const QList<int> &profileIDs, bool interactive, const Finish &done)>;

        // Where an update's problems go: the log only (automatic), the diff popup (manual refresh), or a report box (a new subscription's first update).
        enum class Surface { Log, Diff, Report };

        void RefreshGroup(int gid, Surface surface);

        void RefreshAll(bool onlyAllowed = false);

        // Runs on every runner poll (UI thread); each group follows its own ResolveAutoUpdate interval.
        void CheckAutoUpdate();

        // Epoch seconds of the next automatic refresh (<= now: due), -1 when none is scheduled. UI thread only.
        [[nodiscard]] qint64 NextAutoUpdate() const;

        // UI thread only. Adds a group for url and queues its first update. name: empty takes the server's file name, else the URL's host.
        void SubscribeUrl(const QString &url, const QString &name = {}, bool autoUpdate = true);

        // Imports go into the group gid. With done, problems go to the log and the outcome; without it, a report box shows them.
        void ImportUrl(int gid, const QString &url, const OutcomeFinish &done = nullptr);

        void ImportText(int gid, const QString &text, const OutcomeFinish &done = nullptr);

        void ImportFiles(int gid, const QList<ImportFile> &files);

        // Copies keep their source's endpoint, which no link carries.
        void CloneProfiles(int gid, const QList<int> &ids);

        void SetUrlTester(UrlTester tester);

        // Runs the IP test that the country filter judges by; same contract as UrlTester.
        void SetCountryTester(CountryTester tester);

        // A refresh of gid that reports its outcome; while gid is already queued or running, done shares that job's outcome.
        void RefreshWithOutcome(int gid, Surface surface, const OutcomeFinish &done);

        // A refresh of gid is queued or running.
        [[nodiscard]] bool IsBusy(int gid);

        // No job is queued or running.
        [[nodiscard]] bool IsIdle();

    signals:
        void asyncUpdateCallback(int gid);

    private:
        struct Job {
            int gid = -1;
            bool batch = false;
            std::function<void()> run;
            // Runs after run() even when it throws.
            Finish finish;
            // A refresh's result, handed to the gid's waiters once the job ends; Internal until run() completes.
            std::shared_ptr<UpdateOutcome> outcome;
        };

        Job refreshJob(int gid, bool batch, Surface surface);
        void enqueue(Job job);
        void enqueueLocked(Job job);
        // Runs import on the worker, unless the group gid is gone by then, and reports the outcome.
        void enqueueImport(int gid, const OutcomeFinish &done, const std::function<UpdateOutcome()> &import);
        void drain();
        UpdateOutcome refresh(int gid, Surface surface);
        void applyRefresh(const std::shared_ptr<Configs::Group> &group, const QString &url, QByteArray body,
                          const Configs::SubUserInfo &subInfo, Surface surface, UpdateOutcome &result);
        void afterUrlTest(int gid, const Configs::PathKeys &failed);
        void afterCountryTest(int gid, bool interactive);
        // The post-update URL test, when the group asks for one.
        void startUrlTest(int gid, const QList<int> &profileIDs, bool interactive);
        // emptyReason replaces the generic "nothing found" when no profile is imported. fileNames: each document's file name, see ParseDocument.
        UpdateOutcome importDocuments(int gid, QList<QByteArray> documents, bool downloaded, const QString &emptyReason = {}, const QStringList &fileNames = {});
        // *answer is filled even when the download fails.
        bool fetch(const QString &url, const QString &name, const RequestIdentity &identity, QByteArray &body,
                   Configs::SubUserInfo &subInfo, QString *error = nullptr, FetchAnswer *answer = nullptr);
        [[nodiscard]] qint64 autoUpdateDue(const Configs::Group &group, qint64 interval) const;

        // UI thread only: in-memory, so a restart retries a failing group once.
        QHash<int, qint64> autoAttempts;

        QMutex mutex;
        QList<Job> queue;
        QSet<int> pending;
        // RefreshWithOutcome callers per gid, called once when that gid's refresh job ends.
        QHash<int, QList<OutcomeFinish>> waiters;
        int pendingBatch = 0;
        bool running = false;
        UrlTester urlTester;
        CountryTester countryTester;
    };

    struct AutoUpdatePlan {
        enum class Source { off, global, group, server };
        qint64 interval = 0; // seconds; 0 = not auto-updated
        Source source = Source::off;
    };

    // The server's interval when respected and sent, else the group's override, else the global setting.
    AutoUpdatePlan ResolveAutoUpdate(const Configs::Group &group);

    GroupUpdater *updater();
} // namespace Subscription
