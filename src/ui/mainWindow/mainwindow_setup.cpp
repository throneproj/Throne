#include <QPushButton>
#include "include/ui/mainwindow.h"
#include "include/ui/utils/ShellColors.h"
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QListWidget>
#include <QLabel>
#include <QDialog>

#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/engine/EngineHost.h"
#include "include/engine/app/ExitController.h"
#include "include/api/RPC.h"
#include "include/api/remote/Router.hpp"
#include "include/api/remote/Server.hpp"
#include "include/engine/autoselector/AutoSelectorController.h"
#include "include/engine/tests/TestRunner.h"

#include <QMenu>
#include <array>

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/configs/sub/RouteUpdater.hpp"
#include "include/engine/EditLocks.h"
#include "include/engine/EngineEvents.h"
#include "include/engine/Lifecycle.h"
#include "include/engine/ThreadCheck.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/services/AssetUpdates.h"
#include "include/engine/services/GroupService.h"
#include "include/engine/services/SettingsService.h"
#include "include/engine/services/StatsService.h"
#include "include/engine/supervisor/CoreSupervisor.h"
#include "include/engine/vpn/VpnAuthController.h"
#include "include/global/PeriodicRunner.hpp"
#include "include/global/Logger.hpp"
#include "include/scanner/IpListUpdater.h"
#include "include/scanner/ScanManager.h"
#include "include/ui/stats/dialog_auto_selector.h"
#include "include/sys/KillSwitch.hpp"
#include "include/sys/AutoRun.hpp"
#include "include/sys/UrlScheme.hpp"

#include "include/ui/app/dialog_about.h"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/setting/Icon.hpp"
#include "include/ui/setting/dialog_compound_test.h"
#include "include/ui/stats/dialog_traffic_stats.h"
#include "include/ui/stats/RuntimeStatsWidget.h"
#include "include/ui/widget/LiveChart.h"
#include "include/ui/widget/StartStopButton.hpp"

#include "include/configs/generate.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"
#include "include/database/SettingsSchema.h"
#include "include/global/Common.h"

#include "include/ui/utils/ProfilesTableFilterHeader.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/PaneMask.h"
#include "include/ui/utils/ThemedIcon.hpp"

#include "include/ui/group/dialog_edit_group.h"
#include "include/ui/utils/NativeFileDialog.h"

#ifdef Q_OS_LINUX
#include <QDBusInterface>
#include <QDBusReply>
#endif

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QDesktopServices>
#include <QTimer>
#include <QMessageBox>
#include <QDir>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QStyleHints>
#endif
#include <QFileDialog>
#include <QToolButton>
#include <QTextBrowser>
#include <include/global/HTTPRequestHelper.hpp>
#include "include/global/DeviceDetailsHelper.hpp"

MainWindow *UI_InitMainWindow() {
    auto *window = new MainWindow;
    mainwindow = window;
    return window;
}

static bool themeUsesDarkLog(const QString &theme) {
    const auto lower = theme.toLower();
    if (lower.contains("vista") || lower.contains("flatgray") || lower.contains("lightblue") || lower.contains("softpink")) {
        return false;
    }
    if (lower.contains("qdarkstyle") || lower.contains("blacksoft") || lower.contains("shadowrocket")) {
        return true;
    }
    return isDarkMode();
}

