#include "include/ui/utils/ProfilesTableView.h"
#include "include/ui/utils/ProfilesTableMotion.h"
#include "include/ui/utils/ProfilesTableVerticalHeader.h"
#include "include/ui/utils/ProfilesTableFilterHeader.h"
#include "include/ui/utils/ProfilesFilterProxyModel.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ServiceIcons.h"
#include "include/ui/utils/ItemViewFit.h"
#include "include/ui/setting/ThemeManager.hpp"
#include <QApplication>
#include <QContextMenuEvent>
#include <QDragMoveEvent>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QPaintEvent>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QToolTip>

namespace {
    constexpr int kProfilesTableServiceIconSize = 16;
    constexpr int kRowHeight = 24;
    constexpr int kLinedRowHeight = 28; // in the Throne theme, the line below included
    constexpr char16_t kUploadArrow = u'↑';

    QList<ServiceIcons::Item> profilesTableServiceItems(const QModelIndex &index) {
        if (index.column() != ProfilesTableModel::ColExitIP) return {};
        return index.data(ProfilesTableModel::ServiceItemsRole).value<QList<ServiceIcons::Item>>();
    }

    QStyle *profilesTableCellStyle(const QStyleOptionViewItem &option) {
        return option.widget != nullptr ? option.widget->style() : QApplication::style();
    }

    QRect profilesTableServiceArea(const QStyleOptionViewItem &cell) {
        return profilesTableCellStyle(cell)->subElementRect(QStyle::SE_ItemViewItemDecoration, &cell, cell.widget);
    }

    QPalette::ColorRole profilesTableInkRole(const QStyleOptionViewItem &cell) {
        return cell.state & QStyle::State_Selected && !themeManager()->softTableSelection() ? QPalette::HighlightedText : QPalette::Text;
    }

    // QStyleSheetStyle drops Qt::BackgroundRole once a sheet's ::item rule draws, as the feiyang themes' does.
    class RowBackgroundDelegate : public QStyledItemDelegate {
    public:
        RowBackgroundDelegate(const ProfilesTableMotion *motion, QObject *parent)
            : QStyledItemDelegate(parent), m_motion(motion) {}

        void paint(QPainter *painter, const QStyleOptionViewItem &viewOption, const QModelIndex &index) const override {
            QStyleOptionViewItem option(viewOption);
            if (themeManager()->look() != nullptr) {
                option.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver | QStyle::State_HasFocus);
                // The row itself shows these, except in the picture of a dragged one, which has none behind it.
                if (const auto *view = qobject_cast<const QTableView *>(option.widget); view && !view->viewport()->testAttribute(Qt::WA_WState_InPaintEvent)) {
                    const QPaintDevice *picture = painter->device();
                    painter->save();
                    painter->setClipRect(option.rect, Qt::IntersectClip);
                    ThronePaint::fillRounded(painter, QRectF(0, option.rect.top(), picture->width() / picture->devicePixelRatioF(), option.rect.height()),
                                             ThronePaint::kFillRadius, m_motion->rowFill(index.row()));
                    painter->restore();
                }
                option.rect.setHeight(option.rect.height() - ThronePaint::kLineRoom);
            }
            if (m_motion->paintsCells()) {
                paintMoving(painter, option, index);
                return;
            }
            if (const QVariant fill = index.data(Qt::BackgroundRole); fill.canConvert<QBrush>()) {
                painter->fillRect(option.rect, qvariant_cast<QBrush>(fill));
            }
            if (const auto items = profilesTableServiceItems(index); !items.isEmpty()) {
                paintWithServices(painter, option, index, items);
            } else if (!paintSpeed(painter, option, index)) {
                QStyledItemDelegate::paint(painter, option, index);
            }
            paintPinnedEnd(painter, option, index);
        }

        QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
            const auto items = profilesTableServiceItems(index);
            QStyleOptionViewItem cell(option);
            if (items.isEmpty()) initStyleOption(&cell, index);
            else cell = serviceCell(option, index, items.size());
            return ItemViewFit::SizeHint(cell);
        }

        bool helpEvent(QHelpEvent *event, QAbstractItemView *view, const QStyleOptionViewItem &option, const QModelIndex &index) override {
            if (event != nullptr && view != nullptr && event->type() == QEvent::ToolTip) {
                const auto items = profilesTableServiceItems(index);
                const auto icons = items.isEmpty() ? QList<QRect>()
                                                   : ServiceIcons::StripRects(profilesTableServiceArea(serviceCell(option, index, items.size())),
                                                                              items.size(), kProfilesTableServiceIconSize);
                for (qsizetype i = 0; i < items.size(); ++i) {
                    if (!icons[i].contains(event->pos())) continue;
                    // The viewport gets the mouse moves that hide the tip once the pointer leaves the icon.
                    QToolTip::showText(event->globalPos(), items[i].toolTip, view->viewport(), icons[i]);
                    return true;
                }
            }
            return QStyledItemDelegate::helpEvent(event, view, option, index);
        }

    protected:
        // Also feeds sizeHint and the column fit, so it changes no text: pending cells blank theirs in paint.
        void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
            if (!m_motion->looksFading()) {
                QStyledItemDelegate::initStyleOption(option, index);
                return;
            }
            // Read before the base copies ForegroundRole into Text.
            const QColor viewText = option->palette.color(QPalette::Text);
            QStyledItemDelegate::initStyleOption(option, index);
            const qreal look = m_motion->fadingLook(index.data(ProfilesTableModel::ProfileIdRole).toInt());
            if (look < 0) return;
            const QVariant idle = index.data(ProfilesTableModel::IdleForegroundRole);
            const QVariant running = index.data(ProfilesTableModel::RunningForegroundRole);
            option->palette.setColor(QPalette::Text, ProfilesTableMotion::mixed(idle.isValid() ? idle.value<QColor>() : viewText,
                                                                                running.isValid() ? running.value<QColor>() : viewText, look));
        }

    private:
        void paintMoving(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
            const auto state = m_motion->cellState(index.data(ProfilesTableModel::ProfileIdRole).toInt(), index.column());
            const ThemeTokens &tokens = themeManager()->tokens;
            if (state.look >= 0 && tokens.runningRow.isValid()) {
                // On a stylesheet theme the running fill fades over the row's own.
                if (index.data(ProfilesTableModel::PinnedRole).toBool()) painter->fillRect(option.rect, tokens.pinnedRow);
                if (state.look > 0) {
                    painter->fillRect(option.rect, ProfilesTableMotion::withAlpha(tokens.runningRow, tokens.runningRow.alphaF() * state.look));
                }
            } else if (const QVariant fill = index.data(Qt::BackgroundRole); fill.canConvert<QBrush>()) {
                painter->fillRect(option.rect, qvariant_cast<QBrush>(fill));
            }
            if (state.flash >= 0) {
                const QVariant color = index.data(Qt::ForegroundRole);
                const qreal fade = 1 - state.flash;
                const QColor light = ProfilesTableMotion::withAlpha(color.isValid() ? color.value<QColor>() : tokens.accent, 0.32 * fade * fade);
                if (themeManager()->look() == nullptr) painter->fillRect(option.rect, light);
                else ThronePaint::fillRounded(painter, ThronePaint::cellFace(painter, option.rect.adjusted(0, 0, 0, ThronePaint::kLineRoom)), ThronePaint::kCellRadius, light);
            }
            if (state.pending) {
                QStyleOptionViewItem cell(option);
                initStyleOption(&cell, index);
                cell.text.clear();
                profilesTableCellStyle(option)->drawControl(QStyle::CE_ItemViewItem, &cell, painter, option.widget);
                // The view's own text colour: initStyleOption put the latency colour into the cell's.
                const QColor ink = option.palette.color(profilesTableInkRole(option));
                ProfilesTableMotion::paintSpinner(painter, ProfilesTableMotion::spinnerCenter(option.rect), m_motion->spinnerAngle(),
                                                  ProfilesTableMotion::withAlpha(ink, ink.alphaF() * 0.6));
            } else if (const auto items = profilesTableServiceItems(index); !items.isEmpty()) {
                paintWithServices(painter, option, index, items);
            } else if (!paintSpeed(painter, option, index)) {
                if (state.flash < 0) {
                    QStyledItemDelegate::paint(painter, option, index);
                } else {
                    // A fresh result fades in over the flash's first quarter.
                    QStyleOptionViewItem cell(option);
                    initStyleOption(&cell, index);
                    const qreal hidden = 1 - std::min<qreal>(1, state.flash / 0.25);
                    const qreal reveal = 1 - hidden * hidden * hidden;
                    for (const QPalette::ColorRole role : {QPalette::Text, QPalette::HighlightedText}) {
                        const QColor ink = cell.palette.color(role);
                        cell.palette.setColor(role, ProfilesTableMotion::withAlpha(ink, ink.alphaF() * reveal));
                    }
                    profilesTableCellStyle(option)->drawControl(QStyle::CE_ItemViewItem, &cell, painter, option.widget);
                }
            }
            paintPinnedEnd(painter, option, index);
        }

        static void paintPinnedEnd(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) {
            if (themeManager()->look() != nullptr || !ProfilesTableModel::endsPinnedBlock(index)) return;
            painter->fillRect(QRect(option.rect.left(), option.rect.bottom() - 1, option.rect.width(), 2), themeManager()->tokens.muted);
        }

        // The strip rides as an empty trailing decoration, so the style lays out, aligns and elides the text in what is left.
        QStyleOptionViewItem serviceCell(const QStyleOptionViewItem &option, const QModelIndex &index, qsizetype count) const {
            QStyleOptionViewItem cell(option);
            initStyleOption(&cell, index);
            cell.features |= QStyleOptionViewItem::HasDecoration;
            cell.icon = QIcon();
            cell.decorationPosition = QStyleOptionViewItem::Right;
            cell.decorationAlignment = Qt::AlignCenter;
            cell.decorationSize = QSize(ServiceIcons::StripWidth(count, kProfilesTableServiceIconSize), kProfilesTableServiceIconSize);
            return cell;
        }

        // The selection and hover panel still spans the whole cell: only the text gives way to the icons.
        void paintWithServices(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index,
                               const QList<ServiceIcons::Item> &items) const {
            const QStyleOptionViewItem cell = serviceCell(option, index, items.size());
            profilesTableCellStyle(option)->drawControl(QStyle::CE_ItemViewItem, &cell, painter, option.widget);

            const auto group = !(option.state & QStyle::State_Enabled) ? QPalette::Disabled
                               : option.state & QStyle::State_Active   ? QPalette::Active
                                                                       : QPalette::Inactive;
            painter->save();
            painter->setClipRect(option.rect, Qt::IntersectClip);
            ServiceIcons::PaintStrip(painter, profilesTableServiceArea(cell), items, kProfilesTableServiceIconSize,
                                     option.palette.color(group, profilesTableInkRole(option)));
            painter->restore();
        }

        // Download and upload wear the speed test panel's colours; a selected row keeps the style's text colour, as Latency does.
        bool paintSpeed(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
            if (index.column() != ProfilesTableModel::ColSpeed || option.state & QStyle::State_Selected) return false;
            QStyleOptionViewItem cell(option);
            initStyleOption(&cell, index);
            const QString text = cell.text;
            if (text.isEmpty()) return false;
            const QWidget *widget = option.widget;
            QStyle *style = profilesTableCellStyle(option);
            const int textMargin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, widget) + 1;
            const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &cell, widget).adjusted(textMargin, 0, -textMargin, 0);
            const QFontMetrics metrics = cell.fontMetrics;
            const QString shown = metrics.elidedText(text, cell.textElideMode, qMax(0, textRect.width()));
            cell.text.clear();
            style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, widget);

            const ThemeTokens &tokens = themeManager()->tokens;
            const QVariant fill = index.data(Qt::BackgroundRole);
            const QColor backdrop = fill.canConvert<QBrush>() ? qvariant_cast<QBrush>(fill).color() : QColor();
            const auto runColor = [&](const QString &run, const QColor &color) {
                const QColor base = run.mid(1).trimmed() == QLatin1String("N/A") ? tokens.muted : color;
                return backdrop.isValid() && backdrop.alpha() == 255 ? ContrastSeparated(base, backdrop, 4.0) : base;
            };
            const qsizetype upAt = text.indexOf(kUploadArrow);
            const QColor downColor = runColor(upAt < 0 ? text : text.left(upAt), tokens.info);
            const QColor upColor = runColor(upAt < 0 ? QString() : text.mid(upAt), tokens.success);
            qsizetype split = shown.indexOf(kUploadArrow);
            if (split < 0) split = upAt == 0 ? 0 : shown.size();

            const QRect area = QStyle::alignedRect(cell.direction, cell.displayAlignment,
                                                   QSize(metrics.horizontalAdvance(shown), metrics.height()), textRect);
            painter->save();
            painter->setClipRect(option.rect, Qt::IntersectClip);
            painter->setFont(cell.font);
            painter->setLayoutDirection(Qt::LeftToRight);
            int x = area.left();
            for (const auto &[run, color] : {std::pair{shown.left(split), downColor}, std::pair{shown.mid(split), upColor}}) {
                painter->setPen(color);
                painter->drawText(QPoint(x, area.top() + metrics.ascent()), run);
                x += metrics.horizontalAdvance(run);
            }
            painter->restore();
            return true;
        }

        const ProfilesTableMotion *m_motion;
    };
}

