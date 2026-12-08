#include "include/ui/mainwindow.h"

#include <QApplication>
#include <QClipboard>
#include <QItemSelectionModel>
#include <QMenu>
#include <QVBoxLayout>

#include "include/database/GroupsRepo.h"
#include "include/global/RunningProfiles.hpp"
#include "include/ui/utils/ProfilesFilterProxyModel.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ServerListView.h"

// The Home page shows every subscription with its configs underneath. It only mirrors the repos: picking a row
// selects the same profile in the (now hidden) profiles table, so every existing action keeps working unchanged.

void MainWindow::setupServerList() {
    serverModel = new ServerListModel(this);
    serverList = new ServerListView(ui->pageHome);
    serverList->setModel(serverModel);
    ui->pageHomeLayout->addWidget(serverList);
    ui->splitter->hide();

    m_serverSyncTimer = new QTimer(this);
    m_serverSyncTimer->setSingleShot(true);
    m_serverSyncTimer->setInterval(60);
    connect(m_serverSyncTimer, &QTimer::timeout, this, [this] {
        if (m_serverStructural) {
            m_serverStructural = false;
            serverModel->reloadGroups();
        } else {
            serverModel->syncAll();
        }
        // A reset collapses everything; the current group is always open so the active config is visible.
        // Only a change of the current group opens it again: a reload (they come with every status update while connected)
        // must not undo the user closing it.
        static int lastCurrentGroup = -1;
        const int current = Configs::dataManager->settingsRepo->current_group;
        if (current != lastCurrentGroup) {
            lastCurrentGroup = current;
            m_serverExpanded.insert(current);
        }
        for (const int gid : std::as_const(m_serverExpanded)) serverList->expandGroup(gid);
    });

    connect(serverList, &QTreeView::expanded, this, [this](const QModelIndex &idx) { m_serverExpanded.insert(serverModel->groupIdAt(idx)); });
    // Only a click on the header collapses a group for good; model resets and relayouts must not forget it.
    connect(serverList, &ServerListView::groupToggled, this, [this](int gid, bool open) {
        if (open) m_serverExpanded.insert(gid);
        else m_serverExpanded.remove(gid);
    });
    connect(serverList->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { syncServerSelectionToTable(); });
    connect(serverList, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) { showServerListMenu(pos); });

    connect(serverList, &ServerListView::groupRefreshClicked, this, [this](int gid) {
        selectGroupInList(gid);
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (group && !group->url.isEmpty()) ui->menu_update_subscription->trigger();
    });
    connect(serverList, &ServerListView::groupInfoClicked, this, [this](int gid) {
        selectGroupInList(gid);
        ui->actionEdit_Group->trigger();
    });
    connect(serverList, &ServerListView::profileInfoClicked, this, [this](int, int) { ui->menu_edit->trigger(); });
    connect(serverList, &ServerListView::profileActivated, this, [this](int, int profileId) {
        if (select_mode) {
            finish_select_mode(profileId);
            return;
        }
        ui->menu_start->trigger();
    });

    m_serverExpanded.insert(Configs::dataManager->settingsRepo->current_group);
    for (const int gid : std::as_const(m_serverExpanded)) serverList->expandGroup(gid);
}

void MainWindow::scheduleServerListSync(bool structural) {
    if (serverModel == nullptr || m_serverSyncTimer == nullptr) return;
    if (structural) m_serverStructural = true;
    m_serverSyncTimer->start();
}

