#include "include/ui/mainwindow.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/database/GroupsRepo.h"
#include "include/engine/EngineEvents.h"
#include "include/engine/EngineHost.h"
#include "include/engine/services/GroupService.h"
#include "include/global/Configs.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/global/Utils.hpp"
#include "include/ui/group/dialog_edit_group.h"
#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/ui/setting/dialog_basic_settings.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"
#include "include/ui/widget/SettingsPage.h"

// The Subscriptions page: every group as a row (add, edit, refresh, copy the URL, delete) and the
// subscription-related settings one click away, instead of a modal group manager.

namespace {
    QString groupDetail(const Configs::Group &g) {
        QStringList bits;
        bits << (g.url.isEmpty() ? QObject::tr("Local group") : QObject::tr("Subscription"));
        bits << QObject::tr("%n config(s)", nullptr, int(g.Profiles().size()));
        if (g.archive) bits << QObject::tr("Archived");
        if (!g.url.isEmpty()) {
            if (g.sub_last_update != 0) bits << QObject::tr("Updated %1").arg(DisplayTime(g.sub_last_update, QLocale::ShortFormat));
            else bits << QObject::tr("Never updated");
            const auto &s = g.sub_info;
            if (s.valid && s.has_quota) {
                const QString total = s.total > 0 ? ReadableSize(s.total) : QString::fromUtf8("∞");
                bits << QObject::tr("%1 of %2 used").arg(ReadableSize(s.used()), total);
            }
            if (s.valid && s.expire > 0) bits << QObject::tr("Expires %1").arg(DisplayTime(s.expire, QLocale::ShortFormat));
            if (g.skip_auto_update) bits << QObject::tr("Auto-update off");
        }
        return bits.join(QStringLiteral("  ·  "));
    }
}

void MainWindow::setupSubscriptionsPage() {
    pageSubscriptions = SettingsPage::newScrollPage(ui->pages, subscriptionsBody);
    connect(ui->pages, &QStackedWidget::currentChanged, this, [this] {
        if (ui->pages->currentWidget() == pageSubscriptions) rebuildSubscriptionsPage();
    });
    connect(Engine::EngineEvents::instance(), &Engine::EngineEvents::groupsChanged, this, [this] {
        if (ui->pages->currentWidget() == pageSubscriptions) rebuildSubscriptionsPage();
    });
}

void MainWindow::editGroupEmbedded(int gid) {
    auto ent = Configs::dataManager->groupsRepo->GetGroup(gid);
    if (ent == nullptr) return;
    auto *dialog = new DialogEditGroup(ent, this);
    const int ret = execEmbedded(dialog);
    const bool restart = dialog->RestartNeeded();
    const bool refresh = dialog->RefreshNeeded();
    dialog->deleteLater();
    if (ret == QDialog::Accepted) {
        if (!Engine::GroupService::Save(ent, restart)) {
            if (refresh) Subscription::updater()->RefreshGroup(ent->id, nullptr, true);
        } else {
            MessageBoxWarning(tr("Edit group"), tr("This group was deleted while you were editing it."));
        }
    }
    if (ui->pages->currentWidget() == pageSubscriptions) rebuildSubscriptionsPage();
}

void MainWindow::openSubscriptionSettings() {
    if (dialog_is_using) return;
    setDialogInUse(true);
    auto *dialog = new DialogBasicSettings(this);
    if (auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("tabWidget"))) {
        if (auto *tab = dialog->findChild<QWidget *>(QStringLiteral("tab_subscriptions"))) {
            const int index = tabs->indexOf(tab);
            if (index >= 0) {
                tabs->setCurrentIndex(index);
                if (auto *nav = dialog->findChild<QListWidget *>(QStringLiteral("basicNav"))) nav->setCurrentRow(index);
            }
        }
    }
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        dialog->deleteLater();
        setDialogInUse(false);
    });
    embedDialog(dialog);
}

