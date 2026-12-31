#include "include/ui/mainwindow.h"
#include "NkrVersion.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "include/api/RPC.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"
#include "include/database/SettingsRepo.h"
#include "include/engine/Lifecycle.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/vpn/VpnAuthController.h"
#include "include/engine/vpn/VpnEndpoints.h"
#include "include/global/LocalNetwork.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/stats/autoselector/AutoSelectorMonitor.hpp"
#include "include/sys/KillSwitch.hpp"
#include "include/ui/app/GuiStartup.h"
#include "include/ui/setting/Icon.hpp"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/stats/dialog_auto_selector.h"
#include "include/ui/utils/LatencyGrade.h"
#include "include/ui/utils/ProfilesTableFilterHeader.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ProfilesTableMotion.h"
#include "include/ui/widget/BusySpinner.hpp"
#include "include/ui/widget/LiveChart.h"
#include "include/ui/widget/StartStopButton.hpp"

namespace {
    struct RunningContext {
        QString groupName;
        QString detail;
    };

    // The detail is the VPN endpoint's exit state while it reports one, else the exit country.
    RunningContext runningContextOf(const Configs::Profile *running, const QString &vpnExitState) {
        if (running == nullptr) return {};
        const auto group = Configs::dataManager->groupsRepo->GetGroup(running->gid);
        return {group != nullptr ? group->name : QString(), vpnExitState.isEmpty() ? running->runningCountryInfo : vpnExitState};
    }

    // Empty when the profiles are not all of one group.
    QString testGroupName(const QList<int> &profileIds) {
        if (profileIds.isEmpty()) return {};
        const auto first = Configs::dataManager->profilesRepo->GetProfile(profileIds.first());
        const auto group = first != nullptr ? Configs::dataManager->groupsRepo->GetGroup(first->gid) : nullptr;
        if (group == nullptr) return {};
        const auto members = group->Profiles();
        const QSet<int> known(members.cbegin(), members.cend());
        return std::ranges::all_of(profileIds, [&known](int id) { return known.contains(id); }) ? group->name : QString();
    }
}

bool MainWindow::usesTightLabels() const {
    const QString locale = GuiStartup::TranslationLocale();
    return locale.startsWith("zh") || locale.startsWith("ru");
}

void MainWindow::applyThemeLayout() {
    ui->profilesTableView->applyLook();
    const bool look = themeManager()->look() != nullptr;
    if (look == m_lookLayout) return;
    m_lookLayout = look;

    auto *rows = static_cast<QBoxLayout *>(centralWidget()->layout());
    auto *top = ui->horizontalLayout_2;
    auto *status = ui->horizontalLayout;
    if (look) {
        m_toolButtonSheet = ui->toolButton_program->styleSheet();
        rows->setContentsMargins(10, 8, 10, 6);
        status->setContentsMargins(2, 0, 2, 0);
        const int start = top->indexOf(ui->toolButton_startstop);
        top->insertSpacing(start + 1, 6);
        top->insertSpacing(start, 8);
    } else {
        rows->unsetContentsMargins();
        status->unsetContentsMargins();
        const int start = top->indexOf(ui->toolButton_startstop);
        delete top->takeAt(start + 1);
        delete top->takeAt(start - 1);
    }
    rows->setSpacing(look ? 5 : -1);
    top->setSpacing(look ? 4 : -1);
    ui->verticalLayout_4->setSpacing(look ? 6 : -1);

    status->setStretchFactor(ui->label_running, look ? 8 : 0);
    status->setStretchFactor(ui->label_inbound, look ? 7 : 0);
    status->setStretchFactor(ui->label_speed, look ? 5 : 0);

    // The panes frame them.
    for (QFrame *view : std::initializer_list<QFrame *>{ui->masterLogBrowser, ui->connections}) view->setFrameShape(look ? QFrame::NoFrame : QFrame::StyledPanel);
    for (QToolButton *button : topBarButtons()) button->setStyleSheet(look ? QString() : m_toolButtonSheet);
    applyTopBarMetrics();
}

QList<QToolButton *> MainWindow::topBarButtons() const {
    return {ui->toolButton_program, ui->toolButton_preferences, ui->toolButton_testing, ui->toolButton_routing, ui->toolButton_tools};
}

