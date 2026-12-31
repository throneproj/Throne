#include "include/ui/utils/DataViewGenerator.h"

#include "include/global/CountryHelper.hpp"
#include "include/global/Configs.hpp"
#include "include/engine/EngineTr.h"
#include "include/ui/utils/LatencyGrade.h"

#include <algorithm>
#include <array>

namespace {
    struct ItemPriority {
        DataViewItem item;
        DataViewPriority priority;
    };

    // Within one level, the first visible panel in this order is the one shown; ambient status comes last.
    constexpr std::array kItemPriorities = {
        ItemPriority{DataViewItem::SpeedTest, DataViewPriority::Critical},
        ItemPriority{DataViewItem::LatencyTest, DataViewPriority::Critical},
        ItemPriority{DataViewItem::PendingRestart, DataViewPriority::Medium},
        ItemPriority{DataViewItem::Scanner, DataViewPriority::Medium},
        ItemPriority{DataViewItem::Download, DataViewPriority::Medium},
        ItemPriority{DataViewItem::TestSummary, DataViewPriority::Medium},
        ItemPriority{DataViewItem::VpnEndpoint, DataViewPriority::Medium},
        ItemPriority{DataViewItem::AutoSelector, DataViewPriority::Medium},
    };

    constexpr std::array kPriorityOrder = {
        DataViewPriority::Critical,
        DataViewPriority::High,
        DataViewPriority::Medium,
        DataViewPriority::Low,
    };

    DataViewContent::Span dataViewSeparator() {
        return {QStringLiteral("  ·  ")};
    }

    void dataViewAppendGroup(QList<DataViewContent::Span> &spans, const QString &name) {
        if (name.isEmpty()) return;
        spans << dataViewSeparator() << DataViewContent::Span{.text = name, .tone = DataViewContent::Tone::Faded, .elidable = true};
    }

    QString dataViewPercent(qint64 done, qint64 total) {
        const qint64 percent = total > 0 ? std::clamp<qint64>(100 * done / total, 0, 100) : 0;
        return QString::number(percent) + QLatin1Char('%');
    }

    QString dataViewCount(qint64 done, qint64 total) {
        return QStringLiteral(" (%1 / %2)").arg(QString::number(done), QString::number(total));
    }

    DataViewContent::Row dataViewProgressRow(qint64 done, qint64 total) {
        DataViewContent::Bar bar;
        bar.total = total;
        bar.segments = {{done, DataViewContent::Tone::Accent}};
        bar.caption = dataViewPercent(done, total);
        return {.bar = bar};
    }

    DataViewContent dataViewStatus(const QString &key, const QString &summary, DataViewContent::Tone tone, const QString &detail) {
        DataViewContent res;
        res.key = key;
        res.rows << DataViewContent::Row{.spans = {DataViewContent::Span{summary, tone}}};
        if (!detail.isEmpty()) res.rows << DataViewContent::Row{.spans = {DataViewContent::Span{detail, DataViewContent::Tone::Faded}}};
        return res;
    }

    DataViewContent::Tone dataViewLatencyTone(int latencyMs) {
        switch (latencyGradeOf(latencyMs)) {
            case LatencyGrade::Good:        return DataViewContent::Tone::LatencyGood;
            case LatencyGrade::Fair:        return DataViewContent::Tone::LatencyFair;
            case LatencyGrade::Slow:
            case LatencyGrade::Stalled:     return DataViewContent::Tone::LatencySlow;
            case LatencyGrade::None:
            case LatencyGrade::Failed:
            case LatencyGrade::ConnectOnly: break;
        }
        return DataViewContent::Tone::Text;
    }

    QString dataViewScannerProgressLine(const DataViewGenerator::ScannerPanelItem &item) {
        const quint64 percent = item.total > 0 ? qMin<quint64>(100, item.tested * 100 / item.total) : 0;
        return QObject::tr("%1 scan in progress %2/%3 (%4%)")
            .arg(item.name, QString::number(item.tested), QString::number(item.total), QString::number(percent));
    }
}

void DataViewGenerator::setDownloadReport(const DownloadProgressReport &report, bool show) {
    QMutexLocker lk(&mu_);
    download_.visible = show;
    download_.report = report;
}

void DataViewGenerator::seedSpeedTest(int totalProfiles, const QString &groupName) {
    QMutexLocker lk(&mu_);
    speedtest_ = {};
    speedtest_.visible = true;
    speedtest_.totalProfiles = totalProfiles;
    speedtest_.groupName = groupName;
    beginTestRun(Engine::TestKind::Speed);
}

