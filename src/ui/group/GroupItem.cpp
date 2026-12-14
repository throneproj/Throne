#include "include/ui/group/GroupItem.h"

#include "include/ui/group/dialog_edit_group.h"
#include "include/ui/group/dialog_manage_groups.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/configs/sub/GroupUpdater.hpp"

#include <QMessageBox>
#include <QPointer>

#include "include/database/GroupsRepo.h"
#include "include/engine/EngineHost.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/services/GroupService.h"
#include "include/ui/stats/dialog_endpoint_details.h"
#include "include/ui/widget/SubscriptionInfoCard.hpp"

namespace {
    QString ParseSubInfo(const Configs::Group &group) {
        const auto &sub = group.sub_info;
        QStringList parts;
        if (sub.valid && sub.has_quota) {
            QString remainStr = (sub.total > 0) ? QuotaSize(sub.remaining()) : QString::fromUtf8("\u221E");
            QString expireStr = (sub.expire > 0) ? DisplayTime(sub.expire, QLocale::ShortFormat) : QObject::tr("None");
            parts << QObject::tr("Used: %1 Remain: %2 Expire: %3").arg(QuotaSize(sub.used()), remainStr, expireStr);
        }
        if (sub.valid && sub.expire > 0) {
            parts << SubscriptionInfoCard::expiryText(sub.expire);
        }
        if (const auto plan = Subscription::ResolveAutoUpdate(group); plan.interval > 0) {
            parts << QObject::tr("Auto-update: every %1").arg(Stats::HumanizeDuration(plan.interval));
        }
        return parts.join(" | ");
    }
}

GroupItem::GroupItem(QWidget *parent, const std::shared_ptr<Configs::Group> &ent, QListWidgetItem *item) : QWidget(parent), ui(new Ui::GroupItem) {
    ui->setupUi(this);
    this->setLayoutDirection(Qt::LeftToRight);

    this->parentWindow = parent;
    this->ent = ent;
    this->item = item;
    if (ent == nullptr) return;

    ui->subinfo->setTextFormat(Qt::PlainText);

    connect(this, &GroupItem::edit_clicked, this, &GroupItem::on_edit_clicked);
    connect(Subscription::updater(), &Subscription::GroupUpdater::asyncUpdateCallback, this, [=,this](int gid) { if (gid == this->ent->id) refresh_data(); });

    refresh_data();
}

GroupItem::~GroupItem() {
    delete ui;
}

void GroupItem::refresh_data() {
    ui->name->setText(ent->name);

    auto type = ent->url.isEmpty() ? tr("Basic") : tr("Subscription");
    if (ent->archive) type = tr("Archive") + " " + type;
    type += " (" + Int2String(ent->Profiles().length()) + ")";
    ui->type->setText(type);

    if (ent->url.isEmpty()) {
        ui->url->hide();
        ui->subinfo->hide();
        ui->update_sub->hide();
    } else {
        ui->url->setText(ent->url);
        QStringList info;
        if (ent->sub_last_update != 0) {
            info << tr("Last update: %1").arg(DisplayTime(ent->sub_last_update, QLocale::ShortFormat));
        }
        auto subinfo = ParseSubInfo(*ent);
        if (!subinfo.isEmpty()) {
            info << subinfo;
        }
        if (info.isEmpty()) {
            ui->subinfo->hide();
        } else {
            ui->subinfo->show();
            ui->subinfo->setText(info.join(" | "));
        }
    }
    const QString a11yText = QStringLiteral("%1, %2").arg(ent->name, type);
    setAccessibleName(a11yText);
    if (item != nullptr) item->setData(Qt::AccessibleTextRole, a11yText);
    runOnThread(
        [=,this] {
            adjustSize();
            item->setSizeHint(sizeHint());
            dynamic_cast<QWidget *>(parent())->adjustSize();
        },
        this);
}

void GroupItem::on_update_sub_clicked() {
    Subscription::updater()->RefreshGroup(ent->id, nullptr, true);
}

void GroupItem::on_edit_clicked() {
    auto dialog = new DialogEditGroup(ent, parentWindow);
    connect(dialog, &QDialog::finished, this, [=,this] {
        dialog->deleteLater();
        if (dialog->result() != QDialog::Accepted) return;
        if (Engine::GroupService::Save(ent, dialog->RestartNeeded())) {
            MessageBoxWarning(software_name, tr("This group was deleted while you were editing it."));
            return;
        }
        if (dialog->RefreshNeeded()) Subscription::updater()->RefreshGroup(ent->id, nullptr, true);
    });
    dialog->show();
}

void GroupItem::on_remove_clicked() {
    auto *manage = qobject_cast<DialogManageGroups *>(parentWindow);
    if (manage == nullptr) return;
    const int id = ent->id;
    if (const auto error = manage->deleteGroup(id, true)) {
        if (error->code != QLatin1String("last_group")) MessageBoxWarning(software_name, GroupDeleteRefusalText(*error));
        return;
    }
    // The question box and a blocking stop run nested loops, where a refresh may remove this row; the box hangs off the dialog.
    const QPointer<GroupItem> self(this);
    if (QMessageBox::question(manage, tr("Confirmation"), tr("Remove %1?").arg(ent->name) + HopReferenceWarning(ent->Profiles(), id)) != QMessageBox::StandardButton::Yes || self == nullptr) {
        return;
    }
    if (const auto running = Engine::host()->connection()->runningSnapshot(); running != nullptr && running->gid == id) {
        Engine::host()->connection()->stop({.block = true});
        if (self == nullptr) return;
    }
    if (const auto error = manage->deleteGroup(id)) {
        MessageBoxWarning(software_name, GroupDeleteRefusalText(*error));
        return;
    }
    manage->refreshGroups();
}