void MainWindow::applyTopBarMetrics() {
    const QList<QToolButton*> menuButtons = topBarButtons();
    // Drop the previous run's floor: a stale minimum gets baked into minimumSizeHint() below.
    for (auto* b : menuButtons) b->setMinimumWidth(0);

    int uniformButtonWidth = 0;
    for (auto* b : menuButtons) {
        b->ensurePolished();
        uniformButtonWidth = qMax(uniformButtonWidth, b->sizeHint().width());
    }

    // CJK glyphs and long RU labels fill QToolButton's one-space slack and run into the chevron (#1665, #1829).
    if (usesTightLabels()) {
        uniformButtonWidth += 2 * fontMetrics().horizontalAdvance(' ');
    }
    for (auto* b : menuButtons) b->setMinimumWidth(uniformButtonWidth);

    // Without room for long speeds, the row would shift with every digit.
    const QString speed = QStringLiteral("888.88 KiB↑ 888.88 KiB↓");
    ui->label_speed->setMinimumWidth(m_lookLayout ? ui->label_speed->fontMetrics().size(0, QObject::tr("Proxy: %1\nDirect: %2").arg(speed, speed)).width() : 0);

    auto* centralLayout = centralWidget()->layout();
    // Nested layouts keep stale minimums until the next layout pass.
    centralLayout->activate();
    const QMargins margins = centralLayout->contentsMargins();
    // Top bar only: the rows below show profile names, and an explicit minimum never shrinks back (#2081).
    const int topBarWidth = ui->horizontalLayout_2->minimumSize().width() + margins.left() + margins.right();
    setMinimumSize(qMax(designMinimumSize.width(), topBarWidth),
                   qMax(designMinimumSize.height(), minimumSizeHint().height()));
}

void MainWindow::UpdateDataView(bool force)
{
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const qint64 sinceLast = now - lastUpdatedMs.load();
    if (!force && sinceLast < 100)
    {
        // One trailing update per burst, so the last state of a burst still lands.
        if (!m_dataViewFlushQueued.exchange(true)) {
            runOnUiThread([this, wait = int(std::clamp<qint64>(100 - sinceLast, 0, 100))] {
                QTimer::singleShot(wait, this, [this] {
                    m_dataViewFlushQueued.store(false);
                    UpdateDataView(true);
                });
            });
        }
        return;
    }
    const auto content = dataViewGenerator_.build();
    runOnUiThreadAndWait([&] { ui->data_view->setContent(content); });
    lastUpdatedMs.store(QDateTime::currentMSecsSinceEpoch());
}

void MainWindow::testPanelSeeded(Engine::TestKind kind, int totalProfiles, const QList<int> &profileIds)
{
    const QString groupName = testGroupName(profileIds);
    {
        QMutexLocker lock(&m_testPanelMu);
        m_testPanel = {kind, profileIds, totalProfiles, QDateTime::currentSecsSinceEpoch(), groupName};
    }
    int column = -1;
    switch (kind) {
        case Engine::TestKind::Latency:
        case Engine::TestKind::Tcping:
            dataViewGenerator_.seedLatencyTest(kind, totalProfiles, groupName);
            column = ProfilesTableModel::ColLatency;
            break;
        case Engine::TestKind::Ip:
            dataViewGenerator_.seedLatencyTest(kind, totalProfiles, groupName);
            column = ProfilesTableModel::ColExitIP;
            break;
        case Engine::TestKind::Service:
            dataViewGenerator_.seedLatencyTest(kind, totalProfiles, groupName);
            column = ProfilesTableModel::ColExitIP;
            break;
        case Engine::TestKind::Speed:
            dataViewGenerator_.seedSpeedTest(totalProfiles, groupName);
            column = ProfilesTableModel::ColSpeed;
            break;
    }
    runOnUiThread([this] {
        ui->menu_stop_testing->setEnabled(true);
        if (m_testSummaryTimer != nullptr) m_testSummaryTimer->stop();
    });
    if (column < 0 || profileIds.isEmpty()) return;
    runOnUiThread([this, kind, column, profileIds] {
        if (kind == Engine::TestKind::Latency || kind == Engine::TestKind::Tcping || kind == Engine::TestKind::Ip) {
            ui->profilesTableView->motion()->beginTests(column, profileIds);
        }
        QSet<int> tested;
        bool currentChanged = false;
        for (int gid : Configs::dataManager->groupsRepo->GetAllGroupIds()) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (!group || (group->visible_columns & (1 << column))) continue;
            // Service icons show in the Exit IP column only while the group includes them.
            if (kind == Engine::TestKind::Service && !group->show_services) continue;
            if (tested.isEmpty()) tested = QSet<int>(profileIds.cbegin(), profileIds.cend());
            const auto members = group->Profiles();
            if (std::ranges::none_of(members, [&tested](int id) { return tested.contains(id); })) continue;
            group->visible_columns |= 1 << column;
            Configs::dataManager->groupsRepo->SaveView(group);
            currentChanged |= gid == Configs::dataManager->settingsRepo->current_group;
        }
        if (currentChanged) refresh_proxy_list_column_size();
    });
}

void MainWindow::testProgressed(const Engine::TestOutcome &outcome)
{
    dataViewGenerator_.addTestProgress(outcome);
}

void MainWindow::testPanelsCleared(bool interactive)
{
    // Built here, on the test thread, so the summary is in place for the testViewChanged that follows.
    const auto summary = interactive ? testSummary() : std::nullopt;
    dataViewGenerator_.clearTestSections(summary);
    runOnUiThread([this, summarized = summary.has_value()] {
        ui->menu_stop_testing->setEnabled(false);
        ui->profilesTableView->motion()->endTests();
        if (summarized && m_testSummaryTimer != nullptr) m_testSummaryTimer->start();
    });
}