void MainWindow::selectGroupInList(int gid) {
    if (const auto idx = serverModel->indexOfGroup(gid); idx.isValid()) {
        serverList->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
}

void MainWindow::syncServerSelectionToTable() {
    if (m_syncingServerSelection || serverModel == nullptr) return;
    const QScopedValueRollback guard(m_syncingServerSelection, true);

    int gid = -1;
    int groupOnly = -1;
    QList<int> ids;
    for (const QModelIndex &idx : serverList->selectionModel()->selectedIndexes()) {
        if (ServerListModel::isGroup(idx)) {
            if (groupOnly < 0) groupOnly = serverModel->groupIdAt(idx);
            continue;
        }
        const int g = serverModel->groupIdAt(idx);
        if (gid < 0) gid = g;
        if (g == gid) ids << idx.data(ServerListModel::ProfileIdRole).toInt();
    }
    if (gid < 0) gid = groupOnly;
    if (gid < 0) return;

    if (gid != Configs::dataManager->settingsRepo->current_group) {
        ui->tabWidget->setCurrentIndex(groupId2TabIndex(gid));
    }
    if (profilesTableModel == nullptr || profilesFilterModel == nullptr) return;

    QList<int> rows;
    for (const int id : ids) {
        const int sourceRow = profilesTableModel->indexOfProfile(id);
        if (sourceRow < 0) continue;
        if (const int proxyRow = profilesFilterModel->toProxyRow(sourceRow); proxyRow >= 0) rows << proxyRow;
    }
    if (rows.isEmpty()) ui->profilesTableView->selectionModel()->clearSelection();
    else selectProfileRows(rows);
}

void MainWindow::showServerListMenu(const QPoint &pos) {
    const QModelIndex idx = serverList->indexAt(pos);
    const QPoint globalPos = serverList->viewport()->mapToGlobal(pos);
    if (!idx.isValid()) {
        ui->menu_profiles_space->popup(globalPos);
        return;
    }

    auto *selection = serverList->selectionModel();
    if (!selection->isSelected(idx)) selection->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

    QMenu menu(this);
    const QColor fg = palette().color(QPalette::WindowText);
    const auto add = [&](const QString &iconName, const QString &text, QAction *action) {
        auto *entry = menu.addAction(Lucide::icon(iconName, fg, fg, 16), text);
        entry->setEnabled(action->isEnabled());
        connect(entry, &QAction::triggered, action, &QAction::trigger);
    };

    const auto addTo = [&](QMenu *target, const QString &iconName, const QString &text, QAction *action) {
        auto *entry = target->addAction(Lucide::icon(iconName, fg, fg, 16), text);
        entry->setEnabled(action->isEnabled());
        connect(entry, &QAction::triggered, action, &QAction::trigger);
    };
    const auto submenu = [&](const QString &iconName, const QString &text) {
        auto *sub = menu.addMenu(Lucide::icon(iconName, fg, fg, 16), text);
        return sub;
    };

    if (ServerListModel::isGroup(idx)) {
        const int gid = serverModel->groupIdAt(idx);
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        menu.setTitle(group ? group->name : QString());
        {
            auto *test = submenu(QStringLiteral("zap"), tr("Test"));
            addTo(test, QStringLiteral("zap"), tr("URL test"), ui->actionUrl_Test_Group);
            addTo(test, QStringLiteral("gauge"), tr("Speed test"), ui->actionSpeedtest_Group);
            addTo(test, QStringLiteral("list-checks"), tr("Service check"), ui->actionService_Check_Group);
            addTo(test, QStringLiteral("globe"), tr("Exit IP"), ui->actionResolve_Out_IP);
            addTo(test, QStringLiteral("layers"), tr("Compound test"), ui->actionCompound_Test_Group);
            test->addSeparator();
            addTo(test, QStringLiteral("square"), tr("Stop testing"), ui->menu_stop_testing);
            addTo(test, QStringLiteral("eraser"), tr("Clear results"), ui->menu_clear_test_result);
            auto *clean = submenu(QStringLiteral("eraser"), tr("Clean up"));
            addTo(clean, QStringLiteral("copy"), tr("Remove duplicates"), ui->menu_delete_repeat);
            addTo(clean, QStringLiteral("x"), tr("Remove unavailable"), ui->menu_remove_unavailable);
            addTo(clean, QStringLiteral("ban"), tr("Remove invalid"), ui->menu_remove_invalid);
            addTo(clean, QStringLiteral("shield-check"), tr("Remove insecure"), ui->menu_remove_insecure);
        }
        if (group && !group->url.isEmpty()) {
            add(QStringLiteral("refresh-cw"), tr("Update"), ui->menu_update_subscription);
            connect(menu.addAction(Lucide::icon(QStringLiteral("link"), fg, fg, 16), tr("Copy URL")), &QAction::triggered, this,
                    [url = group->url] { QApplication::clipboard()->setText(url); });
        }
        menu.addSeparator();
        add(QStringLiteral("pencil"), tr("Edit"), ui->actionEdit_Group);
        menu.addSeparator();
        add(QStringLiteral("clipboard-paste"), tr("Paste"), ui->menu_add_from_clipboard);
        menu.addSeparator();
        add(QStringLiteral("trash-2"), tr("Delete"), ui->actionDelete_Group);
        menu.exec(globalPos);
        return;
    }

    const auto running = runningSnapshot();
    const bool runningSelected = running != nullptr && get_now_selected_list().contains(running->id);
    add(runningSelected ? QStringLiteral("square") : QStringLiteral("play"), runningSelected ? tr("Stop") : tr("Start"),
        runningSelected ? ui->menu_stop : ui->menu_start);
    {
        auto *test = submenu(QStringLiteral("zap"), tr("Test"));
        addTo(test, QStringLiteral("zap"), tr("URL test"), ui->actionUrl_Test_Selected);
        addTo(test, QStringLiteral("gauge"), tr("Speed test"), ui->actionSpeedtest_Selected);
        addTo(test, QStringLiteral("list-checks"), tr("Service check"), ui->actionService_Check_Selected);
        addTo(test, QStringLiteral("globe"), tr("Exit IP"), ui->actionResolve_Selected_Out_IP);
        addTo(test, QStringLiteral("layers"), tr("Compound test"), ui->actionCompound_Test_Selected);
        test->addSeparator();
        addTo(test, QStringLiteral("square"), tr("Stop testing"), ui->menu_stop_testing);
        addTo(test, QStringLiteral("eraser"), tr("Clear results"), ui->actionClear_Test_Result);
    }
    menu.addSeparator();
    add(QStringLiteral("pencil"), tr("Edit"), ui->menu_edit);
    add(QStringLiteral("copy"), tr("Duplicate"), ui->menu_clone);
    menu.addSeparator();
    add(QStringLiteral("qr-code"), tr("QR Code"), ui->menu_qr);
    add(QStringLiteral("link"), tr("Copy URL"), ui->menu_copy_links);
    add(QStringLiteral("clipboard-paste"), tr("Paste"), ui->menu_add_from_clipboard);
    menu.addSeparator();
    add(QStringLiteral("trash-2"), tr("Delete"), ui->menu_delete);
    menu.exec(globalPos);
}
