#include "include/ui/mainwindow.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QFrame>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodQueryEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QTabBar>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>
#include <utility>

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/database/GroupsRepo.h"
#include "include/engine/services/GroupService.h"
#include "include/ui/group/dialog_edit_group.h"
#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/engine/tests/TestRunner.h"
#include "include/ui/stats/dialog_endpoint_details.h"
#include "include/ui/utils/ProfilesTableFilterHeader.h"
#include "include/global/Utils.hpp"

namespace {
    constexpr int groupJumpGidRole = Qt::UserRole + 1;
    constexpr int groupJumpMaxRows = 16;
    constexpr int groupJumpMinWidth = 220;
    constexpr int groupJumpMaxWidth = 420;

    class GroupJumpPopup : public QFrame {
    public:
        GroupJumpPopup(QWidget *parent, int currentGroup, std::function<void(int)> onPick)
            : QFrame(parent, Qt::Popup), currentGid(currentGroup), pick(std::move(onPick)) {
            setAttribute(Qt::WA_DeleteOnClose);
            setFrameShape(QFrame::StyledPanel);

            auto *layout = new QVBoxLayout(this);
            layout->setContentsMargins(6, 6, 6, 6);
            layout->setSpacing(4);
            search = new QLineEdit(this);
            search->setPlaceholderText(MainWindow::tr("Filter groups"));
            search->setClearButtonEnabled(true);
            search->installEventFilter(this);
            layout->addWidget(search);

            model = new QStandardItemModel(this);
            for (const int gid : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
                const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
                if (group == nullptr) continue;
                auto *item = new QStandardItem(group->name);
                item->setData(gid, groupJumpGidRole);
                item->setEditable(false);
                model->appendRow(item);
            }
            proxy = new QSortFilterProxyModel(this);
            proxy->setSourceModel(model);
            proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

            list = new QListView(this);
            list->setModel(proxy);
            list->setFrameShape(QFrame::NoFrame);
            list->setFocusPolicy(Qt::NoFocus);
            list->setUniformItemSizes(true);
            list->setEditTriggers(QAbstractItemView::NoEditTriggers);
            list->setSelectionMode(QAbstractItemView::SingleSelection);
            list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            layout->addWidget(list, 1);

            connect(search, &QLineEdit::textChanged, this, [this](const QString &text) {
                const QModelIndex selected = list->currentIndex();
                const int keep = selected.isValid() ? selected.data(groupJumpGidRole).toInt() : currentGid;
                proxy->setFilterFixedString(text.trimmed());
                fit();
                selectGroup(keep, QAbstractItemView::EnsureVisible);
                syncInputMethod(Qt::ImQueryInput);
            });
            connect(search, &QLineEdit::cursorPositionChanged, this, [this] { syncInputMethod(Qt::ImQueryInput); });
            connect(list, &QListView::clicked, this, [this](const QModelIndex &index) { activate(index); });
        }