std::optional<DataViewGenerator::TestSummary> MainWindow::testSummary()
{
    TestPanelSeed seed;
    {
        QMutexLocker lock(&m_testPanelMu);
        seed = m_testPanel;
    }
    DataViewGenerator::TestSummary summary;
    summary.kind = seed.kind;
    summary.groupName = seed.groupName;
    summary.stopped = dataViewGenerator_.testsStopping();
    summary.total = seed.total;
    summary.counts = dataViewGenerator_.testCounts();
    // One profile's result already shows in its row.
    if (seed.total <= 1 || summary.counts.tested == 0) return std::nullopt;
    if (seed.kind != Engine::TestKind::Latency && seed.kind != Engine::TestKind::Tcping) return summary;

    const int skipped = seed.kind == Engine::TestKind::Tcping ? summary.counts.skipped : 0;
    // The final reply settles what the polls could only guess, such as VPN profiles that connect without a latency.
    DataViewGenerator::TestCounts counts;
    for (const int id : seed.profileIds) {
        const auto profile = Configs::dataManager->profilesRepo->GetProfile(id);
        if (profile == nullptr || profile->latency_at < seed.sinceSecs) continue;
        ++counts.tested;
        switch (latencyGradeOf(profile->latency)) {
            case LatencyGrade::Good:        ++counts.good; ++counts.passed; break;
            case LatencyGrade::Fair:        ++counts.fair; ++counts.passed; break;
            case LatencyGrade::Slow:        ++counts.slow; ++counts.passed; break;
            case LatencyGrade::ConnectOnly: ++counts.passed; break;
            case LatencyGrade::Stalled:     ++counts.stalled; break;
            case LatencyGrade::Failed:      ++counts.failed; break;
            case LatencyGrade::None:        ++counts.skipped; break;
        }
        if (profile->latency > 0 && (summary.fastestId < 0 || profile->latency < summary.fastestMs)) {
            summary.fastestId = id;
            summary.fastestMs = profile->latency;
            summary.fastestName = profile->outbound != nullptr ? profile->outbound->DisplayName() : profile->name;
        }
    }
    if (skipped > 0) {
        counts.skipped += skipped;
        counts.tested += skipped;
    }
    if (counts.tested == 0) return std::nullopt;
    summary.counts = counts;
    return summary;
}

void MainWindow::testViewChanged(bool force)
{
    UpdateDataView(force);
}

void MainWindow::speedTestProgress(const QString &profileName, const libcore::SpeedTestResult &result)
{
    dataViewGenerator_.setSpeedtestProgress(profileName, result);
}

void MainWindow::testedProfilesChanged(const QList<int> &profileIds)
{
    ui->profilesTableView->motion()->testsApplied(profileIds);
    refresh_proxy_list(profileIds);
}

QString MainWindow::restartReasonText(Engine::RestartReason reason)
{
    switch (reason) {
        case Engine::RestartReason::Settings: return tr("Settings");
        case Engine::RestartReason::Routing: return tr("Routing");
        case Engine::RestartReason::Profile: return tr("Profile");
        case Engine::RestartReason::Group: return tr("Group");
    }
    return QObject::tr("Settings");
}

void MainWindow::showRestartReasons()
{
    QStringList reasons;
    for (const auto reason : connection()->restartReasons()) reasons << restartReasonText(reason);
    dataViewGenerator_.setPendingRestartReasons(reasons);
    UpdateDataView(true);
}

void MainWindow::showVpnEndpointStatus(const QString &summary, const QString &detail, bool problem)
{
    dataViewGenerator_.setVpnEndpointStatus(summary, detail, problem);
    UpdateDataView(true);
}

void MainWindow::setDownloadReport(const DownloadProgressReport& report, bool show)
{
    dataViewGenerator_.setDownloadReport(report, show);
}

void MainWindow::refresh_auto_selector_view()
{
    const auto views = Stats::autoSelectorMonitor->Snapshots();
    QString summary, detail;
    // The main profile's comes first.
    if (views.size() == 1 || (!views.isEmpty() && !views.first().forRule)) {
        summary = views.first().summary();
        detail = views.first().detail();
    } else if (!views.isEmpty()) {
        const auto working = std::ranges::count_if(views, [](const Stats::AutoSelectorView &view) { return view.membersAlive > 0; });
        summary = tr("Routing rules use %n auto selector(s), %1 with a working profile", nullptr, static_cast<int>(views.size())).arg(working);
    }
    dataViewGenerator_.setAutoSelectorStatus(summary, detail);
    ui->actionAuto_Selector->setVisible(!views.isEmpty());
    UpdateDataView();
    if (m_autoSelectorDialog != nullptr) m_autoSelectorDialog->refresh();
}

void MainWindow::updateLogFilterFields() {
    // Validated and compiled here, so the log thread neither compiles it nor warns on every line about an invalid pattern.
    QRegularExpression hide(Configs::dataManager->settingsRepo->log_exclude_regex.join("|"));
    if (hide.isValid()) hide.optimize();
    else hide = QRegularExpression();
    QMutexLocker locker(&logMutex);
    logHidePattern = hide;
}

