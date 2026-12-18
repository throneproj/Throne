#include "include/ui/mainwindow.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QFrame>
#include <QGuiApplication>
#include <QInputDevice>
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
#include <QStyle>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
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

        void popUp(QWidget *anchorWidget) {
            anchor = anchorWidget;
            onTabBar = qobject_cast<QTabBar *>(anchorWidget) != nullptr;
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
            // Qt replays an outside press after closing the popup; a right press on the arrow that opened it would reopen it.
            if (!onTabBar && event->button() == Qt::RightButton && anchor != nullptr && !rect().contains(event->position().toPoint())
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
            int x;
            if (onTabBar) {
                x = anchor->isRightToLeft() ? qMin(topLeft.x(), anchorRight - width) : qMax(anchorRight - width, topLeft.x());
            } else {
                // A scroll arrow: hang from the end of the strip it sits at.
                const QWidget *strip = anchor->parentWidget();
                const bool atRightEnd = strip == nullptr || anchor->geometry().center().x() >= strip->width() / 2;
                x = atRightEnd ? anchorRight - width : topLeft.x();
            }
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

    // QTabBar's arrows only uncover the clipped rest of the next tab, often a few pixels. A second step follows whenever that
    // tab already shows more than half, so each step brings a whole tab in; the wheel anywhere on the strip takes the same steps.
    // A right-click on either arrow asks for the list of all groups.
    class GroupTabScroller : public QObject {
    public:
        GroupTabScroller(QTabWidget *tabWidget, std::function<void(QWidget *)> onListRequested)
            : QObject(tabWidget), tabs(tabWidget), bar(tabWidget->tabBar()), listRequested(std::move(onListRequested)) {
            back = bar->findChild<QToolButton *>(QStringLiteral("ScrollLeftButton"), Qt::FindDirectChildrenOnly);
            forward = bar->findChild<QToolButton *>(QStringLiteral("ScrollRightButton"), Qt::FindDirectChildrenOnly);
            for (QToolButton *button : {back, forward}) {
                if (button == nullptr) continue;
                // Otherwise the tab bar's group menu opens for whichever tab lies under the arrow.
                button->setContextMenuPolicy(Qt::PreventContextMenu);
                button->installEventFilter(this);
                // released always comes right before clicked, so it still sees the strip that QTabBar's own step starts from.
                connect(button, &QAbstractButton::released, this, [this, button] {
                    pending = extraStepNeeded(button == forward) ? button : nullptr;
                });
                connect(button, &QAbstractButton::clicked, this, [this, button] {
                    if (pending != button) return;
                    pending = nullptr;
                    emit button->clicked();
                });
            }
            bar->installEventFilter(this);
            tabs->installEventFilter(this);
        }

        void setArrowToolTip(const QString &tip) const {
            for (QToolButton *button : {back, forward}) {
                if (button != nullptr) button->setToolTip(tip);
            }
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            // On the press, not a context-menu event: Windows sends that on the release that closes the list, which would reopen it.
            if (event->type() == QEvent::MouseButtonPress && (watched == back || watched == forward)
                && static_cast<QMouseEvent *>(event)->button() == Qt::RightButton) {
                if (listRequested) listRequested(static_cast<QWidget *>(watched));
                return true;
            }
            if (event->type() != QEvent::Wheel || (watched != bar && watched != tabs)) return QObject::eventFilter(watched, event);
            auto *wheel = static_cast<QWheelEvent *>(event);
            if (watched == tabs) {
                // Wheel events the profile table leaves unhandled bubble up here too.
                QRect row = bar->geometry();
                if (const QWidget *corner = tabs->cornerWidget(Qt::TopRightCorner); corner != nullptr && corner->isVisible()) row |= corner->geometry();
                const int y = wheel->position().toPoint().y();
                if (y < row.top() || y > row.bottom()) return false;
            }
            const QPoint angle = wheel->angleDelta();
            const bool vertical = qAbs(angle.y()) >= qAbs(angle.x());
            // QTabBar scrolls a touchpad's horizontal swipe by pixels itself.
            if (const QInputDevice *device = wheel->device();
                !vertical && device != nullptr && device->capabilities().testFlag(QInputDevice::Capability::PixelScroll)) {
                return false;
            }
            wheel->accept();
            if (back == nullptr || forward == nullptr || back->isHidden()) {
                accumulated = 0;
                return true;
            }
            int delta = vertical ? angle.y() : angle.x();
            if (!vertical && bar->isRightToLeft()) delta = -delta;
            if (accumulated != 0 && (delta > 0) != (accumulated > 0)) accumulated = 0;
            accumulated += delta;
            for (; accumulated >= QWheelEvent::DefaultDeltasPerStep; accumulated -= QWheelEvent::DefaultDeltasPerStep) back->click();
            for (; accumulated <= -QWheelEvent::DefaultDeltasPerStep; accumulated += QWheelEvent::DefaultDeltasPerStep) forward->click();
            return true;
        }

    private:
        [[nodiscard]] QRect logical(const QRect &visual) const { return QStyle::visualRect(bar->layoutDirection(), bar->rect(), visual); }

        // QTabBarPrivate::normalizedScrollRect() as the arrows use it, in logical x: [first, end) between the arrows and any tear marks.
        [[nodiscard]] std::pair<int, int> visibleSpan(const QRect &firstTab, const QRect &lastTab) const {
            QStyleOptionTab option;
            option.initFrom(bar);
            option.shape = bar->shape();
            option.rect = bar->rect();
            const auto element = [&](QStyle::SubElement which) { return logical(bar->style()->subElementRect(which, &option, bar)); };
            const QRect leftArrow = element(QStyle::SE_TabBarScrollLeftButton);
            const QRect rightArrow = element(QStyle::SE_TabBarScrollRightButton);
            const int middle = bar->width() / 2;
            int first = 0;
            int end = bar->width();
            if (leftArrow.x() < middle && rightArrow.x() < middle) {
                first = rightArrow.right() + 1;
            } else if (leftArrow.x() >= middle && rightArrow.x() >= middle) {
                end = leftArrow.left();
            } else {
                first = leftArrow.right() + 1;
                end = rightArrow.left();
            }
            if (const QRect tear = element(QStyle::SE_TabBarTearIndicatorLeft); !tear.isNull() && firstTab.left() != first) first = tear.right() + 1;
            if (const QRect tear = element(QStyle::SE_TabBarTearIndicatorRight); !tear.isNull() && lastTab.right() + 1 != end) end = tear.left();
            return {first, end};
        }

        // Mirrors QTabBarPrivate::scrollTabs()'s pick of the tab it will bring into view.
        [[nodiscard]] bool extraStepNeeded(bool toEnd) const {
            if (back == nullptr || back->isHidden()) return false;
            QList<QRect> rects;
            for (int i = 0; i < bar->count(); ++i) {
                if (bar->isTabVisible(i)) rects << logical(bar->tabRect(i));
            }
            if (rects.size() < 2) return false;
            const auto [first, end] = visibleSpan(rects.first(), rects.last());
            if (toEnd) {
                for (qsizetype i = 0; i < rects.size(); ++i) {
                    const QRect &tab = rects.at(i);
                    if (tab.right() >= end && tab.left() > first) return i + 1 < rects.size() && 2 * (end - tab.left()) > tab.width();
                }
            } else {
                for (qsizetype i = rects.size() - 1; i >= 0; --i) {
                    const QRect &tab = rects.at(i);
                    if (tab.left() < first) return i > 0 && 2 * (tab.right() + 1 - first) > tab.width();
                }
            }
            return false;
        }

        QTabWidget *tabs;
        QTabBar *bar;
        std::function<void(QWidget *)> listRequested;
        QToolButton *back = nullptr;
        QToolButton *forward = nullptr;
        QToolButton *pending = nullptr;
        int accumulated = 0;
    };
}

void MainWindow::on_tabWidget_currentChanged(int index) {
    if (Configs::dataManager->settingsRepo->refreshing_group_list) return;
    const auto gid = tabIndex2GroupId(index);
    if (gid == Configs::dataManager->settingsRepo->current_group) return;
    show_group(gid);
}

QString MainWindow::groupTabToolTip(int gid) const {
    const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
    if (!group) return {};

    const auto &subInfo = group->sub_info;
    const bool subscription = !group->url.isEmpty();

    QStringList lines{QStringLiteral("<b>%1</b>").arg(group->name.toHtmlEscaped())};
    if (subscription) {
        if (!subInfo.title.isEmpty() && subInfo.title != group->name) {
            lines << tr("Provider: %1").arg(subInfo.title.toHtmlEscaped());
        }
        lines << QStringLiteral("<span style='opacity:0.8;'>%1</span>").arg(tr("Type: Subscription"));
    }
    lines << tr("Profiles: %1").arg(group->Profiles().size());

    QString announcement;
    if (subscription) {
        if (group->sub_last_update > 0) {
            lines << QStringLiteral("%1: %2").arg(tr("Last updated"), DisplayTime(group->sub_last_update, QLocale::ShortFormat));
        }
        if (const auto plan = Subscription::ResolveAutoUpdate(*group); plan.interval > 0) {
            lines << tr("Auto-update: every %1").arg(Stats::HumanizeDuration(plan.interval));
        }
        if (subInfo.has_quota) {
            lines << QStringLiteral("%1: %2").arg(tr("Used"), QuotaSize(subInfo.used()));
            if (subInfo.total > 0) {
                lines << QStringLiteral("%1: %2 (%3: %4)").arg(
                    tr("Total"), QuotaSize(subInfo.total), tr("Remaining"), QuotaSize(subInfo.remaining()));
            }
        }
        if (subInfo.expire > 0) {
            lines << QStringLiteral("%1: %2").arg(tr("Expires"), DisplayTime(subInfo.expire, QLocale::ShortFormat));
        }
        if (subInfo.refill > 0) {
            lines << tr("Traffic resets on %1").arg(DisplayTime(subInfo.refill, QLocale::ShortFormat));
        }
        if (!subInfo.support_url.isEmpty()) {
            lines << QStringLiteral("%1: %2").arg(tr("Support"), subInfo.support_url.toHtmlEscaped());
        }
        if (!subInfo.web_url.isEmpty()) {
            lines << QStringLiteral("%1: %2").arg(tr("Portal"), subInfo.web_url.toHtmlEscaped());
        }
        if (const QString announce = subInfo.announce.trimmed(); !announce.isEmpty()) {
            announcement = QStringLiteral("<hr><b>%1:</b>%2").arg(tr("Announcement"), Qt::convertFromPlainText(announce, Qt::WhiteSpaceNormal));
        }
    }
    return QStringLiteral("<div style='max-width:320px;line-height:1.3;'>%1%2</div>").arg(lines.join(QStringLiteral("<br>")), announcement);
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
}

void MainWindow::setup_group_tab_scrolling() {
    auto *scroller = new GroupTabScroller(ui->tabWidget, [this](QWidget *arrow) { show_group_list(arrow); });
    const auto syncTip = [this, scroller] {
        const QString keys = ui->actionGo_to_Group->shortcut().toString(QKeySequence::NativeText);
        const QString tip = tr("Right-click for all groups");
        scroller->setArrowToolTip(keys.isEmpty() ? tip : QString("%1 (%2)").arg(tip, keys));
    };
    syncTip();
    connect(ui->actionGo_to_Group, &QAction::changed, scroller, syncTip);
}

void MainWindow::show_group_list(QWidget *anchor) {
    auto *popup = new GroupJumpPopup(this, Configs::dataManager->settingsRepo->current_group, [this](int gid) {
        if (!Configs::dataManager->groupsRepo->GetGroupsTabOrder().contains(gid)) return;
        ui->tabWidget->setCurrentIndex(groupId2TabIndex(gid));
    });
    popup->popUp(anchor != nullptr ? anchor : ui->tabWidget->tabBar());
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