void DataViewGenerator::setSpeedtestProgress(const QString &profileName, const libcore::SpeedTestResult &result) {
    QMutexLocker lk(&mu_);
    speedtest_.profileName = profileName;
    speedtest_.dlSpeed = QString::fromStdString(result.dl_speed.value());
    speedtest_.ulSpeed = QString::fromStdString(result.ul_speed.value());
    speedtest_.serverCountryFlag = CountryCodeToFlag(CountryNameToCode(QString::fromStdString(result.server_country.value())));
    speedtest_.serverCountry = QString::fromStdString(result.server_country.value());
    speedtest_.serverName = QString::fromStdString(result.server_name.value());
}

void DataViewGenerator::seedLatencyTest(Engine::TestKind kind, int totalProfiles, const QString &groupName) {
    QMutexLocker lk(&mu_);
    latencyTest_.visible = true;
    latencyTest_.kind = kind;
    latencyTest_.totalProfiles = totalProfiles;
    latencyTest_.groupName = groupName;
    beginTestRun(kind);
}

void DataViewGenerator::setAutoSelectorStatus(const QString &summary, const QString &detail) {
    QMutexLocker lk(&mu_);
    autoSelector_.summary = summary;
    autoSelector_.detail = detail;
    autoSelector_.visible = !summary.isEmpty();
}

void DataViewGenerator::setVpnEndpointStatus(const QString &summary, const QString &detail, bool problem) {
    QMutexLocker lk(&mu_);
    vpnEndpoint_.summary = summary;
    vpnEndpoint_.detail = detail;
    vpnEndpoint_.problem = problem;
    vpnEndpoint_.visible = !summary.isEmpty();
}

void DataViewGenerator::setPendingRestartReasons(const QStringList &reasons) {
    QMutexLocker lk(&mu_);
    pendingRestart_.reasons = reasons;
    pendingRestart_.visible = !reasons.isEmpty();
}

void DataViewGenerator::setScannerPanel(const QList<ScannerPanelItem> &items) {
    QMutexLocker lk(&mu_);
    scanner_ = items;
}

void DataViewGenerator::addTestProgress(const Engine::TestOutcome &outcome) {
    using Verdict = Engine::TestOutcome::Verdict;
    QMutexLocker lk(&mu_);
    auto &counts = testCounts_;
    int *band = nullptr;
    if (testKind_ == Engine::TestKind::Latency || testKind_ == Engine::TestKind::Tcping) {
        switch (latencyGradeOf(outcome.latencyMs)) {
            case LatencyGrade::Good:        band = &counts.good; break;
            case LatencyGrade::Fair:        band = &counts.fair; break;
            case LatencyGrade::Slow:        band = &counts.slow; break;
            case LatencyGrade::None:
            case LatencyGrade::Stalled:
            case LatencyGrade::Failed:
            case LatencyGrade::ConnectOnly: break;
        }
    }
    if (outcome.verdict == Verdict::Stalled) {
        ++counts.stalled;
        --counts.passed;
        if (band != nullptr) --*band;
        return;
    }
    ++counts.tested;
    if (outcome.verdict == Verdict::Failed) {
        ++counts.failed;
        return;
    }
    if (outcome.verdict == Verdict::Skipped) {
        ++counts.skipped;
        return;
    }
    ++counts.passed;
    if (band != nullptr) ++*band;
}

DataViewGenerator::TestCounts DataViewGenerator::testCounts() const {
    QMutexLocker lk(&mu_);
    return testCounts_;
}

bool DataViewGenerator::testsStopping() const {
    QMutexLocker lk(&mu_);
    return testsStopping_;
}

void DataViewGenerator::clearTestSections(const std::optional<TestSummary> &summary) {
    QMutexLocker lk(&mu_);
    latencyTest_ = {};
    speedtest_ = {};
    testSummary_ = summary;
    // Beside a summary they stay as the run left them, until the next seed.
    if (!summary) {
        testCounts_ = {};
        testsStopping_ = false;
    }
}

void DataViewGenerator::clearTestSummary() {
    QMutexLocker lk(&mu_);
    testSummary_.reset();
}

void DataViewGenerator::markTestsStopping() {
    QMutexLocker lk(&mu_);
    testsStopping_ = true;
}

DataViewContent DataViewGenerator::build() {
    QMutexLocker lk(&mu_);
    for (const auto priority : kPriorityOrder) {
        for (const auto &entry : kItemPriorities) {
            if (entry.priority == priority && itemVisible(entry.item)) return itemContent(entry.item);
        }
    }
    return {};
}

void DataViewGenerator::beginTestRun(Engine::TestKind kind) {
    testKind_ = kind;
    testCounts_ = {};
    testsStopping_ = false;
    testSummary_.reset();
}