void MainWindow::applyProfileFilters()
{
    if (!profilesFilterModel) return;
    profilesFilterModel->setFilters(typeFilterString, addressFilterString, nameFilterString, testFilterString);
    refresh_proxy_list_column_size();
}

void MainWindow::refresh_status(const QString &traffic_update) {
    const auto* settings = Configs::dataManager->settingsRepo.get();

    auto refresh_speed_label = [=,this] {
        if (traffic_update_cache == "") {
            ui->label_speed->setText(QObject::tr("Proxy: %1\nDirect: %2").arg("", ""));
        } else {
            ui->label_speed->setText(traffic_update_cache);
        }
    };

    if (!traffic_update.isEmpty()) {
        traffic_update_cache = traffic_update;
        if (traffic_update == "STOP") {
            traffic_update_cache = "";
        } else {
            refresh_speed_label();
            return;
        }
    }

    refresh_speed_label();

    const auto running = runningSnapshot();
    const auto [group_name, runningDetail] = runningContextOf(running.get(), vpnAuth()->exitStateText());

    if (QDateTime::currentSecsSinceEpoch() - last_test_time > 2) {
        QString runningLabelText;
        if (running) {
            runningLabelText = QString("[%1] %2").arg(group_name, running->outbound->DisplayName());
            if (!runningDetail.isEmpty()) {
                runningLabelText += "\n" + runningDetail;
            }
        } else {
            runningLabelText = tr("Not Running");
        }
        stopStatusSpinner();
        ui->label_running->setText(runningLabelText);
    }
    const auto inbound_disabled = settings->disable_mixed_inbound;
    auto display_socks = DisplayAddress(settings->inbound_address, settings->inbound_socks_port);
    QString inbound_tip;
    if (!inbound_disabled && LocalNetwork::LanInboundIsWildcard()) {
        if (const auto lan = LocalNetwork::LanAddress(); !lan.isEmpty()) {
            inbound_tip = tr("Listening on all interfaces (%1)").arg(display_socks);
            display_socks = DisplayAddress(lan, settings->inbound_socks_port);
        }
    }
    ui->label_inbound->setText(tr("Mixed: %1").arg(inbound_disabled ? tr("Disabled") : display_socks));
    ui->label_inbound->setToolTip(inbound_tip);
    syncConnectionSourceColumn();
    ui->checkBox_VPN->setChecked(settings->spmode_vpn);
    ui->checkBox_SystemProxy->setChecked(settings->spmode_system_proxy);
    if (select_mode) {
        stopStatusSpinner();
        ui->label_running->setText(tr("Select") + " *");
        ui->label_running->setToolTip(tr("Double-click or press Enter to pick a profile; Esc to cancel."));
    } else {
        ui->label_running->setToolTip({});
    }

    refresh_window_title();
    refresh_tray_tooltip();
    refresh_startstop_button();
}

void MainWindow::refresh_window_title() {
    QString title = software_name;
    if (const auto version = QStringLiteral(NKR_VERSION); !version.isEmpty()) title += QLatin1Char(' ') + version;
    if (Configs::KnownAdmin().value_or(false)) title += QStringLiteral(" [Admin]");
    setWindowTitle(title);
}

void MainWindow::refresh_tray_tooltip() {
    if (tray == nullptr) return;
    const auto* settings = Configs::dataManager->settingsRepo.get();

    const auto running = runningSnapshot();
    const auto [group_name, runningDetail] = runningContextOf(running.get(), vpnAuth()->exitStateText());
    const QString routeName = Configs::dataManager->routesRepo->GetRouteProfileName(Configs::ActiveRouteId()).value_or(QString());
    const QString activeRouteName = routeName != "Default" ? routeName : "";
    const auto killSwitchState = Sys::KillSwitch::instance()->state();
    const bool killSwitchBlocking = killSwitchState == Sys::KillSwitch::State::Failed && Sys::KillSwitch::instance()->failedForIdentity();

    QStringList tt;
    if (Configs::KnownAdmin().value_or(false)) tt << "[Admin]";
    if (select_mode) tt << "[" + tr("Select") + "]";
    if (!title_error.isEmpty()) tt << "[" + title_error + "]";
    if (settings->spmode_vpn && !settings->spmode_system_proxy) tt << "[Tun]";
    if (!settings->spmode_vpn && settings->spmode_system_proxy) tt << "[" + tr("System proxy") + "]";
    if (settings->spmode_vpn && settings->spmode_system_proxy) tt << "[Tun+" + tr("System proxy") + "]";
    if (settings->kill_switch && killSwitchState == Sys::KillSwitch::State::Armed) tt << "[" + tr("Kill switch") + "]";
    if (settings->kill_switch && killSwitchState == Sys::KillSwitch::State::Failed) {
        tt << "[" + (killSwitchBlocking ? tr("Kill switch is blocking traffic") : tr("Kill switch: not active")) + "]";
    }
    tt << software_name;
    if (!activeRouteName.isEmpty()) {
        tt << "[" + activeRouteName + "]";
    }
    if (running != nullptr) {
        tt << running->outbound->DisplayTypeAndName() + "@" + group_name;
        if (!runningDetail.isEmpty()) {
            tt << runningDetail;
        }
    }
    tray->setToolTip(tt.join("\n"));
}