namespace {
    // The subscription change report as a dialog: counts on top, then the profiles grouped by what happened to them.
    // The body is the log text the updater builds, so the lines are read back by their [+] [~] [-] [=] markers.
    void showSubscriptionChange(const QString &title, const QString &body) {
        QDialog dialog(GetMessageBoxParent());
        dialog.setWindowTitle(title);
        dialog.resize(520, 480);
        const auto sc = ShellColors::from(qApp->palette());

        struct Kind {
            QChar marker;
            QString label;
            QColor color;
            QStringList names;
        };
        QList<Kind> kinds{
            {QLatin1Char('+'), QObject::tr("Added"), QColor(0x30, 0xD1, 0x58), {}},
            {QLatin1Char('~'), QObject::tr("Updated"), QColor(0x0A, 0x84, 0xFF), {}},
            {QLatin1Char('-'), QObject::tr("Deleted"), QColor(0xFF, 0x45, 0x3A), {}},
            {QLatin1Char('='), QObject::tr("Kept"), QColor(0xFF, 0x9F, 0x0A), {}},
        };

        // Everything from the "Problems:" line on is the import report, shown apart.
        const QString problemsLabel = QCoreApplication::translate("Validation", "Problems:");
        QString changes = body, problems;
        if (const auto at = body.indexOf(problemsLabel); at >= 0) {
            changes = body.left(at);
            problems = body.mid(at + problemsLabel.size()).trimmed();
        }
        QStringList notes;
        for (const auto &raw : changes.split(QLatin1Char('\n'))) {
            const auto line = raw.trimmed();
            if (line.isEmpty()) continue;
            bool matched = false;
            if (line.size() >= 3 && line.at(0) == QLatin1Char('[') && line.at(2) == QLatin1Char(']')) {
                for (auto &kind : kinds) {
                    if (line.at(1) == kind.marker) {
                        kind.names << line.mid(3).trimmed();
                        matched = true;
                        break;
                    }
                }
            }
            // Section headings ("Added 3 profiles:") are replaced by the counts; anything else is a note.
            if (!matched && !line.endsWith(QLatin1Char(':')) && line != QObject::tr("Nothing")) notes << line;
        }

        auto *root = new QVBoxLayout(&dialog);
        root->setContentsMargins(18, 16, 18, 14);
        root->setSpacing(10);
        auto *heading = new QLabel(title, &dialog);
        heading->setObjectName(QStringLiteral("pageTitle"));
        heading->setWordWrap(true);
        root->addWidget(heading);

        auto *chips = new QHBoxLayout;
        chips->setSpacing(8);
        bool any = false;
        for (const auto &kind : std::as_const(kinds)) {
            if (kind.names.isEmpty()) continue;
            any = true;
            auto *chip = new QLabel(QStringLiteral("%1 %2").arg(kind.names.size()).arg(kind.label), &dialog);
            chip->setStyleSheet(QStringLiteral("QLabel{background:%1;color:%2;border-radius:10px;padding:3px 12px;font-weight:600;}")
                                    .arg(ShellColors::mix(sc.window, kind.color, 0.22).name(), kind.color.name()));
            chips->addWidget(chip);
        }
        chips->addStretch(1);
        if (any) root->addLayout(chips);

        auto *list = new QListWidget(&dialog);
        list->setSelectionMode(QAbstractItemView::NoSelection);
        list->setFocusPolicy(Qt::NoFocus);
        list->setFrameShape(QFrame::NoFrame);
        list->setAlternatingRowColors(false);
        list->setWordWrap(false);
        list->setTextElideMode(Qt::ElideRight);
        list->setStyleSheet(QStringLiteral("QListWidget{background:%1;border:1px solid %2;border-radius:10px;padding:4px;}"
                                           "QListWidget::item{padding:5px 8px;border:none;}")
                                .arg(sc.surface.name(), sc.border.name()));
        for (const auto &kind : std::as_const(kinds)) {
            if (kind.names.isEmpty()) continue;
            auto *section = new QListWidgetItem(kind.label.toUpper(), list);
            section->setFlags(Qt::NoItemFlags);
            section->setForeground(kind.color);
            QFont bold = list->font();
            bold.setBold(true);
            bold.setPointSizeF(bold.pointSizeF() * 0.85);
            section->setFont(bold);
            for (const auto &name : kind.names) {
                auto *item = new QListWidgetItem(QStringLiteral("%1  %2").arg(kind.marker, name), list);
                item->setFlags(Qt::ItemIsEnabled);
                item->setToolTip(name);
            }
        }
        if (!any) {
            auto *empty = new QLabel(QObject::tr("No changes"), &dialog);
            empty->setAlignment(Qt::AlignCenter);
            empty->setStyleSheet(QStringLiteral("color:%1;padding:28px;").arg(sc.muted.name()));
            root->addWidget(empty, 1);
            // Deleted at once: it is a child of the dialog, so left alone it would show as a stray box in the corner.
            delete list;
        } else {
            root->addWidget(list, 1);
        }

        for (const auto &note : std::as_const(notes)) {
            auto *label = new QLabel(note, &dialog);
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
            label->setStyleSheet(QStringLiteral("color:%1;").arg(sc.muted.name()));
            root->addWidget(label);
        }
        if (!problems.isEmpty()) {
            auto *warn = new QLabel(QObject::tr("Problems"), &dialog);
            warn->setStyleSheet(QStringLiteral("color:#FF9F0A;font-weight:600;"));
            root->addWidget(warn);
            auto *text = new QPlainTextEdit(problems, &dialog);
            text->setReadOnly(true);
            text->setMaximumHeight(110);
            root->addWidget(text);
        }

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, &dialog);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        root->addWidget(buttons);
        dialog.exec();
    }
}

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent), ui(new Ui::MainWindow) {
    mainwindow = this;
    auto *host = Engine::host();
    connect(host->stats(), &Engine::StatsService::trafficLinesChanged, this, &MainWindow::set_traffic_lines);
    connect(host->stats(), &Engine::StatsService::trafficSampled, this, [this](const Stats::TrafficSample &s) {
        // An idle tick carries no status, and refresh_status("") would redo the whole status bar every second.
        if (s.coreRunning) refresh_status(s.status);
        add_traffic_point(s.monoMs, s.coreRunning, s.values, s.proxyDown, s.proxyUp, s.directDown, s.directUp);
        if (!s.creditedIds.isEmpty()) refresh_proxy_list(s.creditedIds);
    });
    connect(host->stats(), &Engine::StatsService::trafficStopped, this, [this] { refresh_status("STOP"); });
    connect(host->stats(), &Engine::StatsService::connectionsUpdated, this, &MainWindow::UpdateConnectionList);
    connect(host->stats(), &Engine::StatsService::profileRowsChanged, this, [this](const QList<int> &ids) { refresh_proxy_list(ids); });
    connect(host->connection(), &Engine::ConnectionManager::statusChanged, this, [this] { refresh_status(); });
    connect(host->connection(), &Engine::ConnectionManager::statusChanged, this, &MainWindow::refresh_action_states);
    connect(host->connection(), &Engine::ConnectionManager::busyChanged, this, &MainWindow::refresh_startstop_button);
    connect(host->connection(), &Engine::ConnectionManager::profileRowsChanged, this, [this](const QList<int> &ids) { refresh_proxy_list(ids); });
    connect(host->connection(), &Engine::ConnectionManager::restartReasonsChanged, this, &MainWindow::showRestartReasons);
    connect(host->vpnAuth(), &Engine::VpnAuthController::endpointStatusChanged, this, &MainWindow::showVpnEndpointStatus);
    connect(host->vpnAuth(), &Engine::VpnAuthController::exitStateChanged, this, [this] { refresh_status(); });
    connect(host, &Engine::EngineHost::statusChanged, this, [this] { refresh_status(); });
    connect(host, &Engine::EngineHost::testResultsCleared, this, [this](const QList<int> &groupIds) {
        for (const int gid : groupIds) {
            if (auto group = Configs::dataManager->groupsRepo->GetGroup(gid)) group->clearCalculatedColumnWidth();
        }
        refresh_proxy_list();
    });
    connect(host->exitController(), &Engine::ExitController::sessionPersisting, this, [this] {
        RegisterHiddenMenuShortcuts(true);
        RegisterHotkey(true);
        saveWindowState();
        saveColumnWidths();
    });
    connect(host->exitController(), &Engine::ExitController::coreShutDown, this, [this] {
        HideWindow(this);
        tray->hide();
    });
    setAcceptDrops(true);
    SetDialogMessageSink([=,this](MwMessage cmd, const QStringList &args) {
        runOnUiThread([=,this]
        {
            dialog_message_impl(cmd, args);
        });
    });
    MW_handle_deeplink = [=,this](const QString &url) {
        runOnUiThread([=,this]
        {
            handle_deeplink_impl(url);
        });
    };
    MW_import_files = [=,this](const QStringList &paths) {
        runOnUiThread([=,this]
        {
            importFromFiles(paths);
        });
    };

    // Menu mirrors of settings that the API can change as well.
    const auto syncSettingsMirrors = [this] {
        const auto &settings = Configs::dataManager->settingsRepo;
        const QSignalBlocker rememberBlocker(ui->actionRemember_last_proxy);
        const QSignalBlocker lanBlocker(ui->actionAllow_LAN);
        ui->actionRemember_last_proxy->setChecked(settings->remember_enable);
        ui->actionAllow_LAN->setChecked(QStringList{"::", "0.0.0.0"}.contains(settings->inbound_address));
    };

    // AutoConnection, like the old runOnUiThread hop: direct for emits on the main thread, queued from workers.
    auto *engineEvents = Engine::EngineEvents::instance();
    connect(engineEvents, &Engine::EngineEvents::subscriptionNewGroup, this, [this](int gid) {
        refresh_groups();
        // Focused on creation, not when the download ends: by then the user may have moved to another tab.
        if (Configs::dataManager->groupsRepo->GetGroupsTabOrder().contains(gid)) ui->tabWidget->setCurrentIndex(groupId2TabIndex(gid));
    });
    connect(engineEvents, &Engine::EngineEvents::subscriptionFinished, this, [this](int, bool) { refresh_proxy_list({}, true); });
    connect(engineEvents, &Engine::EngineEvents::subscriptionDiff, this, [](const QString &title, const QString &body) {
        showSubscriptionChange(title, body);
    });
    connect(engineEvents, &Engine::EngineEvents::groupOrderChanged, this, [this](const QList<int> &groupIds) {
        if (groupIds.contains(Configs::dataManager->settingsRepo->current_group)) refresh_proxy_list({}, true);
    });
    connect(engineEvents, &Engine::EngineEvents::groupsChanged, this, [this] {
        refresh_groups();
        profilesTableModel->invalidateAddresses();
    });
    connect(engineEvents, &Engine::EngineEvents::profilesRemoved, this, [this](const QList<int> &) {
        refresh_proxy_list({}, true, RefreshAnchor::Removal);
    });
    connect(engineEvents, &Engine::EngineEvents::profilesChanged, this, [this](const QList<int> &) { refresh_proxy_list({}, true); });
    // The title and tray tooltip name the routing profile in effect.
    connect(engineEvents, &Engine::EngineEvents::routesChanged, this, [this] { refresh_status(); });
    connect(engineEvents, &Engine::EngineEvents::settingsChanged, this, [this, syncSettingsMirrors](const QStringList &keys) {
        applySettingsUi(Configs::SettingsSchema::EffectsOf(keys));
        refresh_status();
        syncSettingsMirrors();
    });

    AutoRun_FixTaskIfNeeded();
    AutoRun_MigrateIfNeeded();

    UrlScheme_RegisterIfNeeded();

    bool isNum;
    Configs::dataManager->settingsRepo->theme.toInt(&isNum);
    if (isNum) {
        Configs::dataManager->settingsRepo->theme = "Shadowrocket";
    }
    themeManager()->ApplyTheme(Configs::dataManager->settingsRepo->theme);
    ui->setupUi(this);
    refresh_window_title();

    ui->stats_widget->setAutoFillBackground(false);
    for (auto *tabs : {ui->tabWidget, ui->stats_widget}) {
        auto *stack = tabs->findChild<QStackedWidget *>(QString(), Qt::FindDirectChildrenOnly);
        if (!stack) continue;
        auto *mask = new PaneMask(stack, themeManager()->paneCornerRadius());
        connect(themeManager(), &ThemeManager::themeChanged, mask, [mask] {
            mask->setRadius(themeManager()->paneCornerRadius());
        });
    }

    setupCommandPalette();
    setActionsData();
    loadShortcuts();

    if (!Configs::dataManager->settingsRepo->mainWindowGeometry.isEmpty()) {
        auto geo = DecodeB64IfValid(Configs::dataManager->settingsRepo->mainWindowGeometry);
        this->restoreGeometry(geo);
    }

    ui->splitter->restoreState(DecodeB64IfValid(Configs::dataManager->settingsRepo->splitter_state));
    setLogHighlighter(themeUsesDarkLog(Configs::dataManager->settingsRepo->theme));
    setupLogView();
    setupThemedIcons();
    updateLogFilterFields();
    runOnThread([=, this] {
        log_process_loop();
    }, LogThread);

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [=,this](const Qt::ColorScheme& scheme) {
        setLogHighlighter(scheme == Qt::ColorScheme::Dark);
        // The shown theme, not the stored one: an open settings window may be previewing another.
        themeManager()->ApplyTheme(themeManager()->current_theme, true);
    });