ProfilesTableView::ProfilesTableView(QWidget *parent)
    : QTableView(parent) {
    setDragDropMode(InternalMove);
    setDropIndicatorShown(true);
    setSelectionBehavior(SelectRows);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDefaultDropAction(Qt::MoveAction);
    m_motion = new ProfilesTableMotion(this);
    setItemDelegate(new RowBackgroundDelegate(m_motion, this));

    m_verticalHeader = new ProfilesTableVerticalHeader(this);
    m_verticalHeader->setMotion(m_motion);
    setVerticalHeader(m_verticalHeader);
    m_filterHeader = new ProfilesTableFilterHeader(this);
    setHorizontalHeader(m_filterHeader);
}

ProfilesTableView::~ProfilesTableView() {
    // It calls back into the view and its headers, so it goes before they do.
    m_verticalHeader->setMotion(nullptr);
    delete m_motion;
    m_motion = nullptr;
}

void ProfilesTableView::setModel(QAbstractItemModel *model) {
    QTableView::setModel(model);
    m_filterProxy = qobject_cast<ProfilesFilterProxyModel*>(model);
    auto *pm = m_filterProxy ? m_filterProxy->profilesModel()
                             : qobject_cast<ProfilesTableModel*>(model);
    m_verticalHeader->setProfilesModel(pm, m_filterProxy);
    m_motion->setModels(pm, m_filterProxy);
    m_motion->snap();
    if (pm) {
        connect(pm, &QAbstractItemModel::modelReset, this, &ProfilesTableView::updatePinnedIndicator);
        connect(pm, &ProfilesTableModel::pinnedCountChanged, this, &ProfilesTableView::updatePinnedIndicator);
    }
    updatePinnedIndicator();
}