void MainWindow::refresh_startstop_button() {
    auto *btn = ui->toolButton_startstop;
    if (btn == nullptr) return;

    const auto &settings = Configs::dataManager->settingsRepo;
    const auto running = runningSnapshot();
    const auto connState = connection()->connectionState();
    const bool connecting = connState == ConnectionState::Connecting;
    const bool disconnecting = connState == ConnectionState::Stopping;

    auto mode = StartStopButton::Mode::Off;
    if (running != nullptr) {
        if (settings->spmode_vpn) mode = StartStopButton::Mode::Tun;
        else if (settings->spmode_system_proxy) mode = StartStopButton::Mode::SystemProxy;
        else mode = StartStopButton::Mode::Core;
    }
    btn->setMode(mode);

    const bool stopHeld = connecting && connection()->stopPending();
    ui->profilesTableView->motion()->sync(Engine::Lifecycle::ResumeTargetId(), connecting && !stopHeld);
    StartStopButton::State state;
    if (connecting && !stopHeld) state = StartStopButton::State::Connecting;
    else if (connecting || disconnecting) state = StartStopButton::State::Disconnecting;
    else if (running != nullptr) state = StartStopButton::State::Running;
    else if (get_profile_to_start() >= 0) state = StartStopButton::State::Idle;
    else state = StartStopButton::State::Disabled;
    btn->setState(state);

    auto lock = StartStopButton::Lock::Hidden;
    if (settings->kill_switch) {
        switch (Sys::KillSwitch::instance()->state()) {
            case Sys::KillSwitch::State::Disabled: break;
            case Sys::KillSwitch::State::Arming: lock = StartStopButton::Lock::Pending; break;
            case Sys::KillSwitch::State::Armed:
                lock = running != nullptr && settings->spmode_vpn ? StartStopButton::Lock::Passing : StartStopButton::Lock::Blocking;
                break;
            case Sys::KillSwitch::State::Failed: lock = StartStopButton::Lock::Fault; break;
        }
    }
    btn->setLock(lock);

    if (trayConnectAction != nullptr) {
        if (connecting && !stopHeld) {
            trayConnectAction->setText(tr("Connecting"));
        } else if (connecting || disconnecting) {
            trayConnectAction->setText(tr("Disconnecting"));
        } else {
            trayConnectAction->setText(running != nullptr ? tr("Disconnect") : tr("Connect"));
        }
        trayConnectAction->setEnabled(!connecting && !disconnecting &&
                                      (running != nullptr || get_profile_to_start() >= 0));
        refreshTrayMenu();
    }

    // Here rather than in refresh_status(): the connecting/disconnecting flags only ever refresh this button.
    auto iconStatus = Icon::TrayIconStatus::None;
    if (connecting || disconnecting) iconStatus = Icon::TrayIconStatus::Connecting;
    else if (mode == StartStopButton::Mode::Tun) iconStatus = Icon::TrayIconStatus::Vpn;
    else if (mode == StartStopButton::Mode::SystemProxy) iconStatus = Icon::TrayIconStatus::SystemProxy;
    else if (mode == StartStopButton::Mode::Core) iconStatus = Icon::TrayIconStatus::Running;
    if (iconStatus != icon_status) {
        QApplication::setWindowIcon(GetTaskbarIcon(iconStatus));
        if (tray != nullptr) tray->setIcon(Icon::GetTrayIcon(iconStatus));
        icon_status = iconStatus;
    }
}

void MainWindow::refresh_action_states() {
    qsizetype selectedRows = 0;
    if (const auto *selection = ui->profilesTableView->selectionModel()) {
        // The view selects whole rows and the ranges never overlap, so their heights add up to the row count.
        for (const auto &range : selection->selection()) {
            selectedRows += range.height();
            if (selectedRows > 1) break;
        }
    }
    const bool anySelected = selectedRows > 0;
    ui->actionSpeedtest_Selected->setEnabled(anySelected);
    ui->actionUrl_Test_Selected->setEnabled(anySelected);
    ui->actionTcping_Selected->setEnabled(anySelected);
    ui->menu_resolve_selected->setEnabled(anySelected);
    ui->actionResolve_Selected_Out_IP->setEnabled(anySelected);
    ui->actionService_Check_Selected->setEnabled(anySelected);
    ui->actionCompound_Test_Selected->setEnabled(anySelected);
    ui->menu_find_warp_endpoint->setEnabled(selectedRows == 1 && warpFinderTarget() != nullptr);

    const bool running = runningSnapshot() != nullptr;
    ui->actionSpeedtest_Current->setEnabled(running);
    ui->actionUpdate_Rule_Sets->setEnabled(running);
    ui->actionGo_to_Running_Profile->setEnabled(running);
}