void MainWindow::rebuildSubscriptionsPage() {
    if (subscriptionsBody == nullptr) return;
    SettingsPage::clearPage(subscriptionsBody);
    auto *body = subscriptionsBody->parentWidget();
    const auto sc = ShellColors::from(qApp->palette());
    const auto &repo = Configs::dataManager->groupsRepo;

    // Header.
    auto *top = new QHBoxLayout;
    auto *titleCol = new QVBoxLayout;
    auto *title = new QLabel(tr("Subscriptions"), body);
    title->setObjectName(QStringLiteral("pageTitle"));
    auto *hint = new QLabel(tr("Groups hold your configs. A subscription group refreshes itself from a link."), body);
    hint->setObjectName(QStringLiteral("cardSubtitle"));
    hint->setWordWrap(true);
    titleCol->addWidget(title);
    titleCol->addWidget(hint);
    top->addLayout(titleCol, 1);

    auto *updateAll = new QPushButton(tr("Update all"), body);
    updateAll->setIcon(Lucide::icon(QStringLiteral("refresh-cw"), sc.text, sc.text, 16));
    updateAll->setCursor(Qt::PointingHandCursor);
    connect(updateAll, &QPushButton::clicked, this, [this] {
        Subscription::updater()->RefreshAll();
        MW_show_log(tr("Updating all subscriptions…"));
    });
    top->addWidget(updateAll, 0, Qt::AlignTop);

    auto *addBtn = new QPushButton(tr("Add"), body);
    addBtn->setIcon(Lucide::icon(QStringLiteral("plus"), sc.text, sc.text, 16));
    addBtn->setCursor(Qt::PointingHandCursor);
    connect(addBtn, &QPushButton::clicked, this, [this, addBtn] {
        QMenu menu(this);
        const QColor fg = palette().color(QPalette::WindowText);
        auto *sub = menu.addAction(Lucide::icon(QStringLiteral("rss"), fg, fg, 16), tr("Subscription (from a link)"));
        auto *group = menu.addAction(Lucide::icon(QStringLiteral("folders"), fg, fg, 16), tr("Empty group"));
        auto *chosen = menu.exec(addBtn->mapToGlobal(QPoint(addBtn->width() - menu.sizeHint().width(), addBtn->height() + 4)));
        if (chosen == sub) on_menu_add_subscription_triggered();
        else if (chosen == group) ui->actionAdd_New_Group->trigger();
        if (ui->pages->currentWidget() == pageSubscriptions) rebuildSubscriptionsPage();
    });
    top->addWidget(addBtn, 0, Qt::AlignTop);
    subscriptionsBody->addLayout(top);
    subscriptionsBody->addSpacing(6);

    // Groups.
    subscriptionsBody->addWidget(SettingsPage::heading(tr("Groups"), body));
    auto *card = SettingsPage::newCard(body);
    auto *cl = static_cast<QVBoxLayout *>(card->layout());
    const auto order = repo->GetGroupsTabOrder();
    const bool canDelete = repo->GetAllGroupIds().size() > 1;
    bool first = true;
    for (int gid : order) {
        const auto group = repo->GetGroup(gid);
        if (group == nullptr) continue;
        if (!first) {
            SettingsPage::addCardSeparator(cl, 50);
        }
        first = false;
        const bool isSub = !group->url.isEmpty();
        const auto sc = ShellColors::from(qApp->palette());
        auto *row = new ListRow(Lucide::pixmap(isSub ? QStringLiteral("rss") : QStringLiteral("folders"), sc.accent, 20),
                                group->name.isEmpty() ? tr("Default") : group->name, groupDetail(*group), 58, true, QString(), card);
        const auto openOnHome = [this, gid] {
            Configs::dataManager->settingsRepo->current_group = gid;
            show_group(gid);
            ui->pages->setCurrentWidget(ui->pageHome);
            syncSidebar();
        };
        row->onClick = openOnHome;
        if (isSub) {
            auto *refresh = row->addButton(QStringLiteral("refresh-cw"), tr("Update now"));
            connect(refresh, &QToolButton::clicked, this, [this, gid] {
                Subscription::updater()->RefreshGroup(gid, nullptr, true);
            });
        }
        auto *edit = row->addButton(QStringLiteral("pencil"), tr("Edit"));
        connect(edit, &QToolButton::clicked, this, [this, gid] { editGroupEmbedded(gid); });
        auto *more = row->addButton(QStringLiteral("ellipsis"), tr("More"));
        connect(more, &QToolButton::clicked, this, [this, more, gid, isSub, canDelete, openOnHome] {
            const auto g = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (g == nullptr) return;
            QMenu menu(this);
            const QColor fg = palette().color(QPalette::WindowText);
            QAction *copy = nullptr;
            if (isSub) copy = menu.addAction(Lucide::icon(QStringLiteral("link"), fg, fg, 16), tr("Copy subscription link"));
            auto *open = menu.addAction(Lucide::icon(QStringLiteral("house"), fg, fg, 16), tr("Show configs"));
            menu.addSeparator();
            auto *del = menu.addAction(Lucide::icon(QStringLiteral("trash-2"), fg, fg, 16), tr("Delete"));
            del->setEnabled(canDelete);
            auto *chosen = menu.exec(more->mapToGlobal(QPoint(more->width() - menu.sizeHint().width(), more->height() + 2)));
            if (chosen == nullptr) return;
            if (chosen == copy) {
                QApplication::clipboard()->setText(g->url);
            } else if (chosen == open) {
                openOnHome();
            } else if (chosen == del) {
                if (QMessageBox::question(this, tr("Confirmation"), tr("Remove %1?").arg(g->name) + HopReferenceWarning(g->Profiles(), gid)) ==
                    QMessageBox::StandardButton::Yes) {
                    delete_group(gid, tr("Delete group"));
                }
            }
            if (ui->pages->currentWidget() == pageSubscriptions) rebuildSubscriptionsPage();
        });
        cl->addWidget(row);
    }
    subscriptionsBody->addWidget(card);

    // Settings that used to live in a tab of Basic Settings.
    auto *settings = new QAction(tr("Update interval, request options and notifications"), body);
    settings->setObjectName(QStringLiteral("menu_update_subscription"));
    connect(settings, &QAction::triggered, this, [this] { openSubscriptionSettings(); });
    subscriptionsBody->addSpacing(8);
    subscriptionsBody->addWidget(SettingsPage::heading(tr("Subscription settings"), body));
    subscriptionsBody->addWidget(SettingsPage::cardOf({settings}, body));
    subscriptionsBody->addStretch(1);
}