void ProfilesTableView::updatePinnedIndicator() {
    auto *source = m_filterProxy ? m_filterProxy->profilesModel()
                                 : qobject_cast<ProfilesTableModel *>(model());
    if (m_verticalHeader->setPinnedVisible(source && source->pinnedCount() > 0)) {
        updateGeometries();
        horizontalHeader()->updateGeometry();
        viewport()->update();
    }
}

void ProfilesTableView::applyLook() {
    const bool look = themeManager()->look() != nullptr;
    setShowGrid(!look);
    setAlternatingRowColors(!look);
    setFrameShape(look ? NoFrame : StyledPanel);
    setMouseTracking(look);
    verticalHeader()->setDefaultSectionSize(look ? kLinedRowHeight : kRowHeight);
    m_verticalHeader->updateWidthFromRowCount();
    updateGeometries();
    m_motion->snap();
}

void ProfilesTableView::currentChanged(const QModelIndex &current, const QModelIndex &previous) {
    QTableView::currentChanged(current, previous);
    if (themeManager()->look() == nullptr) return;
    // Its outline spans the row, Qt repaints one cell.
    for (const QModelIndex &index : {current, previous}) {
        if (!index.isValid()) continue;
        for (QWidget *part : {viewport(), m_verticalHeader->viewport()}) part->update(0, rowViewportPosition(index.row()), part->width(), rowHeight(index.row()));
    }
}