bool DataViewGenerator::itemVisible(DataViewItem item) const {
    switch (item) {
        case DataViewItem::Download:       return download_.visible;
        case DataViewItem::SpeedTest:      return speedtest_.visible;
        case DataViewItem::LatencyTest:    return latencyTest_.visible;
        case DataViewItem::TestSummary:    return testSummary_.has_value();
        case DataViewItem::AutoSelector:   return autoSelector_.visible;
        case DataViewItem::VpnEndpoint:    return vpnEndpoint_.visible;
        case DataViewItem::PendingRestart: return pendingRestart_.visible;
        case DataViewItem::Scanner:        return !scanner_.isEmpty();
    }
    return false;
}

DataViewContent DataViewGenerator::itemContent(DataViewItem item) const {
    switch (item) {
        case DataViewItem::Download:       return downloadContent();
        case DataViewItem::SpeedTest:      return speedTestContent();
        case DataViewItem::LatencyTest:    return latencyTestContent();
        case DataViewItem::TestSummary:    return testSummaryContent();
        case DataViewItem::PendingRestart: return pendingRestartContent();
        case DataViewItem::Scanner:        return scannerContent();
        case DataViewItem::AutoSelector:
            return dataViewStatus(QStringLiteral("autoselector"), autoSelector_.summary, Tone::Text, autoSelector_.detail);
        case DataViewItem::VpnEndpoint:
            return dataViewStatus(QStringLiteral("vpn"), vpnEndpoint_.summary, vpnEndpoint_.problem ? Tone::Danger : Tone::Info,
                                  vpnEndpoint_.detail);
    }
    return {};
}

DataViewGenerator::Row DataViewGenerator::testBar(Engine::TestKind kind, const TestCounts &counts, qint64 done, int total) {
    if (kind == Engine::TestKind::Speed) return dataViewProgressRow(done, total);
    DataViewContent::Bar bar;
    bar.total = total;
    bar.caption = dataViewPercent(done, total);
    if (kind == Engine::TestKind::Latency || kind == Engine::TestKind::Tcping) {
        // Passed without a latency band: VPN profiles that only connect.
        const int unbanded = qMax(0, counts.passed - counts.good - counts.fair - counts.slow);
        bar.segments = {{counts.good, Tone::LatencyGood}, {counts.fair, Tone::LatencyFair}, {counts.slow, Tone::LatencySlow},
                        {counts.stalled, Tone::LatencySlow}, {unbanded, Tone::Info}, {counts.failed, Tone::LatencyFailed},
                        {counts.skipped, Tone::Faint}};
        if (counts.stalled > 0) {
            bar.toolTip = MainWindowTr::tr("%1 under 100 ms · %2 under 300 ms · %3 slower · %4 stall · %5 failed")
                              .arg(QString::number(counts.good), QString::number(counts.fair), QString::number(counts.slow),
                                   QString::number(counts.stalled), QString::number(counts.failed));
        } else if (counts.tested > 0) {
            bar.toolTip = MainWindowTr::tr("%1 under 100 ms · %2 under 300 ms · %3 slower · %4 failed")
                              .arg(QString::number(counts.good), QString::number(counts.fair), QString::number(counts.slow),
                                   QString::number(counts.failed));
        }
    } else {
        bar.segments = {{counts.passed, Tone::LatencyGood}, {counts.failed, Tone::LatencyFailed}, {counts.skipped, Tone::Faint}};
    }
    return {.bar = bar};
}

void DataViewGenerator::appendVerdicts(QList<Span> &spans, const TestCounts &counts) {
    spans << dataViewSeparator() << Span{MainWindowTr::tr("%1 ok").arg(counts.passed)};
    if (counts.stalled > 0) spans << dataViewSeparator() << Span{MainWindowTr::tr("%1 stall").arg(counts.stalled)};
    spans << dataViewSeparator() << Span{MainWindowTr::tr("%1 failed").arg(counts.failed)};
    if (counts.skipped > 0) spans << dataViewSeparator() << Span{MainWindowTr::tr("%1 skipped").arg(counts.skipped)};
}

void DataViewGenerator::appendStop(QList<Span> &spans) const {
    spans << dataViewSeparator();
    spans.last().pinned = true;
    if (testsStopping_) spans << Span{.text = MainWindowTr::tr("Stopping"), .tone = Tone::Faded, .pinned = true};
    else spans << Span{.text = MainWindowTr::tr("Stop"), .tone = Tone::Accent, .action = QString::fromLatin1(StopTestsActionUrl), .pinned = true};
}