#endif
    connect(themeManager(), &ThemeManager::themeChanged, this, [=,this](const QString& theme){
        setLogHighlighter(themeUsesDarkLog(theme));
        applyLogBrowserFont();
        scheduleProxyListRefresh();
    });
    SetUserLogSink([=,this](const QString &log) {
        append_log(log);
        Logging::WriteUserLog(log);
    });
    Configs_network::NetworkRequestHelper::SetDownloadProgressSink([this](const DownloadProgressReport &report, bool show) {
        setDownloadReport(report, show);
        // Progress updates are throttled; the final one must land.
        UpdateDataView(!show);
    });

    if (!Configs::dataManager->settingsRepo->font.isEmpty()) {
        auto font = qApp->font();
        font.setFamily(Configs::dataManager->settingsRepo->font);
        qApp->setFont(font);
    }
    if (Configs::dataManager->settingsRepo->font_size != 0) {
        auto font = qApp->font();
        font.setPointSize(Configs::dataManager->settingsRepo->font_size);
        qApp->setFont(font);
    }

    parallelCoreCallPool->setMaxThreadCount(10);
    ui->menu_start->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    connect(ui->menu_start, &QAction::triggered, this, [=,this]() { profile_start(); });
    connect(ui->menu_stop, &QAction::triggered, this, [=,this]() { profile_stop(false, false, true); });
    connect(ui->toolButton_startstop, &QAbstractButton::clicked, this, [=,this]() {
        // During Connecting the stop waits for the start, which a first start has not made running yet.
        const bool stops = runningSnapshot() != nullptr || connection()->connectionState() == ConnectionState::Connecting;
        if (stops) profile_stop(false, false, true);
        else profile_start();
    });
    ui->toolButton_startstop->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->toolButton_startstop, &QWidget::customContextMenuRequested, this, [this] { show_startstop_menu(); });
    connect(ui->tabWidget->tabBar(), &QTabBar::tabMoved, this, [=,this](int from, int to) {
        QList<int> tabOrder;
        for (int i = 0; i < ui->tabWidget->tabBar()->count(); i++) {
            tabOrder += ui->tabWidget->tabBar()->tabData(i).toInt();
        }
        Configs::dataManager->groupsRepo->SetGroupsTabOrder(tabOrder);
        on_tabWidget_currentChanged(ui->tabWidget->tabBar()->currentIndex());
    });
    // Carries profile names and the exit lookup service's answer; as AutoText a tag on the first line renders it all as HTML.
    ui->label_running->setTextFormat(Qt::PlainText);
    ui->label_running->installEventFilter(this);
    ui->label_inbound->installEventFilter(this);
    ui->splitter->installEventFilter(this);
    // Never from a mouse-press filter: off Windows Qt synthesizes the context-menu event after the press (#1642).
    ui->tabWidget->setContextMenuPolicy(Qt::CustomContextMenu);
    ui->tabWidget->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->tabWidget->tabBar(), &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { show_group_tab_menu(pos); });
    auto btnFilter = new QToolButton(this);
    btnFilter->setIcon(ThemedIcon(QStringLiteral("funnel")));
    btnFilter->setToolTip(QString("%1 (%2)").arg(tr("Enable Filter"), QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)));
    btnFilter->setShortcut(QKeySequence::Find);
    btnFilter->setCheckable(true);
    // Sits inside the tab strip: an ignored right-click here would propagate to the group menu.
    btnFilter->setContextMenuPolicy(Qt::PreventContextMenu);
    connect(btnFilter, &QToolButton::toggled, static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader()), &ProfilesTableFilterHeader::setFiltersVisible);
    connect(static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader()), &ProfilesTableFilterHeader::closeRequested,
            btnFilter, [btnFilter] { btnFilter->setChecked(false); });
    ui->tabWidget->setCornerWidget(btnFilter, Qt::TopRightCorner);
    RegisterHotkey(false);
    auto last_size = Configs::dataManager->settingsRepo->mw_size.split("x");
    if (last_size.length() == 2) {
        auto w = last_size[0].toInt();
        auto h = last_size[1].toInt();
        if (w > 0 && h > 0) {
            resize(w, h);
        }
    }

    if (auto iconsDir = QDir("icons"); !iconsDir.exists()) {
        QDir().mkdir("icons") ? qDebug("created icons dir") : qDebug("Failed to create icons dir");
    }

    ui->toolButton_program->setMenu(ui->menu_program);
    ui->toolButton_preferences->setMenu(ui->menu_preferences);
    ui->toolButton_routing->setMenu(ui->menuRouting_Menu);
    ui->menuRouting_Menu->installEventFilter(this);
    ui->toolButton_testing->setMenu(ui->menuTesting);
    ui->toolButton_tools->setMenu(ui->menuTools);
    ui->toolButton_program->installEventFilter(this);

    // Sidebar: Home shows the server list; Logs and Data show the second page (stats_widget) on the matching tab;
    // Config opens the routing editor and Settings the in-window settings list.
    ui->pages->setCurrentWidget(ui->pageHome);
    ui->sideBtn_home->setChecked(true);
    connect(ui->sideBtn_home, &QAbstractButton::clicked, this, [this] {
        ui->pages->setCurrentWidget(ui->pageHome);
    });
    connect(ui->sideBtn_logs, &QAbstractButton::clicked, this, [this] {
        ui->stats_widget->setCurrentWidget(ui->Logs);
        ui->pages->setCurrentWidget(ui->pageLogs);
    });
    // Connections: its own sidebar entry right under Logs.
    sideBtnConnections = new QPushButton(tr("Connections"), ui->sidebar);
    sideBtnConnections->setObjectName(QStringLiteral("sideBtn_connections"));
    sideBtnConnections->setCheckable(true);
    sideBtnConnections->setAutoExclusive(true);
    sideBtnConnections->setFocusPolicy(Qt::NoFocus);
    sideBtnConnections->setSizePolicy(ui->sideBtn_logs->sizePolicy());
    ui->sidebarLayout->insertWidget(ui->sidebarLayout->indexOf(ui->sideBtn_logs) + 1, sideBtnConnections);
    connect(sideBtnConnections, &QAbstractButton::clicked, this, [this] {
        if (pageConnections) ui->pages->setCurrentWidget(pageConnections);
    });
    connect(ui->sideBtn_data, &QAbstractButton::clicked, this, [this] {
        if (pageSubscriptions) ui->pages->setCurrentWidget(pageSubscriptions);
    });
    connect(ui->sideBtn_config, &QAbstractButton::clicked, this, [this] {
        if (pageRouting) ui->pages->setCurrentWidget(pageRouting);
    });
    connect(ui->sideBtn_settings, &QAbstractButton::clicked, this, [this] {
        if (pageSettings) ui->pages->setCurrentWidget(pageSettings);
    });

    setupServerList();
    setupShell();

    designMinimumSize = minimumSize();
    applyTopBarMetrics();

    ui->menubar->setVisible(false);
    ui->actionTraffic_Stats->setVisible(!Configs::dataManager->settingsRepo->disable_traffic_aggregation);
    ui->menu_open_dashboard->setVisible(Configs::dataManager->settingsRepo->core_box_api_port > 0);
    connect(ui->actionTraffic_Stats, &QAction::triggered, this, [=, this]() {
        USE_DIALOG(DialogTrafficStats)
    });
    ui->actionAuto_Selector->setVisible(false);
    connect(ui->actionAuto_Selector, &QAction::triggered, this, [=,this]() {
        if (m_autoSelectorDialog == nullptr) {
            m_autoSelectorDialog = new DialogAutoSelector(this);
            connect(m_autoSelectorDialog, &QDialog::finished, this, [this] {
                m_autoSelectorDialog->deleteLater();
                m_autoSelectorDialog = nullptr;
            });
        }
        m_autoSelectorDialog->refresh();
        m_autoSelectorDialog->show();
        m_autoSelectorDialog->raise();
        m_autoSelectorDialog->activateWindow();
    });
    connect(ui->actionCheck_For_Update, &QAction::triggered, this, [=,this] { runOnNewThread([=,this] { CheckUpdate(); }); });
    connect(ui->actionAbout, &QAction::triggered, this, [=, this] {
        USE_DIALOG(DialogAbout)
    });
    connect(ui->actionUpdate_Rule_Sets, &QAction::triggered, this, [] {
        Engine::AssetUpdates::UpdateRuleSets([](const Engine::AssetUpdates::RuleSetResult &result) {
            if (!result.coreReachable) {
                MessageBoxWarning(tr("Update rule-sets"), result.error);
                return;
            }
            QStringList problems = result.failures;
            if (!result.error.isEmpty()) problems.prepend(result.error);
            const auto summary = tr("%n remote rule-set(s) refreshed", nullptr, result.updated);
            if (!problems.isEmpty()) {
                MessageBoxWarning(tr("Update rule-sets"), summary + "\n\n" + problems.join("\n"));
            } else {
                MessageBoxInfo(tr("Update rule-sets"), summary);
            }
        });
    });
    if (!QFile::exists(QApplication::applicationDirPath() + "/updater") && !QFile::exists(QApplication::applicationDirPath() + "/updater.exe"))
    {
        ui->actionCheck_For_Update->setDisabled(true);
    }

    setupConnectionList();
    ui->stats_widget->tabBar()->setCurrentIndex(Configs::dataManager->settingsRepo->stats_tab);
    connect(ui->stats_widget->tabBar(), &QTabBar::currentChanged, this, [=,this](int index)
    {
        Configs::dataManager->settingsRepo->stats_tab = ui->stats_widget->tabBar()->currentIndex();
        Configs::dataManager->settingsRepo->Save();
        syncConnectionViewState();
    });
    syncConnectionViewState();

    setupTrafficGraph();

    runtimeStatsWidget = new RuntimeStatsWidget(this);
    auto* runtimeScroll = new QScrollArea(this);
    runtimeScroll->setFrameShape(QFrame::NoFrame);
    runtimeScroll->setWidgetResizable(true);
    runtimeScroll->setWidget(runtimeStatsWidget);
    ui->runtime_tab->layout()->addWidget(runtimeScroll);

    profilesTableModel = new ProfilesTableModel(this);
    // A profile fed by an IP list shows the list's first entry, which any list change can move.
    const auto refreshEffectiveAddresses = [this] {
        profilesTableModel->invalidateAddresses();
    };
    connect(Scanner::IpListUpdater::instance(), &Scanner::IpListUpdater::listsChanged, this, refreshEffectiveAddresses,
            Qt::QueuedConnection);
    connect(Scanner::IpListUpdater::instance(), &Scanner::IpListUpdater::listUpdated, this, refreshEffectiveAddresses,
            Qt::QueuedConnection);
    profilesFilterModel = new ProfilesFilterProxyModel(this);
    profilesFilterModel->setSourceModel(profilesTableModel);
    ui->profilesTableView->setModel(profilesFilterModel);
    connect(ui->profilesTableView->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        refresh_startstop_button();
        refresh_action_states();
    });
    // A reset clears the selection without selectionChanged.
    connect(profilesFilterModel, &QAbstractItemModel::modelReset, this, &MainWindow::refresh_action_states);
    ui->profilesTableView->rowDropped = [this](int from, int target, bool below)
    {
        // A drop position in a filtered list says nothing about the group's real order.
        if (profilesFilterModel->hasActiveFilter()) return;
        const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        if (group == nullptr) return;
        const auto displayed = group->DisplayedProfiles();
        const auto rows = static_cast<int>(displayed.size());
        if (from < 0 || from >= rows || target < 0 || target > rows) return;
        // A background sort may have finished before the table received its refresh.
        if (profilesTableModel->rowCount() != rows) return;
        for (int row = 0; row < rows; ++row) {
            if (profilesTableModel->index(row, 0).data(ProfilesTableModel::ProfileIdRole).toInt() != displayed[row]) return;
        }
        const int pinnedRows = group->PinnedCount();
        const bool toPinned = target < pinnedRows;
        int to = below && target < rows ? target + 1 : target;
        if (from < to) --to;
        if (to == from && (from < pinnedRows) == toPinned) return;
        const auto move = [this, group, from, target, below] {
            if (group->MoveProfile(from, target, below) < 0) return;
            Configs::dataManager->groupsRepo->Save(group);
            refresh_proxy_list({}, true);
        };
        // Only a drop among the unpinned rows of a sorted group replaces the order saved when the sort started.
        if (!group->KeepsSorted() || toPinned) {
            move();
            return;
        }
        // Asked once the drop has returned, outside the platform's drag loop.
        QTimer::singleShot(0, this, [this, group, displayed, pins = group->pinned, sort = group->sort, move] {
            if (QMessageBox::question(this, tr("Confirmation"),
                                      tr("Changing the order will prevent you from restoring the order before sorting. Are you sure you want to change the order?"),
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            // The dialog's event loop can deliver test results or refreshes that move the rows.
            if (group != Configs::dataManager->groupsRepo->CurrentGroup() || profilesFilterModel->hasActiveFilter()
                || group->DisplayedProfiles() != displayed || group->pinned != pins || group->sort != sort) return;
            move();
        });
    };
    connect(ui->profilesTableView->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int logicalIndex) {
        const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        const auto method = ProfilesTableModel::sortOfColumn(logicalIndex);
        if (group == nullptr || method == GroupSortMethod::Raw) return;
        GroupSortAction action{method, false};
        const bool sameColumn = ProfilesTableModel::columnOfSort(*group) == logicalIndex;
        if (logicalIndex == ProfilesTableModel::ColExitIP) group->test_sort_by = Configs::testBy::ipOut;
        else if (logicalIndex == ProfilesTableModel::ColSpeed &&
                 group->test_sort_by != Configs::testBy::dlSpeed && group->test_sort_by != Configs::testBy::ulSpeed)
            group->test_sort_by = Configs::testBy::dlSpeed;
        if (sameColumn) action.descending = !group->sort.descending;
        sortCurrentGroup(action);
    });
    m_columnWidthSave = new QTimer(this);
    m_columnWidthSave->setSingleShot(true);
    m_columnWidthSave->setInterval(300);
    connect(m_columnWidthSave, &QTimer::timeout, this, &MainWindow::saveColumnWidths);
    connect(static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader()), &ProfilesTableFilterHeader::mouseReleased,
            this, &MainWindow::saveColumnWidths);
    connect(ui->profilesTableView->horizontalHeader(), &QHeaderView::sectionResized, this, [=, this](int, int, int) {
        auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        if (m_adjustingColumns || Configs::dataManager->settingsRepo->refreshing_group || group == nullptr) return;
        const auto savedWidths = group->column_width;
        group->column_width.clear();
        auto *header = ui->profilesTableView->horizontalHeader();
        for (int i = 0; i < header->count(); i++) {
            group->column_width.push_back(header->isSectionHidden(i) ? savedWidths.value(i, 0) : header->sectionSize(i));
        }
        if (m_columnWidthGroup != group) saveColumnWidths();
        m_columnWidthGroup = group;
        m_columnWidthSave->start();
    });
    ui->profilesTableView->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->profilesTableView->horizontalHeader(), &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        auto* header = ui->profilesTableView->horizontalHeader();
        int columnIndex = header->logicalIndexAt(pos);
        auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        if (group == nullptr) return;
        const int previousSortColumn = ProfilesTableModel::columnOfSort(*group);
        // Handle utility actions here so callers never interpret their data as a sort key.
        auto execHeaderMenu = [&](QMenu& menu) -> QAction* {
            QAction *clearResults = nullptr;
            QAction *runTest = nullptr;
            QAction *serviceCheck = nullptr;
            std::optional<Engine::TestKind> testKind;
            QString testLabel;
            switch (columnIndex) {
                case ProfilesTableModel::ColLatency:
                    testKind = Engine::TestKind::Latency;
                    testLabel = tr("Test latency");
                    break;
                case ProfilesTableModel::ColExitIP:
                    testKind = Engine::TestKind::Ip;
                    testLabel = tr("Test exit IP");
                    break;
                case ProfilesTableModel::ColSpeed:
                    testKind = Engine::TestKind::Speed;
                    testLabel = tr("Test speed");
                    break;
                default: break;
            }
            if (testKind) {
                if (!menu.isEmpty()) menu.addSeparator();
                runTest = menu.addAction(testLabel);
                runTest->setEnabled(!tests()->isRunning() && !group->Profiles().isEmpty());
                if (testKind == Engine::TestKind::Ip && group->show_services) {
                    serviceCheck = menu.addAction(tr("Service check"));
                    serviceCheck->setEnabled(runTest->isEnabled());
                }
                clearResults = menu.addAction(tr("Clear results"));
                // Results still arriving from the test worker would immediately refill the column.
                clearResults->setEnabled(!tests()->isRunning());
            }
            if (!menu.isEmpty()) menu.addSeparator();
            QAction *restoreOrder = group->KeepsSorted() ? menu.addAction(tr("Restore original order")) : nullptr;
            menu.addAction(ui->actionRefresh_Column_Widths);
            auto *reorderColumns = menu.addAction(tr("Reorder columns"));
            menu.addSeparator();
            auto *showLabel = menu.addAction(tr("Show:"));
            showLabel->setEnabled(false);
            std::array<QAction*, ProfilesTableModel::ColumnCount> visibilityActions{};
            for (int visual = 0; visual < ProfilesTableModel::ColumnCount; ++visual) {
                const int column = header->logicalIndex(visual);
                if (column < 0) continue;
                auto *action = menu.addAction(profilesTableModel->headerData(column, Qt::Horizontal).toString());
                action->setCheckable(true);
                action->setChecked(group->visible_columns & (1 << column));
                visibilityActions[column] = action;
            }
            auto* chosen = menu.exec(header->mapToGlobal(pos));
            if (chosen == nullptr) return nullptr;
            for (int column = 0; column < ProfilesTableModel::ColumnCount; ++column) {
                if (chosen != visibilityActions[column]) continue;
                if (chosen->isChecked()) group->visible_columns |= 1 << column;
                else group->visible_columns &= ~(1 << column);
                Configs::dataManager->groupsRepo->SaveView(group);
                if (group == Configs::dataManager->groupsRepo->CurrentGroup()) refresh_proxy_list_column_size();
                return nullptr;
            }
            if (chosen == runTest) {
                const auto profileIds = group->DisplayedProfiles();
                switch (*testKind) {
                    case Engine::TestKind::Latency: runUrlTestsWithExit(profileIds); break;
                    case Engine::TestKind::Ip: tests()->runIpTests(profileIds); break;
                    case Engine::TestKind::Speed: tests()->runSpeedTests(profileIds); break;
                    case Engine::TestKind::Service: break;
                }
                return nullptr;
            }
            if (chosen == serviceCheck) {
                ui->actionService_Check_Group->trigger();
                return nullptr;
            }
            if (chosen == clearResults) {
                const auto profileIds = group->Profiles();
                Engine::host()->clearTestResults(profileIds, testKind);
                // The service icons share the Exit IP column.
                if (testKind == Engine::TestKind::Ip && group->show_services) {
                    Engine::host()->clearTestResults(profileIds, Engine::TestKind::Service);
                }
                return nullptr;
            }
            if (chosen == reorderColumns) {
                editProfileColumnOrder();
                return nullptr;
            }
            if (chosen == restoreOrder) {
                restoreOriginalOrder();
                return nullptr;
            }
            return chosen == ui->actionRefresh_Column_Widths ? nullptr : chosen;
        };
        // Picking a key keeps the direction of a sort already on this column.
        const auto sortColumn = [this, group, previousSortColumn](int column, bool descendingByDefault) {
            GroupSortAction action{ProfilesTableModel::sortOfColumn(column), descendingByDefault};
            if (previousSortColumn == column) action.descending = group->sort.descending;
            sortCurrentGroup(action);
        };
        if (columnIndex == ProfilesTableModel::ColType && Configs::dataManager->settingsRepo->show_config_security) {
            QMenu menu(this);
            auto* sortByLabel = menu.addAction(tr("Sort by:"));
            sortByLabel->setEnabled(false);

            struct TypeSortOption { Configs::typeBy value; QString label; };
            const QList<TypeSortOption> options = {
                { Configs::typeBy::byType, tr("Type") },
                { Configs::typeBy::bySecurity, tr("Security") },
            };
            for (const auto& opt : options) {
                auto* act = menu.addAction(opt.label);
                act->setData(static_cast<int>(opt.value));
                act->setCheckable(true);
                act->setChecked(group->type_sort_by == opt.value);
            }

            auto* chosen = execHeaderMenu(menu);
            if (chosen == nullptr || !chosen->data().isValid()) return;

            group->type_sort_by = static_cast<Configs::typeBy>(chosen->data().toInt());
            sortColumn(ProfilesTableModel::ColType, false);
            return;
        }
        if (columnIndex == ProfilesTableModel::ColExitIP) {
            QMenu menu(this);
            auto* includeLabel = menu.addAction(tr("Include:"));
            includeLabel->setEnabled(false);
            auto* actionShowServices = menu.addAction(tr("Services"));
            actionShowServices->setCheckable(true);
            actionShowServices->setChecked(group->show_services);
            if (execHeaderMenu(menu) != actionShowServices) return;

            group->show_services = actionShowServices->isChecked();
            Configs::dataManager->groupsRepo->SaveView(group);
            group->clearCalculatedColumnWidth();
            refresh_proxy_list();
            return;
        }
        if (columnIndex == ProfilesTableModel::ColSpeed) {
            QMenu menu(this);
            auto* sortByLabel = menu.addAction(tr("Sort by:"));
            sortByLabel->setEnabled(false);

            struct SortOption { int value; QString label; };
            QList<SortOption> options = {
                { static_cast<int>(Configs::testBy::dlSpeed), tr("Download speed") },
                { static_cast<int>(Configs::testBy::ulSpeed), tr("Upload speed") }
            };
            for (const auto& opt : options) {
                auto* act = menu.addAction(opt.label);
                act->setData(opt.value);
                act->setCheckable(true);
                act->setChecked(static_cast<int>(group->test_sort_by) == opt.value);
            }

            auto* chosen = execHeaderMenu(menu);
            if (chosen == nullptr || !chosen->data().isValid()) return;

            group->test_sort_by = static_cast<Configs::testBy>(chosen->data().toInt());
            sortColumn(ProfilesTableModel::ColSpeed, true);
            return;
        }
        if (columnIndex == ProfilesTableModel::ColTraffic) {
            QMenu menu(this);
            auto* sortByLabel = menu.addAction(tr("Sort by:"));
            sortByLabel->setEnabled(false);

            struct TrafficSortOption { int value; QString label; };
            QList<TrafficSortOption> options = {
                { 0, tr("Total") },
                { 1, tr("Downloaded") },
                { 2, tr("Uploaded") }
            };

            for (const auto& opt : options) {
                auto* act = menu.addAction(opt.label);
                act->setData(opt.value);
                act->setCheckable(true);
                act->setChecked(static_cast<int>(group->traffic_sort_by) == opt.value);
            }

            auto* chosen = execHeaderMenu(menu);
            if (chosen == nullptr || !chosen->data().isValid()) return;

            group->traffic_sort_by = static_cast<Configs::trafficBy>(chosen->data().toInt());
            sortColumn(ProfilesTableModel::ColTraffic, false);
            return;
        }
        QMenu menu(this);
        execHeaderMenu(menu);
    });
    ui->profilesTableView->verticalHeader()->setStretchLastSection(false);
    ui->profilesTableView->verticalHeader()->setDefaultSectionSize(24);
    ui->profilesTableView->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    ui->profilesTableView->setTabKeyNavigation(false);
    ui->profilesTableView->horizontalHeader()->setResizeContentsPrecision(0);

    connect(ui->profilesTableView->verticalScrollBar(), &QScrollBar::valueChanged, ui->profilesTableView, [=, this] {
        if (!ui->profilesTableView->isVisible()) return;
        refresh_proxy_list_column_size();
    });
    // The dynamic filter can move rows into view without a scroll.
    connect(profilesFilterModel, &QAbstractItemModel::rowsInserted, this, [this] { refresh_proxy_list_column_size(); });
    connect(profilesFilterModel, &QAbstractItemModel::rowsRemoved, this, [this] { refresh_proxy_list_column_size(); });
    connect(profilesFilterModel, &QAbstractItemModel::layoutChanged, this, [this] { refresh_proxy_list_column_size(); });
    ui->profilesTableView->viewport()->installEventFilter(this);

    auto *filterHeader = static_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader());
    filterHeader->setLastFilterColumn(Configs::dataManager->settingsRepo->last_filter_column);
    connect(filterHeader, &ProfilesTableFilterHeader::lastFilterColumnChanged, this, [](int column)
    {
        Configs::dataManager->settingsRepo->last_filter_column = column;
        Configs::dataManager->settingsRepo->Save();
    });
    QList<int> columnOrder;
    for (const auto &column : Configs::dataManager->settingsRepo->profile_column_order) {
        bool ok = false;
        if (const int logical = column.toInt(&ok); ok) columnOrder << logical;
    }
    filterHeader->setColumnOrder(columnOrder);
    connect(filterHeader, &ProfilesTableFilterHeader::columnOrderChanged, this, [filterHeader] {
        QStringList order;
        for (const int column : filterHeader->columnOrder()) order << QString::number(column);
        Configs::dataManager->settingsRepo->profile_column_order = order;
        Configs::dataManager->settingsRepo->Save();
    });

    m_filterRefreshDebounce = new QTimer(this);
    m_filterRefreshDebounce->setSingleShot(true);
    m_filterRefreshDebounce->setInterval(50);
    connect(m_filterRefreshDebounce, &QTimer::timeout, this, [this] { applyProfileFilters(); });

    connect(filterHeader, &ProfilesTableFilterHeader::typeFilterChanged, this, [this](const QString& currentText)
    {
       typeFilterString = currentText;
       m_filterRefreshDebounce->start();
    });
    connect(filterHeader, &ProfilesTableFilterHeader::addressFilterChanged, this, [this](const QString& currentText)
    {
       addressFilterString = currentText;
       m_filterRefreshDebounce->start();
    });
    connect(filterHeader, &ProfilesTableFilterHeader::nameFilterChanged, this, [this](const QString& currentText)
    {
       nameFilterString = currentText;
       m_filterRefreshDebounce->start();
    });
    connect(filterHeader, &ProfilesTableFilterHeader::testFilterChanged, this, [this](const QString& currentText)
    {
       testFilterString = currentText;
       m_filterRefreshDebounce->start();
    });
    connect(filterHeader, &ProfilesTableFilterHeader::focusTableRequested, this,
            [this](bool selectFirst) { focusProfilesTable(selectFirst); });

    connect(Subscription::updater(), &Subscription::GroupUpdater::asyncUpdateCallback, this, [this](int gid) {
        if (gid >= 0) updateTabToolTip(gid);
    });

    this->refresh_groups();

    tray = new TrayIcon(this);
    tray->setIcon(Icon::GetTrayIcon(Icon::TrayIconStatus::None));
    QApplication::setWindowIcon(Icon::GetTaskbarIcon(Icon::TrayIconStatus::None));
    setupTrayMenu();
    tray->setVisible(!Configs::dataManager->settingsRepo->disable_tray);
    tray->setContextMenu(trayMenu);
    connect(tray, &TrayIcon::activated, qApp, [=, this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger && getOS() != Darwin) {
            trayClickEvent();
        }
    });
    connect(tray, &TrayIcon::dockIconClicked, this, [=,this] { ActivateWindow(this); });

    syncSettingsMirrors();
    ui->actionStart_with_system->setChecked(AutoRun_IsEnabled());

    connect(ui->actionHide_window, &QAction::triggered, this, [=, this](){ HideWindow(this); });
    connect(ui->menu_open_config_folder, &QAction::triggered, this, [=,this] { QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::currentPath())); });
    connect(ui->menu_open_dashboard, &QAction::triggered, this, [=,this] { OpenDashboard(); });
    connect(ui->actionRestart_Proxy, &QAction::triggered, this, [=,this] { supervisor()->resetCore(); });
    connect(ui->actionRestart_Program, &QAction::triggered, this, [=,this] { MW_dialog_message(MwMessage::RestartProgram, {}); });
    connect(ui->actionShow_window, &QAction::triggered, this, [=,this] { ActivateWindow(this); });
    connect(ui->actionRemember_last_proxy, &QAction::triggered, this, [=,this](bool checked) {
        Engine::SettingsService::Update([checked](Configs::SettingsValues &values) { values.remember_enable = checked; }, {.interactive = true});
        syncSettingsMirrors();
    });
    connect(ui->actionStart_with_system, &QAction::triggered, this, [=,this](bool checked) {
        if (QString error; !AutoRun_SetEnabled(checked, &error)) {
            MessageBoxWarning(tr("Start with system"), tr("Could not update the autostart entry:") + "\n" + error);
        }
        ui->actionStart_with_system->setChecked(AutoRun_IsEnabled());
    });
    connect(ui->actionAllow_LAN, &QAction::triggered, this, [=,this](bool checked) {
        if (Engine::IsBeingEdited(Engine::EditTarget::Settings)) {
            syncSettingsMirrors();
            MessageBoxWarning(ui->actionAllow_LAN->text(), tr("A settings window is open; close it and try again."));
            return;
        }
        const QString address = checked ? QStringLiteral("::") : QStringLiteral("127.0.0.1");
        Engine::SettingsService::Update([&address](Configs::SettingsValues &values) { values.inbound_address = address; }, {.interactive = true});
        syncSettingsMirrors();
    });
    connect(ui->checkBox_VPN, &QCheckBox::clicked, this, [=,this](bool checked) { connection()->setTun(checked); });
    connect(ui->checkBox_SystemProxy, &QCheckBox::clicked, this, [=,this](bool checked) { connection()->setSystemProxy(checked); });
    connect(ui->menu_spmode, &QMenu::aboutToShow, this, [=,this]() {
        ui->menu_spmode_system_proxy->setChecked(Configs::dataManager->settingsRepo->spmode_system_proxy);
        ui->menu_spmode_vpn->setChecked(Configs::dataManager->settingsRepo->spmode_vpn);
    });
    connect(ui->menu_spmode_system_proxy, &QAction::triggered, this, [=,this](bool checked) { connection()->setSystemProxy(checked); });
    connect(ui->menu_spmode_vpn, &QAction::triggered, this, [=,this](bool checked) { connection()->setTun(checked); });
    connect(ui->menu_qr, &QAction::triggered, this, [=,this]() { display_qr_link(false); });

    connect(ui->menu_server, &QMenu::aboutToShow, this, [=,this](){
        refresh_action_states();
        refresh_pin_action();
    });

    connect(ui->menuTesting, &QMenu::aboutToShow, this, [=,this](){
        ui->actionDelete_Group->setEnabled(Configs::dataManager->groupsRepo->GetAllGroupIds().size() > 1);
        const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        ui->menu_update_subscription->setVisible(group != nullptr && !group->url.isEmpty());
        // The command palette emits aboutToShow without opening the menu, and a hidden action's own shortcut is dead.
        QTimer::singleShot(0, this, [this] {
            if (ui->menuTesting->isHidden()) ui->menu_update_subscription->setVisible(true);
        });
    });
    connect(ui->menuTesting, &QMenu::aboutToHide, this, [this] { ui->menu_update_subscription->setVisible(true); });

    connect(ui->menuTools, &QMenu::aboutToShow, this, &MainWindow::refresh_action_states);

    connect(ui->actionAdd_New_Group, &QAction::triggered, this, [=,this]{
        auto ent = Configs::dataManager->groupsRepo->NewGroup();
        auto dialog = new DialogEditGroup(ent, this);
        int ret = execEmbedded(dialog);
        dialog->deleteLater();

        if (ret == QDialog::Accepted) {
            if (const auto error = Engine::GroupService::Add(ent)) MW_show_log(error->message);
        }
    });

    connect(ui->actionEdit_Group, &QAction::triggered, this, [=,this]{
        auto ent = Configs::dataManager->groupsRepo->CurrentGroup();
        if (ent == nullptr) return;
        auto dialog = new DialogEditGroup(ent, this);
        connect(dialog, &QDialog::finished, this, [=,this] {
            if (dialog->result() == QDialog::Accepted) {
                if (!Engine::GroupService::Save(ent, dialog->RestartNeeded())) {
                    if (dialog->RefreshNeeded()) Subscription::updater()->RefreshGroup(ent->id, nullptr, true);
                } else {
                    MessageBoxWarning(tr("Edit group"), tr("This group was deleted while you were editing it."));
                }
            }
            dialog->deleteLater();
        });
        dialog->show();
    });

    connect(ui->actionDelete_Group, &QAction::triggered, this, [=,this]{
        if (Configs::dataManager->groupsRepo->GetAllGroupIds().size() <= 1) return;
        const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
        if (group == nullptr) return;
        if (QMessageBox::question(this, tr("Confirmation"), tr("Remove %1?").arg(group->name) + HopReferenceWarning(group->Profiles(), group->id)) ==
            QMessageBox::StandardButton::Yes) {
            delete_group(group->id, tr("Delete group"));
        }
    });

    connect(ui->actionUpdate_All_Subscriptions, &QAction::triggered, this, [=,this]{
        if (QMessageBox::question(this, tr("Confirmation"), tr("Update all subscriptions?")) == QMessageBox::StandardButton::Yes) {
            Subscription::updater()->RefreshAll();
        }
    });

    connect(ui->actionRefresh_Column_Widths, &QAction::triggered, this, [=, this] {
        auto ent = Configs::dataManager->groupsRepo->CurrentGroup();
        if (ent == nullptr) return;
        ent->column_width.clear();
        Configs::dataManager->groupsRepo->SaveView(ent);
        show_group(ent->id);
    });

    setupRoutingMenu();
    connect(ui->actionClear_Test_Result, &QAction::triggered, this, [=, this]() { clear_test_results(get_now_selected_list()); });
    connect(ui->actionUrl_Test_Selected, &QAction::triggered, this, [=,this]() {
        runUrlTestsWithExit(get_now_selected_list());
    });
    connect(ui->actionUrl_Test_Group, &QAction::triggered, this, [=,this]() {
        runUrlTestsWithExit(Configs::dataManager->groupsRepo->CurrentGroup()->DisplayedProfiles());
    });
    connect(ui->actionSpeedtest_Current, &QAction::triggered, this, [=,this]()
    {
        if (runningSnapshot() != nullptr)
        {
            tests()->runSpeedTests({}, true);
        }
    });
    connect(ui->actionSpeedtest_Selected, &QAction::triggered, this, [=,this]()
    {
        tests()->runSpeedTests(get_now_selected_list());
    });
    connect(ui->actionSpeedtest_Group, &QAction::triggered, this, [=,this]()
    {
        tests()->runSpeedTests(Configs::dataManager->groupsRepo->CurrentGroup()->DisplayedProfiles());
    });
    connect(ui->actionResolve_Selected_Out_IP, &QAction::triggered, this, [=,this]() {
        tests()->runIpTests(get_now_selected_list());
    });
    connect(ui->actionResolve_Out_IP, &QAction::triggered, this, [=,this]() {
        tests()->runIpTests(Configs::dataManager->groupsRepo->CurrentGroup()->DisplayedProfiles());
    });
    const auto startServiceChecks = [this](const QList<int>& ids) {
        if (ids.size() > Engine::TestRunner::kMaxServiceCheckProfiles) {
            MessageBoxWarning(tr("Service check"), tr("A service check can test up to 100 profiles at a time. Select fewer profiles."));
            return;
        }
        if (ids.size() > 20
            && QMessageBox::question(this, tr("Service check"),
                                     tr("This checks %1 profiles. Each one sends about 20 requests to the checked services. Continue?").arg(ids.size()))
                   != QMessageBox::StandardButton::Yes) {
            return;
        }
        tests()->runServiceChecks(ids);
    };
    connect(ui->actionService_Check_Selected, &QAction::triggered, this, [this, startServiceChecks] {
        startServiceChecks(get_now_selected_list());
    });
    connect(ui->actionService_Check_Group, &QAction::triggered, this, [startServiceChecks] {
        if (const auto group = Configs::dataManager->groupsRepo->CurrentGroup()) startServiceChecks(group->DisplayedProfiles());
    });
    const auto startCompoundTest = [this](const QList<int>& ids) {
        if (ids.isEmpty()) return;
        DialogCompoundTest dialog(this);
        if (dialog.exec() != QDialog::Accepted) return;
        const auto plan = dialog.plan();
        // Without a URL test first, every profile goes on to the service check.
        if (plan.services && !plan.url && ids.size() > Engine::TestRunner::kMaxServiceCheckProfiles) {
            MessageBoxWarning(tr("Compound test"), tr("A service check can test up to 100 profiles at a time. Select fewer profiles."));
            return;
        }
        tests()->runCompoundTests(ids, plan);
    };
    connect(ui->actionCompound_Test_Selected, &QAction::triggered, this, [this, startCompoundTest] {
        startCompoundTest(get_now_selected_list());
    });
    connect(ui->actionCompound_Test_Group, &QAction::triggered, this, [startCompoundTest] {
        if (const auto group = Configs::dataManager->groupsRepo->CurrentGroup()) startCompoundTest(group->DisplayedProfiles());
    });
    ui->menu_stop_testing->setEnabled(false);
    // Kept on the window so Ctrl+. works while no menu holds it; the menus add it only to show it.
    addAction(ui->menu_stop_testing);
    connect(ui->menu_stop_testing, &QAction::triggered, this, [this]() {
        ui->menu_stop_testing->setEnabled(false);
        dataViewHtmlGenerator_.markTestsStopping();
        UpdateDataView(true);
        // StopTests is a blocking RPC.
        runOnNewThread([runner = tests()] { runner->stop(); });
    });
    auto set_selected_or_group = [=,this](int mode) {
        // 0=group 1=select 2=unknown(menu is hide)
        ui->menu_server->setProperty("selected_or_group", mode);
    };
    connect(ui->menu_server, &QMenu::aboutToHide, this, [=,this] {
        setTimeout([=,this] { set_selected_or_group(2); }, this, 200);
    });
    set_selected_or_group(2);
    connect(ui->menu_share_item, &QMenu::aboutToShow, this, [=,this] {
        QString name;
        auto selected = get_now_selected_list();

        ui->menu_export_config->setVisible(false);
        if (selected.isEmpty()) return;

        auto profile = Configs::dataManager->profilesRepo->GetProfile(selected.first());
        if (!profile) return;

        if (selected.count() == 1 && profile->DisplayTestResult().trimmed().isEmpty()) {
            ui->actionCopy_Test_Result->setVisible(false);
        } else {
            ui->actionCopy_Test_Result->setVisible(true);
        }

        ui->menu_export_config->setVisible(true);
    });
    connect(ui->actionCopy_Test_Result, &QAction::triggered, this, [=,this]() {
        auto ents = get_now_selected_list();
        if (ents.count() == 0 || ents.count() > 1000) return;
        auto entList = Configs::dataManager->profilesRepo->GetProfileBatch(ents);
        QString res;
        int counter = 0;
        for (auto ent : entList) {
            auto testRes = ent->DisplayTestResult();
            if (!testRes.trimmed().isEmpty()) {
                res += testRes.trimmed() + "\n";
                counter++;
            }
        }
        QApplication::clipboard()->setText(res);
        MW_show_log(QString::number(counter) + tr(" Test result(s) copied to clipboard!"));
    });
    connect(ui->actionAdd_profile_from_File, &QAction::triggered, this, [=,this]()
    {
        // QFileDialog defaults to the first filter; config files routinely carry no extension.
        const auto filters = QStringList{
            tr("All files (*)"),
            tr("Config files (*.json *.conf *.txt *.yaml *.yml *.ini *.ovpn *.xml)"),
            tr("QR code images (*.png *.jpg *.jpeg *.bmp *.gif *.webp)"),
        };
        const auto paths = NativeFileDialog::getOpenFileNames(this, tr("Select profile files"), QString(), filters.join(";;"));
        if (paths.isEmpty()) return;
        importFromFiles(paths);
    });

    connect(qApp, &QGuiApplication::commitDataRequest, this, &MainWindow::on_commitDataRequest);

    auto *statusTimer = new QTimer(this);
    // Hidden or minimized, the window is not seen, so the poll keeps only the tray current.
    connect(statusTimer, &QTimer::timeout, this, [this] {
        if (isVisible() && !isMinimized()) {
            refresh_status();
        } else {
            refresh_tray_tooltip();
            refresh_startstop_button();
        }
    });
    statusTimer->start(2000);

    m_proxyListRefreshDebounce = new QTimer(this);
    m_proxyListRefreshDebounce->setSingleShot(true);
    connect(m_proxyListRefreshDebounce, &QTimer::timeout, this, [this] { refresh_proxy_list({}, false); });

    connect(host->autoSelector(), &Engine::AutoSelectorController::statusChanged, this, [this] { refresh_auto_selector_view(); });

    auto* scanManager = Scanner::ScanManager::instance();
    connect(scanManager, &Scanner::ScanManager::progressChanged, this,
            [this](int) { refreshScannerDataView(); }, Qt::QueuedConnection);
    connect(scanManager, &Scanner::ScanManager::statusChanged, this,
            [this](int) { refreshScannerDataView(true); }, Qt::QueuedConnection);
    connect(scanManager, &Scanner::ScanManager::scansChanged, this, [this] {
        m_scannerNames.clear();
        refreshScannerDataView(true);
    }, Qt::QueuedConnection);

    if (!Configs::dataManager->settingsRepo->flag_tray) show();
    else if (tray->isVisible()) HideWindow(this);

    ui->data_view->setStyleSheet("background: transparent; border: none;");

    ui->data_view->setOpenLinks(false);
    ui->data_view->setOpenExternalLinks(false);
    connect(ui->data_view, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        const auto action = url.toString();
        if (action == QLatin1String(DataViewHtmlGenerator::RestartActionUrl)) {
            connection()->applyPendingRestart();
        } else if (action == QLatin1String(DataViewHtmlGenerator::DismissRestartActionUrl)) {
            connection()->clearRestartNeeded();
        } else if (action == QLatin1String(DataViewHtmlGenerator::StopTestsActionUrl)) {
            ui->menu_stop_testing->trigger();
        }
    });

    refresh_action_states();
}