        void popUp(QWidget *anchorWidget, bool belowTabBar) {
            anchor = anchorWidget;
            onTabBar = belowTabBar;
            imeHost = anchorWidget->window()->focusWidget();
            if (imeHost == nullptr) {
                imeHost = anchorWidget;
                anchorWidget->setFocus(Qt::OtherFocusReason);
            }

            ensurePolished();
            rowHeight = model->rowCount() > 0 ? list->sizeHintForRow(0) : fontMetrics().height() + 6;
            list->setMinimumHeight(rowHeight + 2 * list->frameWidth());
            const QMargins margins = layout()->contentsMargins();
            const int scrollBar = model->rowCount() > groupJumpMaxRows ? list->verticalScrollBar()->sizeHint().width() : 0;
            const int chrome = scrollBar + 2 * list->frameWidth() + margins.left() + margins.right() + 2 * frameWidth();
            popupWidth = qBound(groupJumpMinWidth, list->sizeHintForColumn(0) + chrome, groupJumpMaxWidth);

            fit();
            show();
            selectGroup(currentGid, QAbstractItemView::PositionAtCenter);
            search->setFocus(Qt::PopupFocusReason);
            bridgeInputMethod(true);
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (bridged && watched == imeHost.data()) {
                if (event->type() == QEvent::InputMethod) {
                    QCoreApplication::sendEvent(search, event);
                    syncInputMethod(Qt::ImQueryInput);
                    return true;
                }
                if (event->type() == QEvent::InputMethodQuery) {
                    auto *query = static_cast<QInputMethodQueryEvent *>(event);
                    QCoreApplication::sendEvent(search, query);
                    for (const auto rectQuery : {Qt::ImCursorRectangle, Qt::ImAnchorRectangle, Qt::ImInputItemClipRectangle}) {
                        if (query->queries().testFlag(rectQuery)) query->setValue(rectQuery, toInputItem(query->value(rectQuery).toRectF()));
                    }
                    return true;
                }
            }
            if (watched == search && event->type() == QEvent::KeyPress) {
                switch (static_cast<QKeyEvent *>(event)->key()) {
                    case Qt::Key_Up:
                    case Qt::Key_Down:
                    case Qt::Key_PageUp:
                    case Qt::Key_PageDown:
                        QCoreApplication::sendEvent(list, event);
                        return true;
                    case Qt::Key_Return:
                    case Qt::Key_Enter:
                        activate(list->currentIndex());
                        return true;
                    case Qt::Key_Escape:
                        close();
                        return true;
                    default:
                        break;
                }
            }
            return QFrame::eventFilter(watched, event);
        }

        void mousePressEvent(QMouseEvent *event) override {
            // Qt replays an outside press after closing the popup; on the corner button that would reopen it.
            if (!onTabBar && anchor != nullptr && !rect().contains(event->position().toPoint())
                && anchor->rect().contains(anchor->mapFromGlobal(event->globalPosition().toPoint()))) {
                setAttribute(Qt::WA_NoMouseReplay);
            }
            QFrame::mousePressEvent(event);
        }

        void hideEvent(QHideEvent *event) override {
            bridgeInputMethod(false);
            QFrame::hideEvent(event);
        }

    private:
        // A popup never becomes the focus window, so input methods compose into the main window's focus widget; relay that to the filter.
        void bridgeInputMethod(bool on) {
            if (imeHost == nullptr || bridged == on) return;
            bridged = on;
            if (on) {
                hostTookInput = imeHost->testAttribute(Qt::WA_InputMethodEnabled);
                imeHost->installEventFilter(this);
                imeHost->setAttribute(Qt::WA_InputMethodEnabled);
                syncInputMethod(Qt::ImQueryAll);
            } else {
                imeHost->removeEventFilter(this);
                imeHost->setAttribute(Qt::WA_InputMethodEnabled, hostTookInput);
            }
        }

        void syncInputMethod(Qt::InputMethodQueries queries) const {
            if (bridged && imeHost != nullptr && QGuiApplication::focusObject() == imeHost.data()) QGuiApplication::inputMethod()->update(queries);
        }

        // Input methods apply the item transform in the host's window coordinates, but the filter's focus-in set it from the popup.
        [[nodiscard]] QRectF toInputItem(const QRectF &rect) const {
            if (!rect.isValid() || imeHost == nullptr) return rect;
            const QPointF inWindow = imeHost->window()->mapFromGlobal(search->mapToGlobal(rect.topLeft()));
            return QGuiApplication::inputMethod()->inputItemTransform().inverted().mapRect(QRectF(inWindow, rect.size()));
        }

        void selectGroup(int gid, QAbstractItemView::ScrollHint hint) {
            QModelIndex target = proxy->index(0, 0);
            for (int row = 0; row < proxy->rowCount(); ++row) {
                if (const QModelIndex index = proxy->index(row, 0); index.data(groupJumpGidRole).toInt() == gid) {
                    target = index;
                    break;
                }
            }
            list->setCurrentIndex(target);
            if (target.isValid()) list->scrollTo(target, hint);
        }