void DataViewGenerator::appendSpeeds(QList<Span> &spans) const {
    const auto &dl = speedtest_.dlSpeed;
    const auto &ul = speedtest_.ulSpeed;
    if (!dl.isEmpty()) spans << Span{QStringLiteral("↓ ") + dl, Tone::Info};
    if (!dl.isEmpty() && !ul.isEmpty()) spans << Span{QStringLiteral("   ")};
    if (!ul.isEmpty()) spans << Span{QStringLiteral("↑ ") + ul, Tone::Success};
}

DataViewContent DataViewGenerator::latencyTestContent() const {
    const auto kind = latencyTest_.kind;
    const int total = latencyTest_.totalProfiles;
    const auto &counts = testCounts_;
    DataViewContent res;
    QString title;
    if (kind == Engine::TestKind::Ip) {
        res.key = QStringLiteral("test:ip");
        title = MainWindowTr::tr("Running exit IP test");
    } else if (kind == Engine::TestKind::Service) {
        res.key = QStringLiteral("test:service");
        title = MainWindowTr::tr("Running service check");
    } else if (kind == Engine::TestKind::Tcping) {
        res.key = QStringLiteral("test:tcping");
        title = MainWindowTr::tr("Running TCPing");
    } else {
        res.key = QStringLiteral("test:url");
        title = MainWindowTr::tr("Running URL test");
    }
    Row row;
    if (total > 1) {
        // Everything is timed, but the core still loads data from what passed last.
        const bool checkingStalls = kind == Engine::TestKind::Latency && counts.tested >= total &&
                                    Configs::dataManager->settingsRepo->url_test_check_stall;
        res.rows << testBar(kind, counts, counts.tested, total);
        row.spans << Span{checkingStalls ? MainWindowTr::tr("Checking for stalls") : title + dataViewCount(counts.tested, total)};
        dataViewAppendGroup(row.spans, latencyTest_.groupName);
        if (counts.tested > 0) appendVerdicts(row.spans, counts);
    } else {
        row.spans << Span{title};
        dataViewAppendGroup(row.spans, latencyTest_.groupName);
    }
    appendStop(row.spans);
    res.rows << row;
    return res;
}

DataViewContent DataViewGenerator::speedTestContent() const {
    const int total = speedtest_.totalProfiles;
    const auto &counts = testCounts_;
    const bool speedsKnown = !speedtest_.dlSpeed.isEmpty() || !speedtest_.ulSpeed.isEmpty();
    DataViewContent res;
    res.key = QStringLiteral("test:speed");
    Row row;
    // The first probe has no profile name until its first poll.
    row.spans << Span{.text = speedtest_.profileName.isEmpty() ? MainWindowTr::tr("Running speed test")
                                                               : MainWindowTr::tr("Running speed test: %1").arg(speedtest_.profileName),
                      .elidable = true};
    if (total > 1) {
        // Progress counts started probes, and the last one is still running.
        res.rows << testBar(Engine::TestKind::Speed, counts, qMax(0, counts.tested - 1), total);
        row.spans << Span{dataViewCount(counts.tested, total)};
        dataViewAppendGroup(row.spans, speedtest_.groupName);
        if (speedsKnown) {
            row.spans << dataViewSeparator();
            appendSpeeds(row.spans);
        }
        appendStop(row.spans);
        res.rows << row;
    } else {
        dataViewAppendGroup(row.spans, speedtest_.groupName);
        appendStop(row.spans);
        res.rows << row;
        if (speedsKnown) {
            Row speeds;
            appendSpeeds(speeds.spans);
            res.rows << speeds;
        }
    }
    if (!speedtest_.serverName.isEmpty()) {
        res.toolTip = MainWindowTr::tr("Server: %1%2, %3").arg(speedtest_.serverCountryFlag, speedtest_.serverCountry, speedtest_.serverName);
    }
    return res;
}