void MainWindow::set_traffic_lines(const QList<Stats::TrafficLine> &lines) {
    m_trafficLines = lines;
    if (trafficChart == nullptr) return;
    const bool extras = Configs::dataManager->settingsRepo->traffic_graph_extras;
    m_trafficFolded = false;
    QList<LiveChartRow> rows;
    int nextSlot = 1;
    for (const auto &line : lines) {
        LiveChartRow row;
        row.key = line.key;
        switch (line.kind) {
            case Stats::TrafficLineKind::Proxy:
                row.label = tr("Proxy");
                row.paletteSlot = 0;
                row.wash = true;
                break;
            case Stats::TrafficLineKind::Route:
            case Stats::TrafficLineKind::Aux:
            case Stats::TrafficLineKind::Other:
                if (!extras) {
                    m_trafficFolded = true;
                    continue;
                }
                row.label = line.name;
                if (line.kind == Stats::TrafficLineKind::Route) row.kind = tr("route");
                else if (line.kind == Stats::TrafficLineKind::Aux) row.kind = tr("aux");
                row.paletteSlot = std::min(nextSlot++, 4);
                row.minor = true;
                break;
            case Stats::TrafficLineKind::Direct:
                row.label = tr("Direct");
                row.paletteSlot = -1;
                break;
        }
        rows << row;
    }
    trafficChart->setRows(rows);
}

void MainWindow::add_traffic_point(qint64 monoMs, bool coreRunning, const QVector<double> &values,
                                   double proxyDown, double proxyUp, double directDown, double directUp) {
    if (trafficChart == nullptr) return;
    if (coreRunning && values.size() != m_trafficLines.size() * 2) return;
    if (!coreRunning || !m_trafficFolded) {
        trafficChart->addPoint(monoMs, coreRunning, values);
        return;
    }
    QVector<double> folded(4, std::numeric_limits<double>::quiet_NaN());
    for (qsizetype line = 0; line < m_trafficLines.size(); ++line) {
        const int at = m_trafficLines[line].kind == Stats::TrafficLineKind::Direct ? 2 : 0;
        for (int k = 0; k < 2; ++k) {
            const double v = values[line * 2 + k];
            if (std::isnan(v)) continue;
            double &sum = folded[at + k];
            sum = std::isnan(sum) ? v : sum + v;
        }
    }
    trafficChart->addPoint(monoMs, true, folded);
}

void MainWindow::refresh_traffic_graph_settings() {
    const auto &settings = Configs::dataManager->settingsRepo;
    if (m_trafficStatsChartAction != nullptr) m_trafficStatsChartAction->setVisible(!settings->disable_traffic_aggregation);
}

void MainWindow::refresh_proxy_list_column_size() {
    if (m_columnRefitQueued) return;
    m_columnRefitQueued = true;
    QTimer::singleShot(0, ui->profilesTableView, [this]() {
        // Cleared first: the scrollbar-policy and section changes below can ask for another pass.
        m_columnRefitQueued = false;
        const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        if (!group || m_adjustingColumns) return;
        // sizeHintForColumn measures every row of a hidden table.
        if (!ui->profilesTableView->isVisible() || isMinimized()) {
            m_columnRefitPending = true;
            return;
        }
        m_columnRefitPending = false;
        auto *hHeader = static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader());
        m_adjustingColumns = true;
        QScrollBar *vBar = ui->profilesTableView->verticalScrollBar();
        const bool vBarBlocked = vBar->blockSignals(true);
        // Header signals stay live: QTableView repaints its cells from sectionResized.
        constexpr int columnCount = ProfilesTableModel::ColumnCount;
        for (int column = 0; column < columnCount; ++column) {
            ui->profilesTableView->setColumnHidden(column, !(group->visible_columns & (1 << column)));
        }
        if (!group->column_width.isEmpty() && group->column_width.size() != columnCount) {
            group->column_width.clear();
        }
        if (group->column_width.isEmpty()) {
            // Widths are set, never left to Stretch or ResizeToContents: those resize later, outside m_adjustingColumns.
            ui->profilesTableView->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            std::array<int, columnCount> widths{};
            int pinnedWidth = 0;
            const auto *measured = static_cast<const QAbstractItemView *>(ui->profilesTableView);
            // sizeHintForColumn only measures on-screen rows, so pin these or they jitter while scrolling.
            for (int col : {ProfilesTableModel::ColType, ProfilesTableModel::ColLatency, ProfilesTableModel::ColExitIP,
                            ProfilesTableModel::ColSpeed, ProfilesTableModel::ColTraffic}) {
                if (hHeader->isSectionHidden(col)) continue;
                const int content = qMax(measured->sizeHintForColumn(col), hHeader->sectionSizeHint(col));
                widths[col] = qBound(hHeader->minimumSectionSize(), qMax(content, group->calculated_column_width.value(col)),
                                     hHeader->maximumSectionSize());
                pinnedWidth += widths[col];
            }
            // Qt's Stretch split, remainder pixels first in visual order; Stretch alone keeps stale widths when the pins overflow.
            QList<int> stretched;
            for (int visual = 0; visual < columnCount; ++visual) {
                const int col = hHeader->logicalIndex(visual);
                if ((col == ProfilesTableModel::ColAddress || col == ProfilesTableModel::ColName) && !hHeader->isSectionHidden(col)) {
                    stretched << col;
                }
            }
            if (const int count = static_cast<int>(stretched.size()); count > 0) {
                const int room = qMax(0, hHeader->viewport()->width() - pinnedWidth);
                int remainder = room % count;
                for (const int col : stretched) widths[col] = qMax(room / count, hHeader->minimumSectionSize()) + (remainder-- > 0 ? 1 : 0);
            }
            group->clearCalculatedColumnWidth();
            for (int i = 0; i < columnCount; i++) {
                if (widths[i] > 0) hHeader->resizeSection(i, widths[i]);
                group->calculated_column_width << widths[i];
            }
        } else {
            group->clearCalculatedColumnWidth();
            for (int i = 0; i < columnCount; i++) {
                hHeader->setSectionResizeMode(i, QHeaderView::Interactive);
                if (hHeader->isSectionHidden(i)) continue;
                const int width = group->column_width.at(i);
                if (width > 0) hHeader->resizeSection(i, width);
                else ui->profilesTableView->resizeColumnToContents(i);
            }
            ui->profilesTableView->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        }
        hHeader->adjustPositions();
        vBar->blockSignals(vBarBlocked);
        m_adjustingColumns = false;
    });
}