MainWindow::~MainWindow() {
    if (auto *h = Engine::host()) h->detachFrontEnd();
    SetUserLogSink({});
    SetDialogMessageSink({});
    Configs_network::NetworkRequestHelper::SetDownloadProgressSink({});
    delete ui;
}

void MainWindow::setupTrafficGraph() {
    auto &settings = Configs::dataManager->settingsRepo;
    trafficChart = new LiveChart(LiveChartOptions::trafficGraph(), this);
    ui->graph_tab->layout()->addWidget(trafficChart);
    set_traffic_lines({
        {QStringLiteral("proxy"), tr("Proxy"), Stats::TrafficLineKind::Proxy},
        {QStringLiteral("direct"), tr("Direct"), Stats::TrafficLineKind::Direct},
    });

    const auto existing = [](const QStringList &keys) {
        QStringList kept;
        for (const auto &key : keys) {
            const auto parts = key.split(':');
            if (parts.size() == 2 && (parts[0] == QLatin1String("route") || parts[0] == QLatin1String("aux"))) {
                bool ok = false;
                const int id = parts[1].toInt(&ok);
                if (!ok || Configs::dataManager->profilesRepo->GetProfile(id) == nullptr) continue;
            }
            kept << key;
        }
        return kept;
    };
    settings->traffic_graph_hidden = existing(settings->traffic_graph_hidden);
    settings->traffic_graph_shown = existing(settings->traffic_graph_shown);

    LiveChartState state;
    state.hiddenRows = settings->traffic_graph_hidden;
    state.shownRows = settings->traffic_graph_shown;
    if (settings->traffic_graph_hidden_dirs & 1) state.hiddenColumns << QStringLiteral("d");
    if (settings->traffic_graph_hidden_dirs & 2) state.hiddenColumns << QStringLiteral("u");
    state.windowSeconds = settings->traffic_graph_seconds;
    state.smooth = settings->traffic_graph_smooth;
    trafficChart->setState(state);

    m_trafficGraphSaveDebounce = new QTimer(this);
    m_trafficGraphSaveDebounce->setSingleShot(true);
    m_trafficGraphSaveDebounce->setInterval(500);
    connect(m_trafficGraphSaveDebounce, &QTimer::timeout, this, [] { Configs::dataManager->settingsRepo->Save(); });
    connect(trafficChart, &LiveChart::stateChanged, this, [this] {
        const auto chartState = trafficChart->state();
        auto &repo = Configs::dataManager->settingsRepo;
        repo->traffic_graph_hidden = chartState.hiddenRows;
        repo->traffic_graph_shown = chartState.shownRows;
        repo->traffic_graph_hidden_dirs = (chartState.hiddenColumns.contains(QStringLiteral("d")) ? 1 : 0) |
                                          (chartState.hiddenColumns.contains(QStringLiteral("u")) ? 2 : 0);
        repo->traffic_graph_smooth = chartState.smooth;
        m_trafficGraphSaveDebounce->start();
    });

    m_trafficStatsChartAction = new QAction(tr("Open Traffic Statistics"), this);
    connect(m_trafficStatsChartAction, &QAction::triggered, this, [this] { ui->actionTraffic_Stats->trigger(); });
    trafficChart->addMenuAction(m_trafficStatsChartAction);
    refresh_traffic_graph_settings();
}