DataViewContent DataViewGenerator::testSummaryContent() const {
    const auto &summary = *testSummary_;
    const auto &counts = summary.counts;
    DataViewContent res;
    QString title;
    switch (summary.kind) {
        case Engine::TestKind::Latency:
            res.key = QStringLiteral("summary:url");
            title = summary.stopped ? MainWindowTr::tr("URL test stopped") : MainWindowTr::tr("URL test done");
            break;
        case Engine::TestKind::Tcping:
            res.key = QStringLiteral("summary:tcping");
            title = summary.stopped ? MainWindowTr::tr("TCPing stopped") : MainWindowTr::tr("TCPing done");
            break;
        case Engine::TestKind::Ip:
            res.key = QStringLiteral("summary:ip");
            title = summary.stopped ? MainWindowTr::tr("Exit IP test stopped") : MainWindowTr::tr("Exit IP test done");
            break;
        case Engine::TestKind::Service:
            res.key = QStringLiteral("summary:service");
            title = summary.stopped ? MainWindowTr::tr("Service check stopped") : MainWindowTr::tr("Service check done");
            break;
        case Engine::TestKind::Speed:
            res.key = QStringLiteral("summary:speed");
            title = summary.stopped ? MainWindowTr::tr("Speed test stopped") : MainWindowTr::tr("Speed test done");
            break;
    }
    const bool speed = summary.kind == Engine::TestKind::Speed;
    res.rows << testBar(summary.kind, counts, speed ? counts.passed : counts.tested, summary.total);

    Row row;
    row.spans << Span{title};
    dataViewAppendGroup(row.spans, summary.groupName);
    if (speed) {
        row.spans << dataViewSeparator() << Span{MainWindowTr::tr("%1 tested").arg(counts.passed)};
    } else {
        appendVerdicts(row.spans, counts);
    }
    if ((summary.kind == Engine::TestKind::Latency || summary.kind == Engine::TestKind::Tcping) && summary.fastestId >= 0) {
        row.spans << dataViewSeparator() << Span{MainWindowTr::tr("fastest") + QLatin1Char(' ')}
                  << Span{summary.fastestName, Tone::Accent,
                          QString::fromLatin1(ShowProfileActionPrefix) + QString::number(summary.fastestId), true};
        if (summary.fastestMs > 0) {
            row.spans << Span{QStringLiteral(", ")}
                      << Span{QStringLiteral("%1 ms").arg(summary.fastestMs), dataViewLatencyTone(summary.fastestMs)};
        }
    }
    res.rows << row;
    return res;
}

DataViewContent DataViewGenerator::pendingRestartContent() const {
    DataViewContent res;
    res.key = QStringLiteral("restart");
    res.rows << Row{.spans = {Span{QObject::tr("Settings changed, restart to apply"), Tone::Info}}};
    res.rows << Row{.spans = {Span{QObject::tr("Restart"), Tone::Accent, QString::fromLatin1(RestartActionUrl)},
                              dataViewSeparator(),
                              Span{QObject::tr("Ignore"), Tone::Muted, QString::fromLatin1(DismissRestartActionUrl)}}};
    if (!pendingRestart_.reasons.isEmpty()) {
        res.toolTip = QObject::tr("Changed: %1").arg(pendingRestart_.reasons.join(QStringLiteral(", ")));
    }
    return res;
}

DataViewContent DataViewGenerator::scannerContent() const {
    quint64 tested = 0;
    quint64 total = 0;
    int found = 0;
    for (const auto &item : scanner_) {
        tested += item.tested;
        total += item.total;
        found += item.found;
    }
    DataViewContent res;
    res.key = QStringLiteral("scanner");
    res.rows << dataViewProgressRow(static_cast<qint64>(tested), static_cast<qint64>(total));

    Row row;
    if (scanner_.size() == 1) {
        const auto &item = scanner_.first();
        row.spans << Span{.text = QObject::tr("Scanning %1").arg(item.name), .elidable = true}
                  << Span{dataViewCount(static_cast<qint64>(item.tested), static_cast<qint64>(item.total))};
    } else {
        row.spans << Span{QObject::tr("%1 scans in progress").arg(scanner_.size())};
        QStringList lines;
        for (const auto &item : scanner_) {
            QString line = dataViewScannerProgressLine(item);
            if (item.found > 0) line += dataViewSeparator().text + QObject::tr("%1 found").arg(item.found);
            lines << line;
        }
        res.toolTip = lines.join(u'\n');
    }
    if (found > 0) row.spans << dataViewSeparator() << Span{QObject::tr("%1 found").arg(found), Tone::Success};
    res.rows << row;
    return res;
}

DataViewContent DataViewGenerator::downloadContent() const {
    const auto &report = download_.report;
    DataViewContent res;
    res.key = QStringLiteral("download");
    const Span title{.text = MainWindowTr::tr("Downloading %1").arg(report.fileName), .elidable = true};
    if (report.totalSize > 0) {
        res.rows << dataViewProgressRow(report.downloadedSize, report.totalSize);
        res.rows << Row{.spans = {title, dataViewSeparator(),
                                  Span{ReadableSize(report.downloadedSize) + QStringLiteral(" / ") + ReadableSize(report.totalSize)}}};
    } else {
        res.rows << Row{.spans = {title, dataViewSeparator(), Span{ReadableSize(report.downloadedSize)}}};
    }
    return res;
}