        void activate(const QModelIndex &index) {
            if (!index.isValid()) return;
            const int gid = index.data(groupJumpGidRole).toInt();
            const auto callback = pick;
            close();
            if (callback) callback(gid);
        }

        void fit() {
            if (anchor == nullptr) return;
            const QRect avail = anchor->screen()->availableGeometry();
            const QMargins margins = layout()->contentsMargins();
            const int rows = qBound(1, proxy->rowCount(), groupJumpMaxRows);
            int height = margins.top() + margins.bottom() + layout()->spacing() + search->sizeHint().height() + 2 * frameWidth()
                         + rows * rowHeight + 2 * list->frameWidth();
            const QPoint topLeft = anchor->mapToGlobal(QPoint(0, 0));
            const int spaceBelow = avail.bottom() + 1 - (topLeft.y() + anchor->height());
            const int spaceAbove = topLeft.y() - avail.top();
            if (!placed) {
                above = height > spaceBelow && spaceAbove > spaceBelow;
                placed = true;
            }
            height = qMin(height, above ? spaceAbove : spaceBelow);
            const int width = qMin(popupWidth, avail.width());
            const int anchorRight = topLeft.x() + anchor->width();
            const bool rtl = anchor->isRightToLeft();
            int x = rtl ? topLeft.x() : anchorRight - width;
            if (onTabBar) x = rtl ? qMin(x, anchorRight - width) : qMax(x, topLeft.x());
            x = qMax(avail.left(), qMin(x, avail.right() + 1 - width));
            const int y = above ? topLeft.y() - height : topLeft.y() + anchor->height();
            setGeometry(x, y, width, height);
        }

        QPointer<QWidget> anchor;
        QPointer<QWidget> imeHost;
        int currentGid = -1;
        std::function<void(int)> pick;
        QLineEdit *search = nullptr;
        QStandardItemModel *model = nullptr;
        QSortFilterProxyModel *proxy = nullptr;
        QListView *list = nullptr;
        int rowHeight = 0;
        int popupWidth = groupJumpMinWidth;
        bool onTabBar = false;
        bool placed = false;
        bool above = false;
        bool bridged = false;
        bool hostTookInput = false;
    };
}

void MainWindow::on_tabWidget_currentChanged(int index) {
    if (Configs::dataManager->settingsRepo->refreshing_group_list) return;
    const auto gid = tabIndex2GroupId(index);
    if (gid == Configs::dataManager->settingsRepo->current_group) return;
    show_group(gid);
}