void MainWindow::editProfileColumnOrder() {
    auto *header = static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader());
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Reorder columns"));
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(tr("Drag the columns into the order you want."), &dialog));
    auto *list = new QListWidget(&dialog);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    layout->addWidget(list);
    const auto fill = [this, list](const QList<int> &order) {
        list->clear();
        for (const int column : order) {
            auto *item = new QListWidgetItem(profilesTableModel->headerData(column, Qt::Horizontal).toString(), list);
            item->setData(Qt::UserRole, column);
        }
    };
    QList<int> order;
    for (int visual = 0; visual < header->count(); ++visual) order << header->logicalIndex(visual);
    fill(order);
    const auto listedOrder = [list] {
        QList<int> listed;
        for (int row = 0; row < list->count(); ++row) listed << list->item(row)->data(Qt::UserRole).toInt();
        return listed;
    };
    QList<int> defaults;
    for (int column = 0; column < header->count(); ++column) defaults << column;
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *restoreDefault = buttons->addButton(tr("Restore default order"), QDialogButtonBox::ResetRole);
    const auto updateRestore = [restoreDefault, listedOrder, defaults] { restoreDefault->setEnabled(listedOrder() != defaults); };
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(restoreDefault, &QPushButton::clicked, &dialog, [fill, defaults] { fill(defaults); });
    // A drop that QListWidget cannot move falls back to remove + insert.
    connect(list->model(), &QAbstractItemModel::rowsMoved, &dialog, updateRestore);
    connect(list->model(), &QAbstractItemModel::rowsInserted, &dialog, updateRestore);
    updateRestore();
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    header->setColumnOrder(listedOrder());
}

void MainWindow::refresh_proxy_list(const QList<int>& ids, bool mayNeedReset, RefreshAnchor anchor) {
    if (mayNeedReset && !Configs::dataManager->settingsRepo->refreshing_group) saveProfileFocusState();
    refresh_proxy_list_impl(ids, mayNeedReset);
    if (mayNeedReset) restoreProfileFocusState(anchor);
}

void MainWindow::refresh_proxy_list_impl(const QList<int>& ids, bool mayNeedReset) {
    const auto currentGroup = Configs::dataManager->groupsRepo->CurrentGroup();
    if (currentGroup == nullptr)
    {
        MW_show_log("Could not find current group!");
        return;
    }
    refresh_proxy_list_impl_refresh_data(ids, mayNeedReset);
    refresh_sort_indicator();
    if (ids.isEmpty() || profileRowsNeedRefit(ids)) refresh_proxy_list_column_size();
}

