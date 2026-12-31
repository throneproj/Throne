#include "include/ui/group/GroupItem.h"

#include "include/ui/group/dialog_edit_group.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/configs/sub/GroupUpdater.hpp"

#include "include/database/GroupsRepo.h"
#include "include/engine/services/GroupService.h"
#include "include/ui/stats/dialog_endpoint_details.h"
#include "include/ui/widget/SubscriptionInfoCard.hpp"

namespace {
    QString quotaText(const Configs::Group &group) {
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
        return parts.join(" | ");
    }

    QString updateText(const Configs::Group &group) {
        QStringList parts;
        if (group.sub_last_update != 0) {
            parts << GroupItem::tr("Last update: %1").arg(DisplayTime(group.sub_last_update, QLocale::ShortFormat));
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
        for (const auto &line : {quotaText(*ent), updateText(*ent)}) {
            if (!line.isEmpty()) info << line;
        }
        if (info.isEmpty()) {
            ui->subinfo->hide();
        } else {
            ui->subinfo->show();
            ui->subinfo->setText(info.join('\n'));
        }
    }
    const QString a11yText = QStringLiteral("%1, %2").arg(ent->name, type);
    setAccessibleName(a11yText);
    if (item != nullptr) item->setData(Qt::AccessibleTextRole, a11yText);
    runOnThread(
        [=,this] {
            // No width of its own: the row takes the list's, so a long line elides instead of pushing the buttons out of view.
            item->setSizeHint({0, sizeHint().height()});
        },
        this);
}

void GroupItem::on_update_sub_clicked() {
    Subscription::updater()->RefreshGroup(ent->id, Subscription::GroupUpdater::Surface::Diff);
}

void GroupItem::on_edit_clicked() {
    auto dialog = new DialogEditGroup(ent, parentWindow);
    connect(dialog, &QDialog::finished, this, [=,this] {
        dialog->deleteLater();
        if (dialog->result() != QDialog::Accepted) return;
        if (const auto error = Engine::GroupService::Save(ent, dialog->RestartNeeded())) {
            MessageBoxWarning(software_name, SaveRefusalText(*error, tr("This group was deleted while you were editing it.")));
            return;
        }
        if (dialog->RefreshNeeded()) Subscription::updater()->RefreshGroup(ent->id, Subscription::GroupUpdater::Surface::Diff);
    });
    dialog->show();
}

void GroupItem::on_remove_clicked() {
    // A refresh may remove this row while the question is open; after the delete, groupsChanged does.
    DeleteGroupInteractive(parentWindow, ent);
}