void MainWindow::show_traffic_graph_options() {
    if (trafficChart == nullptr) return;
    auto &settings = Configs::dataManager->settingsRepo;
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Graph options"));

    auto *range = new QComboBox(dialog);
    for (const int minutes : {1, 2, 5, 10}) range->addItem(tr("%1 min").arg(minutes), minutes * 60);
    const int selected = range->findData(settings->traffic_graph_seconds);
    range->setCurrentIndex(selected >= 0 ? selected : 1);
    auto *extras = new QCheckBox(tr("Show other outbounds"), dialog);
    extras->setToolTip(tr("Lists route-rule and VPN outbounds; click one to draw its line."));
    extras->setChecked(settings->traffic_graph_extras);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);

    auto *form = new QFormLayout;
    form->addRow(tr("Time range"), range);
    form->addRow(extras);
    auto *layout = new QVBoxLayout(dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(range, &QComboBox::currentIndexChanged, this, [this, range] {
        auto state = trafficChart->state();
        state.windowSeconds = range->currentData().toInt();
        trafficChart->setState(state);
        Configs::dataManager->settingsRepo->traffic_graph_seconds = state.windowSeconds;
        m_trafficGraphSaveDebounce->start();
    });
    connect(extras, &QCheckBox::toggled, this, [this](bool on) {
        Configs::dataManager->settingsRepo->traffic_graph_extras = on;
        set_traffic_lines(m_trafficLines);
        m_trafficGraphSaveDebounce->start();
    });
    dialog->open();
}

