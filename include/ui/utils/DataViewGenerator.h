#pragma once

#include <QMutex>
#include <QString>
#include <QStringList>
#include <optional>
#include "include/engine/tests/TestObserver.h"
#include "include/global/HTTPRequestHelper.hpp"
#include "include/ui/utils/DataViewContent.h"
#ifndef Q_MOC_RUN
#include <core/gen/libcore.pb.h>
#endif

// Declaration order is descending urgency; only one panel of the highest occupied level is ever shown.
enum class DataViewPriority { Critical, High, Medium, Low };

enum class DataViewItem { Download, SpeedTest, LatencyTest, TestSummary, AutoSelector, VpnEndpoint, PendingRestart, Scanner };

class DataViewGenerator {
public:
    struct ScannerPanelItem {
        QString name;
        quint64 tested = 0;
        quint64 total = 0;
        int found = 0;
    };

    // What a run's profiles came to, as far as the progress view tells them apart.
    struct TestCounts {
        int tested = 0;  // every outcome, skipped ones included
        int good = 0;    // URL tests: passed, by the profile table's latency bands
        int fair = 0;
        int slow = 0;
        int passed = 0;  // all passed, URL tests included (good + fair + slow there)
        int stalled = 0; // URL tests: passed, but froze under load; not in passed
        int failed = 0;
        int skipped = 0;
    };

    // Shown for a while after an interactive run, in place of its progress.
    struct TestSummary {
        Engine::TestKind kind = Engine::TestKind::Latency;
        QString groupName;
        bool stopped = false;
        int total = 0;
        TestCounts counts;
        int fastestId = -1; // URL tests
        QString fastestName;
        int fastestMs = 0;
    };

    static constexpr auto RestartActionUrl = "throne-action:restart-proxy";
    static constexpr auto DismissRestartActionUrl = "throne-action:dismiss-restart";
    static constexpr auto StopTestsActionUrl = "throne-action:stop-tests";
    static constexpr auto ShowProfileActionPrefix = "throne-action:show-profile:"; // + profile id

    void setDownloadReport(const DownloadProgressReport &report, bool show);

    void seedSpeedTest(int totalProfiles, const QString &groupName);

    void setSpeedtestProgress(const QString &profileName, const libcore::SpeedTestResult &result);

    // kind: Latency, Ip or Service.
    void seedLatencyTest(Engine::TestKind kind, int totalProfiles, const QString &groupName);

    void setAutoSelectorStatus(const QString &summary, const QString &detail);

    void setVpnEndpointStatus(const QString &summary, const QString &detail, bool problem);

    // An empty list hides the panel.
    void setPendingRestartReasons(const QStringList &reasons);

    void setScannerPanel(const QList<ScannerPanelItem> &items);

    void addTestProgress(const Engine::TestOutcome &outcome);

    [[nodiscard]] TestCounts testCounts() const;

    [[nodiscard]] bool testsStopping() const;

    // Ends the test panels; a summary, when given, takes their place until clearTestSummary().
    void clearTestSections(const std::optional<TestSummary> &summary = std::nullopt);

    void clearTestSummary();

    // Hides the Stop link until the next test seeds its panel.
    void markTestsStopping();

    DataViewContent build();

private:
    using Tone = DataViewContent::Tone;
    using Span = DataViewContent::Span;
    using Row = DataViewContent::Row;

    struct DownloadPanelState {
        bool visible = false;
        DownloadProgressReport report = {};
    };

    struct SpeedtestPanelState {
        bool visible = false;
        QString groupName;
        QString profileName;
        QString dlSpeed;
        QString ulSpeed;
        QString serverCountryFlag;
        QString serverCountry;
        QString serverName;
        int totalProfiles = 0;
    };

    struct LatencyTestPanelState {
        bool visible = false;
        Engine::TestKind kind = Engine::TestKind::Latency;
        int totalProfiles = 0;
        QString groupName;
    };

    struct AutoSelectorPanelState {
        bool visible = false;
        QString summary;
        QString detail;
    };

    struct VpnEndpointPanelState {
        bool visible = false;
        bool problem = false;
        QString summary;
        QString detail;
    };

    struct PendingRestartPanelState {
        bool visible = false;
        QStringList reasons;
    };

    // Assume mu_ is held.
    void beginTestRun(Engine::TestKind kind);

    [[nodiscard]] bool itemVisible(DataViewItem item) const;

    // The *Content helpers assume build already holds mu_.
    [[nodiscard]] DataViewContent itemContent(DataViewItem item) const;

    [[nodiscard]] DataViewContent latencyTestContent() const;

    [[nodiscard]] DataViewContent speedTestContent() const;

    [[nodiscard]] DataViewContent testSummaryContent() const;

    [[nodiscard]] DataViewContent pendingRestartContent() const;

    [[nodiscard]] DataViewContent scannerContent() const;

    [[nodiscard]] DataViewContent downloadContent() const;

    void appendStop(QList<Span> &spans) const;

    void appendSpeeds(QList<Span> &spans) const;

    // done feeds the caption, and a speed test's one segment.
    static Row testBar(Engine::TestKind kind, const TestCounts &counts, qint64 done, int total);

    static void appendVerdicts(QList<Span> &spans, const TestCounts &counts);

    // Pool threads seed and feed the panels while build reads them.
    mutable QMutex mu_;

    DownloadPanelState download_ = {};
    SpeedtestPanelState speedtest_ = {};
    LatencyTestPanelState latencyTest_ = {};
    AutoSelectorPanelState autoSelector_ = {};
    VpnEndpointPanelState vpnEndpoint_ = {};
    PendingRestartPanelState pendingRestart_ = {};
    QList<ScannerPanelItem> scanner_;
    // The kind seeded last; addTestProgress grades URL outcomes only.
    Engine::TestKind testKind_ = Engine::TestKind::Latency;
    TestCounts testCounts_ = {};
    bool testsStopping_ = false;
    std::optional<TestSummary> testSummary_;
};