void ProfilesTableView::selectionChanged(const QItemSelection &selected, const QItemSelection &deselected) {
    QTableView::selectionChanged(selected, deselected);
    if (m_motion) m_motion->selectionMoved(selected, deselected);
}

void ProfilesTableView::paintEvent(QPaintEvent *event) {
    QElapsedTimer timer;
    timer.start();
    if (themeManager()->look() != nullptr && m_motion && model()) {
        QPainter painter(viewport());
        const int last = rowAt(event->rect().bottom());
        for (int row = rowAt(event->rect().top()); row >= 0 && row <= (last < 0 ? model()->rowCount() - 1 : last); ++row)
            m_motion->paintRow(&painter, row, false);
    }
    QTableView::paintEvent(event);
    if (m_motion) m_motion->notePaint(event->region(), timer.nsecsElapsed());
    if (m_motion && m_motion->locating()) {
        QPainter painter(viewport());
        m_motion->paintLocate(&painter);
    }
}

int ProfilesTableView::firstVisibleRow() {
    QRect rect = this->viewport()->rect();

    QModelIndex topIndex = indexAt(rect.topLeft());

    if (!topIndex.isValid()) return 0;

    int startRow = topIndex.row();
    return startRow;
}


void ProfilesTableView::ensureCurrentRowSelected() {
    if (!model() || !selectionModel()) return;
    QModelIndex idx = currentIndex();
    if (!idx.isValid() && model()->rowCount() > 0) {
        idx = model()->index(0, 0);
        setCurrentIndex(idx);
    }
    if (idx.isValid() && !selectionModel()->isRowSelected(idx.row(), idx.parent())) {
        selectRow(idx.row());
    }
}

QPoint ProfilesTableView::contextMenuViewportPos() {
    ensureCurrentRowSelected();
    const QModelIndex idx = currentIndex();
    if (idx.isValid()) {
        scrollTo(idx);
        const QRect rect = visualRect(idx);
        if (rect.isValid()) {
            return rect.center();
        }
    }
    return viewport()->rect().center();
}

void ProfilesTableView::openMenuFromKeyboard() {
    emit customContextMenuRequested(contextMenuViewportPos());
    // Qt's AT-SPI bridge drops the menu-opened event, so a screen reader hears nothing until an item is active.
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (menu == nullptr || menu->activeAction() != nullptr) return;
    for (QAction *action : menu->actions()) {
        if (action->isSeparator() || !action->isVisible() || !action->isEnabled()) continue;
        menu->setActiveAction(action);
        break;
    }
}