bool MainWindow::profileRowsNeedRefit(const QList<int> &ids) const {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    auto *view = ui->profilesTableView;
    if (group == nullptr || !view->isVisible() || isMinimized()) return true;
    const auto *header = view->horizontalHeader();
    constexpr std::array pinned{ProfilesTableModel::ColType, ProfilesTableModel::ColLatency, ProfilesTableModel::ColExitIP,
                                ProfilesTableModel::ColSpeed, ProfilesTableModel::ColTraffic};
    const bool autoWidths = group->column_width.isEmpty();
    // A zeroed pin (Reset traffic, a Type setting) shrinks its column even when the changed rows are off screen.
    if (autoWidths && std::ranges::any_of(pinned, [&](int col) {
            return !header->isSectionHidden(col) && group->calculated_column_width.value(col) <= 0;
        })) {
        return true;
    }
    const int first = view->rowAt(0);
    if (first < 0) return false;
    int last = view->rowAt(view->viewport()->height() - 1);
    if (last < 0) last = profilesFilterModel->rowCount() - 1;
    const int grid = view->showGrid() ? 1 : 0;
    for (const int id : ids) {
        const int row = profilesFilterModel->toProxyRow(profilesTableModel->indexOfProfile(id));
        if (row < first || row > last) continue;
        if (!autoWidths) return true;
        // Pinned widths only grow, so only a cell wider than its column changes the fit.
        for (const int col : pinned) {
            if (header->isSectionHidden(col)) continue;
            if (view->sizeHintForIndex(profilesFilterModel->index(row, col)).width() + grid > header->sectionSize(col)) return true;
        }
    }
    return false;
}

void MainWindow::refresh_sort_indicator() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    const int column = group == nullptr ? -1 : ProfilesTableModel::columnOfSort(*group);
    auto *header = static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader());
    if (header->setSortSection(column, group != nullptr && group->sort.descending)) refresh_proxy_list_column_size();
}

void MainWindow::sortCurrentGroup(GroupSortAction action) {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;
    group->SetSort(action);
    Configs::dataManager->groupsRepo->Save(group);
    refresh_sort_indicator();
    Configs::ResortLater(group->id);
}

void MainWindow::restoreOriginalOrder() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;
    group->RestoreOriginalOrder();
    Configs::dataManager->groupsRepo->Save(group);
    refresh_proxy_list({}, true);
}

void MainWindow::refresh_proxy_list_impl_refresh_data(const QList<int>& ids, bool mayNeedReset) {
    const auto currentGroup = Configs::dataManager->groupsRepo->CurrentGroup();
    if (currentGroup == nullptr) return;
    if (!ids.isEmpty()) {
        for (auto id:ids) profilesTableModel->refreshProfileId(id);
    } else {
        profilesTableModel->refreshTable(currentGroup->DisplayedProfiles(), currentGroup->PinnedCount(), mayNeedReset);
    }
}

void MainWindow::url_test_current() {
    last_test_time = QDateTime::currentSecsSinceEpoch();
    ui->label_running->setText(tr("Testing"));
    {
        // Just after the text; QLabel aligns plain text by the text's own direction, not the layout's.
        auto *label = ui->label_running;
        const QRect text = label->contentsRect().adjusted(label->margin(), label->margin(), -label->margin(), -label->margin());
        const QFontMetrics metrics(label->font());
        const QSize size = m_statusSpinner->sizeHint();
        const int lead = metrics.horizontalAdvance(label->text()) + metrics.horizontalAdvance(QLatin1Char(' '));
        const int x = label->text().isRightToLeft() ? text.right() + 1 - lead - size.width() : text.left() + lead;
        m_statusSpinner->setGeometry(QRect(QPoint(x, text.top() + (text.height() - size.height()) / 2), size));
        m_statusSpinner->start();
    }

    runOnNewThread([=,this] {
        libcore::TestReq req;
        req.test_current = true;
        req.url = Configs::dataManager->settingsRepo->test_latency_url.toStdString();
        req.check_stall = Configs::dataManager->settingsRepo->url_test_check_stall;

        bool rpcOK;
        // The channel's default 30 s, and up to 15 s more for the stall check.
        auto result = API::defaultClient->Test(&rpcOK, req, nullptr, req.check_stall.value() ? 45000 : 0);
        if (!rpcOK || result.results.empty()) {
            runOnUiThread([this] { stopStatusSpinner(); });
            return;
        }

        auto latency = result.results[0].latency_ms.value();
        const bool inconclusive = result.results[0].inconclusive.value();
        const bool stalled = result.results[0].stalled.value();
        last_test_time = QDateTime::currentSecsSinceEpoch();
        // Blocking RPC, so it has to resolve here rather than on the UI thread.
        const auto vpnText = latency <= 0 ? Stats::LiveVpnStateText() : QString();

        runOnUiThread([=,this] {
            stopStatusSpinner();
            if (!result.results[0].error.value().empty()) {
                MW_show_log(QString("URL test error: %1").arg(QString::fromStdString(result.results[0].error.value())));
            }
            if (latency <= 0) {
                const auto failed = inconclusive ? tr("Unknown") : tr("Unavailable");
                ui->label_running->setText(tr("Test Result") + ": " + (vpnText.isEmpty() ? failed : vpnText));
            } else if (stalled) {
                ui->label_running->setText(tr("Test Result") + ": " + tr("Stalls"));
            } else if (latency > 0) {
                ui->label_running->setText(tr("Test Result") + ": " + QString("%1 ms").arg(latency));
            }
        });
    });
}

void MainWindow::stopStatusSpinner() {
    if (m_statusSpinner != nullptr) m_statusSpinner->stop();
}