void MainWindow::updateTabToolTip(int gid) {
    int tabIdx = -1;
    for (int i = 0; i < ui->tabWidget->count(); i++) {
        if (ui->tabWidget->tabBar()->tabData(i).toInt() == gid) {
            tabIdx = i;
            break;
        }
    }
    if (tabIdx < 0) return;
    auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
    if (!group) return;

    const auto &subInfo = group->sub_info;

    if (group->url.isEmpty()) {
        ui->tabWidget->setTabToolTip(tabIdx, Qt::convertFromPlainText(group->name));
    } else {
        QString html = QStringLiteral("<div style='max-width:320px;line-height:1.3;'>");
        html += QStringLiteral("<b>%1</b><br>").arg(group->name.toHtmlEscaped());
        if (!subInfo.title.isEmpty() && subInfo.title != group->name) {
            html += tr("Provider: %1").arg(subInfo.title.toHtmlEscaped()) + QStringLiteral("<br>");
        }
        html += QStringLiteral("<span style='opacity:0.8;'>%1</span><br>").arg(tr("Type: Subscription"));

        if (group->sub_last_update > 0) {
            html += QStringLiteral("%1: %2<br>").arg(tr("Last updated"), DisplayTime(group->sub_last_update, QLocale::ShortFormat));
        }
        if (const auto plan = Subscription::ResolveAutoUpdate(*group); plan.interval > 0) {
            html += tr("Auto-update: every %1").arg(Stats::HumanizeDuration(plan.interval)) + QStringLiteral("<br>");
        }
        if (subInfo.has_quota) {
            html += QStringLiteral("%1: %2<br>").arg(tr("Used"), QuotaSize(subInfo.used()));
            if (subInfo.total > 0) {
                html += QStringLiteral("%1: %2 (%3: %4)<br>").arg(
                    tr("Total"), QuotaSize(subInfo.total), tr("Remaining"), QuotaSize(subInfo.remaining()));
            }
        }
        if (subInfo.expire > 0) {
            html += QStringLiteral("%1: %2<br>").arg(tr("Expires"), DisplayTime(subInfo.expire, QLocale::ShortFormat));
        }
        if (subInfo.refill > 0) {
            html += tr("Traffic resets on %1").arg(DisplayTime(subInfo.refill, QLocale::ShortFormat)) + QStringLiteral("<br>");
        }
        if (!subInfo.support_url.isEmpty()) {
            html += QStringLiteral("%1: %2<br>").arg(tr("Support"), subInfo.support_url.toHtmlEscaped());
        }
        if (!subInfo.web_url.isEmpty()) {
            html += QStringLiteral("%1: %2<br>").arg(tr("Portal"), subInfo.web_url.toHtmlEscaped());
        }
        if (const QString announce = subInfo.announce.trimmed(); !announce.isEmpty()) {
            html += QStringLiteral("<hr><b>%1:</b>%2").arg(tr("Announcement"), Qt::convertFromPlainText(announce, Qt::WhiteSpaceNormal));
        }
        html += QStringLiteral("</div>");
        ui->tabWidget->setTabToolTip(tabIdx, html);
    }
}

void MainWindow::show_group(int gid) {
    if (Configs::dataManager->settingsRepo->refreshing_group) return;
    Configs::dataManager->settingsRepo->refreshing_group = true;

    const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
    if (group == nullptr) {
        MessageBoxWarning(tr("Error"), QString("No such group: %1").arg(gid));
        Configs::dataManager->settingsRepo->refreshing_group = false;
        return;
    }

    if (Configs::dataManager->settingsRepo->current_group != gid) {
        saveProfileFocusState();
        if (auto lastGroup = Configs::dataManager->groupsRepo->CurrentGroup()) {
            lastGroup->scroll_last_profile = ui->profilesTableView->firstVisibleRow();
            Configs::dataManager->groupsRepo->SaveView(lastGroup);
        }
        Configs::dataManager->settingsRepo->current_group = gid;
        Configs::dataManager->settingsRepo->Save();
    }

    ui->tabWidget->widget(groupId2TabIndex(gid))->layout()->addWidget(ui->profilesTableView);

    auto *filterHeader = dynamic_cast<ProfilesTableFilterHeader*>(ui->profilesTableView->horizontalHeader());
    if (filterHeader != nullptr) {
        filterHeader->setGroup(group);
    }

    updateTabToolTip(gid);

    refresh_proxy_list({}, true);

    // scroll_last_profile came from firstVisibleRow(), so it is a proxy row.
    const int rowCount = profilesFilterModel->rowCount();
    int targetRow = group->scroll_last_profile;
    if (targetRow >= rowCount && rowCount > 0) targetRow = rowCount - 1;
    QTimer::singleShot(0, ui->profilesTableView, [=, this]() {
        if (targetRow >= 0) {
            if (QModelIndex idx = profilesFilterModel->index(targetRow, 0); idx.isValid()) {
                ui->profilesTableView->scrollTo(idx, QAbstractItemView::PositionAtTop);
            }
        }
        refresh_proxy_list_column_size();
    });

    Configs::dataManager->settingsRepo->refreshing_group = false;
}