bool ProfilesTableView::event(QEvent *event) {
    if (event->type() == QEvent::ShortcutOverride) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Menu
            || (key->key() == Qt::Key_F10 && key->modifiers() == Qt::ShiftModifier)) {
            event->accept();
            return true;
        }
    } else if (event->type() == QEvent::ContextMenu) {
        auto *contextEvent = static_cast<QContextMenuEvent *>(event);
        if (contextEvent->reason() == QContextMenuEvent::Keyboard) {
            openMenuFromKeyboard();
            contextEvent->accept();
            return true;
        }
    } else if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
        // The current row's outline spans its number too, which Qt leaves as it is.
        if (themeManager()->look() != nullptr) m_verticalHeader->viewport()->update();
    }
    return QTableView::event(event);
}

void ProfilesTableView::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Menu
        || (event->key() == Qt::Key_F10 && event->modifiers() == Qt::ShiftModifier)) {
        openMenuFromKeyboard();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && selectionModel() && selectionModel()->hasSelection()) {
        clearSelection();
        selectionModel()->clearCurrentIndex();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Up && m_filterHeader->filtersVisible()
        && currentIndex().isValid() && currentIndex().row() == 0) {
        m_filterHeader->focusLastFilterField();
        event->accept();
        return;
    }
    QTableView::keyPressEvent(event);
}

void ProfilesTableView::startDrag(Qt::DropActions supportedActions) {
    if (m_filterProxy && m_filterProxy->hasActiveFilter()) return;
    QTableView::startDrag(supportedActions);
}

void ProfilesTableView::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData()->hasFormat("application/profile-id")) {
        if (m_filterProxy && m_filterProxy->hasActiveFilter()) { event->ignore(); return; }

        event->accept();
        QTableView::dragEnterEvent(event);
    } else {
        event->ignore();
    }
}

void ProfilesTableView::dragMoveEvent(QDragMoveEvent *event) {
    if (event->mimeData()->hasFormat("application/profile-id")) {
        if (m_filterProxy && m_filterProxy->hasActiveFilter()) { event->ignore(); return; }
        QPoint pos = event->position().toPoint();
        QModelIndex targetIndex = indexAt(pos);
        if (!targetIndex.isValid()) {
            QModelIndex lastRowIndex = model()->index(model()->rowCount() - 1, 0);
            QRect rect = visualRect(lastRowIndex);
            if (event->pos().y() > rect.bottom()) {
                QPoint fakePos(rect.center().x(), rect.bottom() - 5);

                QDragMoveEvent fakeEvent(
                    fakePos,
                    event->possibleActions(),
                    event->mimeData(),
                    event->mouseButtons(),
                    event->keyboardModifiers()
                );
                QTableView::dragMoveEvent(&fakeEvent);
                event->accept();
                return;
            }
        }
        event->accept();
        QTableView::dragMoveEvent(event);
    } else {
        event->ignore();
    }
}

void ProfilesTableView::dropEvent(QDropEvent *event) {
    if (event->source() == this && event->mimeData()->hasFormat("application/profile-id")) {
        if (m_filterProxy && m_filterProxy->hasActiveFilter()) { event->ignore(); return; }
        QByteArray encodedData = event->mimeData()->data("application/profile-id");
        QDataStream stream(&encodedData, QIODevice::ReadOnly);
        int profileId = -1;
        stream >> profileId;
        // Sorting can move the dragged profile while the drag is in progress.
        auto *source = m_filterProxy ? m_filterProxy->profilesModel() : qobject_cast<ProfilesTableModel *>(model());
        const int rowNum = source ? source->indexOfProfile(profileId) : -1;

        QPoint pos = event->position().toPoint();
        QModelIndex targetIndex = indexAt(pos);

        int target = model()->rowCount();
        bool below = true;
        if (targetIndex.isValid()) {
            target = m_filterProxy ? m_filterProxy->toSourceRow(targetIndex.row()) : targetIndex.row();
            below = dropIndicatorPosition() != AboveItem;
        }
        if (rowNum < 0 || rowNum >= model()->rowCount() || target < 0) {
            event->ignore();
            return;
        }
        if (rowDropped) rowDropped(rowNum, target, below);
        event->accept();
    } else {
        QTableView::dropEvent(event);
    }
}
