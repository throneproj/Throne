#include "include/ui/group/dialog_manage_groups.h"

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/group/GroupItem.h"
#include "include/ui/group/dialog_edit_group.h"

#include <QInputDialog>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QSet>
#include <QShortcut>

#include "include/database/DatabaseManager.h"
#include "include/database/GroupsRepo.h"
#include "include/engine/EngineEvents.h"
#include "include/engine/services/GroupService.h"


DialogManageGroups::DialogManageGroups(QWidget *parent) : QDialog(parent), ui(new Ui::DialogManageGroups) {
    ui->setupUi(this);
    ui->listWidget->setAccessibleName(tr("Groups"));

    for (auto id: Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        addGroupItem(id);
    }

    auto editCurrent = [this] {
        if (auto *wI = ui->listWidget->currentItem()) {
            if (auto *w = dynamic_cast<GroupItem *>(ui->listWidget->itemWidget(wI))) emit w->edit_clicked();
        }
    };
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
        auto *sc = new QShortcut(QKeySequence(key), ui->listWidget, nullptr, nullptr, Qt::WidgetShortcut);
        connect(sc, &QShortcut::activated, this, editCurrent);
    }

    connect(ui->listWidget, &QListWidget::itemDoubleClicked, this, [=,this](QListWidgetItem *wI) {
        auto w = dynamic_cast<GroupItem *>(ui->listWidget->itemWidget(wI));
        if (w) emit w->edit_clicked();
    });
    // Queued: never remove a row inside the GroupItem handler whose delete emitted it.
    connect(Engine::EngineEvents::instance(), &Engine::EngineEvents::groupsChanged, this, &DialogManageGroups::refreshGroups, Qt::QueuedConnection);
}

DialogManageGroups::~DialogManageGroups() {
    delete ui;
}

void DialogManageGroups::addGroupItem(int groupId) {
    auto ent = Configs::dataManager->groupsRepo->GetGroup(groupId);
    if (ent == nullptr) return;
    auto wI = new QListWidgetItem();
    auto w = new GroupItem(this, ent, wI);
    wI->setData(114514, groupId);
    ui->listWidget->addItem(wI);
    ui->listWidget->setItemWidget(wI, w);
}

void DialogManageGroups::refreshGroups() {
    QSet<int> listed;
    for (int row = ui->listWidget->count() - 1; row >= 0; --row) {
        auto wI = ui->listWidget->item(row);
        const int id = wI->data(114514).toInt();
        if (Configs::dataManager->groupsRepo->GetGroup(id) == nullptr) {
            delete wI;
            continue;
        }
        listed << id;
        if (auto w = dynamic_cast<GroupItem *>(ui->listWidget->itemWidget(wI))) w->refresh_data();
    }
    for (auto id: Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        if (!listed.contains(id)) addGroupItem(id);
    }
}

std::optional<Engine::ServiceError> DialogManageGroups::deleteGroup(int groupId, bool checkOnly) {
    return checkOnly ? Engine::GroupService::CheckDelete(groupId) : Engine::GroupService::Delete(groupId);
}

void DialogManageGroups::on_add_clicked() {
    auto ent = Configs::dataManager->groupsRepo->NewGroup();
    auto dialog = new DialogEditGroup(ent, this);
    int ret = dialog->exec();
    dialog->deleteLater();

    // The row comes from refreshGroups(), queued on the groupsChanged that Add emits.
    if (ret == QDialog::Accepted) {
        if (const auto error = Engine::GroupService::Add(ent)) MW_show_log(error->message);
    }
}

void DialogManageGroups::on_update_all_clicked() {
    if (QMessageBox::question(this, tr("Confirmation"), tr("Update all subscriptions?")) == QMessageBox::StandardButton::Yes) {
        Subscription::updater()->RefreshAll();
    }
}