void MainWindow::refresh_groups() {
    Configs::dataManager->settingsRepo->refreshing_group_list = true;

    for (int i = ui->tabWidget->count() - 1; i > 0; i--) {
        auto *page = ui->tabWidget->widget(i);
        ui->tabWidget->removeTab(i);
        // The table lives in its group's page; show_group() below moves it into the rebuilt one.
        if (page->isAncestorOf(ui->profilesTableView)) ui->tabWidget->widget(0)->layout()->addWidget(ui->profilesTableView);
        delete page;
    }

    int index = 0;
    for (const auto &gid: Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (index == 0) {
            ui->tabWidget->setTabText(0, group->name);
        } else {
            auto widget2 = new QWidget();
            auto layout2 = new QVBoxLayout();
            layout2->setContentsMargins(QMargins());
            layout2->setSpacing(0);
            widget2->setLayout(layout2);
            ui->tabWidget->addTab(widget2, group->name);
        }
        ui->tabWidget->tabBar()->setTabData(index, gid);
        updateTabToolTip(gid);
        index++;
    }

    if (Configs::dataManager->groupsRepo->CurrentGroup() == nullptr) {
        Configs::dataManager->settingsRepo->current_group = -1;
        ui->tabWidget->setCurrentIndex(groupId2TabIndex(0));
        const auto tabOrder = Configs::dataManager->groupsRepo->GetGroupsTabOrder();
        show_group(tabOrder.count() > 0 ? tabOrder.first() : 0);
    } else {
        ui->tabWidget->setCurrentIndex(groupId2TabIndex(Configs::dataManager->settingsRepo->current_group));
        show_group(Configs::dataManager->settingsRepo->current_group);
    }

    Configs::dataManager->settingsRepo->refreshing_group_list = false;
    QTimer::singleShot(0, this, [this] { refresh_group_list_button(); });
}

void MainWindow::refresh_group_list_button() {
    if (groupListButton == nullptr) return;
    const QTabBar *bar = ui->tabWidget->tabBar();
    groupListButton->setVisible(bar->sizeHint().width() > bar->width());
}

void MainWindow::show_group_list() {
    const bool onButton = groupListButton != nullptr && groupListButton->isVisible();
    auto *popup = new GroupJumpPopup(this, Configs::dataManager->settingsRepo->current_group, [this](int gid) {
        if (!Configs::dataManager->groupsRepo->GetGroupsTabOrder().contains(gid)) return;
        ui->tabWidget->setCurrentIndex(groupId2TabIndex(gid));
    });
    popup->popUp(onButton ? static_cast<QWidget *>(groupListButton) : ui->tabWidget->tabBar(), !onButton);
}

// The strip right of the last tab belongs to the tabWidget, not the tab bar.
void MainWindow::on_tabWidget_customContextMenuRequested(const QPoint &p) {
    show_group_tab_menu(ui->tabWidget->tabBar()->mapFrom(ui->tabWidget, p));
}

void MainWindow::show_group_tab_menu(const QPoint &p) {
    const int clickedIndex = ui->tabWidget->tabBar()->tabAt(p);
    const QPoint globalPos = ui->tabWidget->tabBar()->mapToGlobal(p);
    if (clickedIndex == -1) {
        QMenu menu(this);
        menu.addAction(ui->actionAdd_New_Group);
        menu.addAction(ui->menu_manage_groups);
        menu.exec(globalPos);
        return;
    }

    // Every Groups menu action works on the current group, so the clicked tab becomes current first.
    ui->tabWidget->setCurrentIndex(clickedIndex);
    ui->menuTesting->exec(globalPos);
}

void MainWindow::delete_group(int gid, const QString &title) {
    // Checked before the stop, so a refused delete leaves the running profile alone.
    if (const auto refusal = Engine::GroupService::CheckDelete(gid)) {
        MessageBoxWarning(title, GroupDeleteRefusalText(*refusal));
        return;
    }
    if (const auto running = runningSnapshot(); running != nullptr && running->gid == gid) profile_stop(false, true, false);
    if (const auto refusal = Engine::GroupService::Delete(gid)) MessageBoxWarning(title, GroupDeleteRefusalText(*refusal));
}
