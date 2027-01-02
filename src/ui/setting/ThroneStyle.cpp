#include "include/ui/setting/ThroneStyle.hpp"

#include "include/ui/setting/ThroneMenuChrome.hpp"
#include "include/ui/utils/MotionPrefs.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFrame>
#include <QGroupBox>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QListView>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTextEdit>
#include <QToolButton>
#include <QTreeView>
#include <QVariantAnimation>

#ifdef Q_OS_WIN
#include <QLibrary>
#include <QOperatingSystemVersion>
#endif

#include <algorithm>
#include <array>
#include <cmath>

using ThronePaint::cellFace;
using ThronePaint::fillFace;
using ThronePaint::fillRounded;
using ThronePaint::hairline;
using ThronePaint::kCellRadius;
using ThronePaint::kLineRoom;
using ThronePaint::kTitleGap;
using ThronePaint::lineBelow;
using ThronePaint::mixed;
using ThronePaint::snapped;
using ThronePaint::strokeRounded;
using ThronePaint::thinLine;
using ThronePaint::withAlpha;

namespace {
    constexpr qreal kPaneRadius = 12; // also of the large buttons
    constexpr qreal kControlRadius = 7;
    constexpr qreal kRowRadius = 6;
    constexpr qreal kTabRadius = 8;
    constexpr int kTabFoot = 7;
    constexpr int kTabBarShift = 12; // the first tab's foot starts past the pane's corner
    constexpr int kPaneInset = 4;    // keeps a page's square corners inside the pane's round ones
    constexpr int kGridTop = 1;      // the outline's room above a grid's titles
    constexpr int kGridSide = 2;     // beside its rows
    constexpr int kGridFoot = 8;     // and below them, where the outline's corners are round and theirs square
    constexpr int kGridLead = 2;     // keeps its first column's text off the fills' round ends
    constexpr int kRowPadding = 3;   // above and below a row's text, the line included
    constexpr int kFieldHeight = 26;
    constexpr int kComboArrow = 24;
    constexpr int kSpinArrow = 19;
    constexpr int kMark = 16;
    constexpr int kTear = 14;
    constexpr int kPopupFrame = 4;
    constexpr int kMenuText = 11; // a menu item's text without marks
    constexpr int kMenuMark = 28; // and past one column of ticks or icons
    constexpr int kMenuEnd = 16;  // centre of a trailing check or arrow
    constexpr qreal kFaded = 0.48;
    constexpr char kSeeThrough[] = "_throne_see_through";
    constexpr char kGridless[] = "_throne_gridless";
    constexpr char kEdgeToEdge[] = "edgeToEdge"; // set in the .ui files: tabs whose lists reach the pane's sides, and the profile table
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    constexpr auto kDraggedTab = QStyleOptionTab::Moving;
#else
    constexpr auto kDraggedTab = QStyleOptionTab::OnlyOneTab;
#endif

    QColor whenEnabled(const QStyleOption *option, const QColor &color) {
        return option->state & QStyle::State_Enabled ? color : withAlpha(color, kFaded);
    }

    bool keyboardFocus(const QStyleOption *option) {
        return option->state & QStyle::State_HasFocus && option->state & QStyle::State_KeyboardFocusChange;
    }

    bool isPopup(const QWidget *widget) { return widget != nullptr && widget->windowType() == Qt::Popup && !widget->testAttribute(Qt::WA_TranslucentBackground); }

    // Windows 11 rounds ordinary opaque popups and lets title bars be coloured.
    bool onWindows11() {
#ifdef Q_OS_WIN
        static const bool is11 = QOperatingSystemVersion::current() >= QOperatingSystemVersion(QOperatingSystemVersion::Windows, 10, 0, 22000);
        return is11;
#else
        return false;
#endif
    }

    void setFrameAttribute([[maybe_unused]] const QWidget *window, [[maybe_unused]] unsigned long attribute, [[maybe_unused]] unsigned long value) {
#ifdef Q_OS_WIN
        using SetWindowAttribute = long(__stdcall *)(void *window, unsigned long attribute, const void *value, unsigned long size);
        static const auto set = reinterpret_cast<SetWindowAttribute>(QLibrary::resolve(QStringLiteral("dwmapi"), "DwmSetWindowAttribute"));
        const WId id = window->internalWinId(); // none before a window's first show
        if (set != nullptr && id != 0 && onWindows11()) set(reinterpret_cast<void *>(id), attribute, &value, sizeof(value));
#endif
    }

    void roundPopup(const QWidget *popup) { setFrameAttribute(popup, 33, 2); } // DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND

    // Windows picks letters that fit the colour; an invalid one hands the bar back to it.
    void colorTitleBar(const QWidget *window, const QColor &color) {
        // DWMWA_CAPTION_COLOR takes 0x00BBGGRR or DWMWA_COLOR_DEFAULT.
        setFrameAttribute(window, 35, color.isValid() ? qRgb(color.blue(), color.green(), color.red()) & 0xFFFFFF : 0xFFFFFFFF);
    }

    // Panes and lists are lighter than windows, so what lies on them swaps tone.
    bool onSheet(const QWidget *widget) {
        for (const QWidget *w = widget != nullptr ? widget->parentWidget() : nullptr; w != nullptr && !w->isWindow(); w = w->parentWidget()) {
            if (qobject_cast<const QTabWidget *>(w) || qobject_cast<const QAbstractItemView *>(w)) return true;
        }
        return false;
    }

    // Alone on a tab's page, where the pane's own edge is outline enough.
    bool fillsPage(const QWidget *view) {
        for (const QWidget *w = view; w->parentWidget() != nullptr; w = w->parentWidget()) {
            if (qobject_cast<const QStackedWidget *>(w->parentWidget())) return true;
            if (w->size() != w->parentWidget()->size()) return false;
        }
        return false;
    }

    bool isTypedArea(const QAbstractScrollArea *area) {
        if (const auto *plain = qobject_cast<const QPlainTextEdit *>(area)) return !plain->isReadOnly();
        if (const auto *rich = qobject_cast<const QTextEdit *>(area)) return !rich->isReadOnly();
        return false;
    }

    bool isTile(const QStyleOptionToolButton *option) { return option->toolButtonStyle == Qt::ToolButtonTextUnderIcon; }

    // A bare word with a menu behind it, which only a button's face gives away.
    bool isMenuWord(const QStyleOptionToolButton *option) {
        return option->features & QStyleOptionToolButton::HasMenu && option->icon.isNull() && !(option->state & QStyle::State_AutoRaise);
    }

    // Only a dialog's accepting button is filled: Qt also makes any button that takes the focus the default one.
    bool isAccepting(const QStyleOptionButton *option, const QWidget *widget) {
        if (!(option->features & QStyleOptionButton::DefaultButton) || !(option->state & QStyle::State_Enabled) || widget == nullptr) return false;
        const auto *box = qobject_cast<const QDialogButtonBox *>(widget->parentWidget());
        const auto *button = qobject_cast<const QAbstractButton *>(widget);
        if (box == nullptr || button == nullptr) return false;
        switch (box->buttonRole(const_cast<QAbstractButton *>(button))) {
            case QDialogButtonBox::AcceptRole:
            case QDialogButtonBox::YesRole:
            case QDialogButtonBox::ApplyRole:
            case QDialogButtonBox::ActionRole: return true;
            default: return false;
        }
    }

    // A header with filter fields keeps its labels at the top, and a grid's is taller by the line below it and the gap after that.
    QRect headerStrip(const QStyleOptionHeader *option, bool inGrid) {
        QRect strip = option->rect;
        if (inGrid || option->textAlignment & Qt::AlignTop) strip.setHeight(std::min(strip.height(), option->fontMetrics.height() + 8));
        return strip;
    }

    // A tree paints a row in pieces, one per column and one for the branch: each piece shows its part of the whole.
    void fillTreeRow(QPainter *p, const QTreeView *tree, const QRect &piece, const QColor &color) {
        const int room = tree->viewport()->width();
        const int width = std::min(room, tree->header()->length() - tree->header()->offset());
        p->save();
        p->setClipRect(piece, Qt::IntersectClip);
        fillRounded(p, QRectF(tree->isRightToLeft() ? room - width : 0, piece.top(), width, piece.height()), kRowRadius - 1, color);
        p->restore();
    }

    // The ends of a table cell where its band runs on into the next one: Qt's viewItemPosition counts hidden columns, and older versions leave it out.
    Qt::Edges innerEdges(const QTableView *table, const QRect &cell) {
        const QHeaderView *header = table->horizontalHeader();
        const QModelIndex index = table->indexAt(cell.center());
        const auto runsOn = [&](int step) {
            for (int at = header->visualIndex(index.column()) + step; at >= 0 && at < header->count(); at += step) {
                const int column = header->logicalIndex(at);
                if (!header->isSectionHidden(column)) return table->selectionModel()->isSelected(index.siblingAtColumn(column));
            }
            return false;
        };
        const int left = table->isRightToLeft() ? 1 : -1;
        Qt::Edges inner;
        if (index.isValid() && runsOn(left)) inner |= Qt::LeftEdge;
        if (index.isValid() && runsOn(-left)) inner |= Qt::RightEdge;
        return inner;
    }

    // The cell's part of its row's band, which also covers the undrawn grid line after it.
    void fillTableCell(QPainter *p, const QTableView *table, QRectF cell, const QColor &color) {
        const Qt::Edges inner = innerEdges(table, cell.toAlignedRect());
        if (table->showGrid() && table->isRightToLeft() && inner.testFlag(Qt::LeftEdge)) cell.setLeft(cell.left() - 1);
        else if (table->showGrid() && !table->isRightToLeft() && inner.testFlag(Qt::RightEdge)) cell.setRight(cell.right() + 1);
        fillRounded(p, cell, kRowRadius, color, inner);
    }

    // `widget` as a list with lines between its rows: one that alternates in other themes, or the profile table, which paints its rows itself.
    const QAbstractItemView *gridList(const QWidget *widget) {
        const auto *view = qobject_cast<const QAbstractItemView *>(widget);
        return view != nullptr && (view->alternatingRowColors() || view->property(kEdgeToEdge).toBool()) ? view : nullptr;
    }

    // Also while they are hidden: they know where each column ends.
    const QHeaderView *titlesOf(const QAbstractItemView *list) {
        if (const auto *table = qobject_cast<const QTableView *>(list)) return table->horizontalHeader();
        const auto *tree = qobject_cast<const QTreeView *>(list);
        return tree != nullptr ? tree->header() : nullptr;
    }

    const QHeaderView *numbersOf(const QAbstractItemView *list) {
        const auto *table = qobject_cast<const QTableView *>(list);
        return table != nullptr && !table->verticalHeader()->isHidden() ? table->verticalHeader() : nullptr;
    }

    // What the first column of a list without numbers leaves free before its text.
    int leadRoom(const QAbstractItemView *list, int column) {
        if (list == nullptr || numbersOf(list) != nullptr) return 0;
        const QHeaderView *titles = titlesOf(list);
        if (titles == nullptr) return kGridLead + 1; // whose cells start that much earlier
        for (int at = 0; at < titles->count(); ++at) {
            if (const int first = titles->logicalIndex(at); !titles->isSectionHidden(first)) return first == column ? kGridLead : 0;
        }
        return 0;
    }

    // The same for a cell. In a tree with branches these stand there.
    int leadRoom(const QStyleOptionViewItem *cell, const QWidget *widget) {
        const auto *tree = qobject_cast<const QTreeView *>(widget);
        return cell != nullptr && (tree == nullptr || !tree->rootIsDecorated()) ? leadRoom(gridList(widget), cell->index.column()) : 0;
    }

    // A whole row at the height of `cell`, as far as it shows.
    QRectF gridRow(const QAbstractItemView *list, const QRect &cell) {
        const QHeaderView *titles = titlesOf(list);
        const int room = list->viewport()->width();
        const int width = titles != nullptr ? std::min(room, titles->length() - titles->offset()) : room;
        return QRectF(list->isRightToLeft() ? room - width : 0, cell.top(), width, cell.height());
    }

    // The side where a scroll bar follows the rows.
    Qt::Edges openSide(const QAbstractItemView *list) {
        if (!list->verticalScrollBar()->isVisible()) return {};
        return list->isRightToLeft() ? Qt::LeftEdge : Qt::RightEdge;
    }

    // The list that fills the open page of an edge-to-edge tab widget.
    const QAbstractItemView *openList(const QWidget *widget) {
        const auto *tabs = qobject_cast<const QTabWidget *>(widget);
        const QWidget *page = tabs != nullptr && tabs->property(kEdgeToEdge).toBool() ? tabs->currentWidget() : nullptr;
        if (page == nullptr) return nullptr;
        const auto *list = gridList(page);
        return list != nullptr ? list : gridList(page->findChild<const QAbstractItemView *>(QString(), Qt::FindDirectChildrenOnly));
    }

    // The edge-to-edge tab widget that has `list` as a page or alone on one. Any other list has an outline of its own.
    QTabWidget *paneOf(const QAbstractItemView *list) {
        const QWidget *page = list;
        if (!qobject_cast<const QStackedWidget *>(page->parentWidget())) page = page->parentWidget();
        const auto *pages = page != nullptr ? qobject_cast<const QStackedWidget *>(page->parentWidget()) : nullptr;
        auto *tabs = pages != nullptr ? qobject_cast<QTabWidget *>(pages->parentWidget()) : nullptr;
        return tabs != nullptr && tabs->property(kEdgeToEdge).toBool() ? tabs : nullptr;
    }

    const QAbstractItemView *scrolledGrid(const QWidget *bar) {
        return bar != nullptr && bar->parentWidget() != nullptr ? gridList(bar->parentWidget()->parentWidget()) : nullptr;
    }

    // The grid that has `button` in one of its rows.
    const QAbstractItemView *gridUnder(const QWidget *button) {
        const QWidget *viewport = button != nullptr ? button->parentWidget() : nullptr;
        return viewport != nullptr ? gridList(viewport->parentWidget()) : nullptr;
    }

    // What the button leaves free around it there.
    QMargins rowMargins(const QWidget *button) { return gridUnder(button) != nullptr ? QMargins(5, 2, 5, 2 + kLineRoom) : QMargins(); }

    bool selectsCells(const QTableView *table) { return table != nullptr && table->selectionBehavior() == QAbstractItemView::SelectItems; }

    struct MenuColumns {
        int tick = 6;
        int icon = 6;
        int text = kMenuText;
        int trailingMark = 0;
        int arrow = kMenuText;
    };

    MenuColumns menuColumns(const QStyleOptionMenuItem *option, const QWidget *widget) {
        MenuColumns columns;
        const bool ticks = option->menuHasCheckableItems, icons = option->maxIconWidth > 0;
        // Keep menu labels aligned. A shortcut on a checkable item
        // ends before the check, even while the item is unchecked.
        if (qobject_cast<const QMenu *>(widget)) {
            if (ticks) columns.arrow = kMenuEnd - 1;
            if (icons) columns.text = kMenuMark;
            if (option->checkType != QStyleOptionMenuItem::NotCheckable) columns.trailingMark = kMenuMark - kMenuText;
            return columns;
        }
        if (!ticks && !icons) return columns;
        columns.text = kMenuMark;
        return columns;
    }
}

ThroneStyle::ThroneStyle(const ThroneLook &look) : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))), m_look(look), m_menus(std::make_unique<ThroneMenuChrome>(this)) {
    setObjectName(QStringLiteral("throne"));
}

ThroneStyle::~ThroneStyle() = default;

QPalette ThroneStyle::standardPalette() const { return m_look.palette(); }

void ThroneStyle::polish(QWidget *widget) {
    QProxyStyle::polish(widget);
    m_menus->polish(widget);
    if (qobject_cast<QLineEdit *>(widget) || qobject_cast<QTabBar *>(widget) || qobject_cast<QHeaderView *>(widget) || qobject_cast<QGroupBox *>(widget)) {
        widget->setAttribute(Qt::WA_Hover, true);
    }
    if (widget->inherits("QTipLabel")) widget->setPalette(m_look.palette());
    else if (widget->isWindow()) {
        widget->installEventFilter(this);
        if (widget->windowType() != Qt::Popup) colorTitleBar(widget, m_look.back); // on screen already when the theme changes
    }
    if (const auto *area = qobject_cast<QScrollArea *>(widget)) {
        // A page that scrolls shows the pane it lies on, as one that doesn't.
        for (QWidget *page : {area->viewport(), area->widget()}) {
            if (page == nullptr || !page->autoFillBackground()) continue;
            page->setAutoFillBackground(false);
            page->setProperty(kSeeThrough, true);
        }
    } else if (isTypedArea(qobject_cast<QAbstractScrollArea *>(widget))) {
        QPalette tone = widget->palette();
        tone.setColor(QPalette::Base, fieldFill(widget));
        tone.setColor(QPalette::AlternateBase, ThronePaint::over(m_look.wash(m_look.stripe), fieldFill(widget)));
        widget->setPalette(tone);
    } else if (const auto *view = qobject_cast<QAbstractItemView *>(widget)) {
        // Qt's Windows 11 style leaves lists without their background. Titles paint theirs, and in a grid they and the numbers show what they lie on.
        const auto *header = qobject_cast<QHeaderView *>(widget);
        view->viewport()->setAutoFillBackground(header == nullptr || (header->orientation() == Qt::Vertical && gridList(header->parentWidget()) == nullptr));
        view->viewport()->installEventFilter(this);
        // A grid's rows keep their ends where they are while the columns scroll.
        connect(view->horizontalScrollBar(), &QScrollBar::valueChanged, view->viewport(), qOverload<>(&QWidget::update), Qt::UniqueConnection);
        // A selected row also changes the ones beside it, and Qt repaints only the row itself.
        if (const auto *selection = view->selectionModel(); selection != nullptr && view->alternatingRowColors()) {
            connect(selection, &QItemSelectionModel::selectionChanged, view->viewport(), qOverload<>(&QWidget::update), Qt::UniqueConnection);
        }
        // Qt's own grid takes its line from the cells, and leaves it out when it repaints one.
        if (auto *table = qobject_cast<QTableView *>(widget); gridList(table) != nullptr && table->showGrid()) {
            table->setShowGrid(false);
            table->setProperty(kGridless, true);
        }
    } else if (auto *tabs = qobject_cast<QTabWidget *>(widget); tabs != nullptr && tabs->property(kEdgeToEdge).toBool()) {
        // A list on the open page gives their pane its second tone.
        connect(tabs, &QTabWidget::currentChanged, tabs, qOverload<>(&QWidget::update), Qt::UniqueConnection);
    }
}

void ThroneStyle::unpolish(QWidget *widget) {
    m_motions.remove(widget);
    if (qobject_cast<QLineEdit *>(widget) || qobject_cast<QTabBar *>(widget) || qobject_cast<QHeaderView *>(widget) || qobject_cast<QGroupBox *>(widget)) {
        widget->setAttribute(Qt::WA_Hover, false);
    }
    if (widget->isWindow()) {
        widget->removeEventFilter(this);
        if (widget->windowType() != Qt::Popup) colorTitleBar(widget, QColor());
        else if (isPopup(widget) && qobject_cast<QFrame *>(widget)) widget->setPalette(QPalette());
    }
    m_menus->unpolish(widget);
    if (const auto *area = qobject_cast<QScrollArea *>(widget)) {
        for (QWidget *page : {area->viewport(), area->widget()}) {
            if (page == nullptr || !page->property(kSeeThrough).toBool()) continue;
            page->setProperty(kSeeThrough, QVariant());
            page->setAutoFillBackground(true);
        }
    } else if (qobject_cast<QPlainTextEdit *>(widget) || qobject_cast<QTextEdit *>(widget)) {
        widget->setPalette(QPalette());
    } else if (const auto *view = qobject_cast<QAbstractItemView *>(widget)) {
        view->viewport()->setAutoFillBackground(true);
        view->viewport()->removeEventFilter(this);
        disconnect(view->horizontalScrollBar(), &QScrollBar::valueChanged, view->viewport(), qOverload<>(&QWidget::update));
        if (view->selectionModel() != nullptr) disconnect(view->selectionModel(), nullptr, view->viewport(), nullptr);
        if (widget->property(kGridless).toBool()) {
            widget->setProperty(kGridless, QVariant());
            static_cast<QTableView *>(widget)->setShowGrid(true);
        }
    } else if (auto *tabs = qobject_cast<QTabWidget *>(widget)) {
        disconnect(tabs, &QTabWidget::currentChanged, tabs, qOverload<>(&QWidget::update));
    }
    QProxyStyle::unpolish(widget);
}

bool ThroneStyle::eventFilter(QObject *watched, QEvent *event) {
    if (m_menus && m_menus->filterEvent(watched, event)) return true;
    if (event->type() == QEvent::Show) {
        auto *window = qobject_cast<QWidget *>(watched);
        if (isPopup(window)) {
            roundPopup(window);
            // Here and not in polish(): a combo box sets its popup's palette anew each time.
            if (qobject_cast<QFrame *>(window)) {
                QPalette tone = window->palette();
                tone.setColor(QPalette::Window, m_look.popup);
                tone.setColor(QPalette::Base, m_look.popup);
                window->setPalette(tone);
            }
        } else if (window != nullptr && window->windowType() != Qt::Popup) colorTitleBar(window, m_look.back);
    } else if (event->type() == QEvent::Resize || event->type() == QEvent::Move) {
        // The pane behind a list follows its titles, numbers and scroll bars.
        auto *list = qobject_cast<QAbstractItemView *>(watched->parent());
        if (gridList(list) != nullptr && list->viewport() == watched) {
            if (QTabWidget *tabs = paneOf(list)) tabs->update();
            else list->update();
        }
    }
    return QProxyStyle::eventFilter(watched, event);
}

// ---- motion

ThroneStyle::Motion &ThroneStyle::motionOf(const QWidget *widget) const {
    const auto known = m_motions.find(widget);
    if (known != m_motions.end()) return *known;
    connect(widget, &QObject::destroyed, this, [this](const QObject *gone) { m_motions.remove(gone); });
    return m_motions[widget];
}

qreal ThroneStyle::level(const QWidget *widget, int part, bool on, int inMs, int outMs) const {
    const qreal target = on ? 1 : 0;
    if (widget == nullptr) return target;
    const auto motion = m_motions.constFind(widget);
    if (motion == m_motions.cend() || !motion->levels.contains(part)) {
        if (!on && part != Tick) return 0;
        Level &fresh = motionOf(widget).levels[part];
        // A tick already set when the box is first seen doesn't draw itself.
        if (part == Tick) fresh.value = fresh.target = target;
    }
    Level &level = m_motions[widget].levels[part];
    if (level.target == target) return level.value;
    level.target = target;
    if (level.run) level.run->stop();
    if (!MotionPrefs::enabled()) {
        level.value = target;
        return target;
    }
    auto *self = const_cast<ThroneStyle *>(this);
    auto *run = new QVariantAnimation(self);
    run->setStartValue(level.value);
    run->setEndValue(target);
    run->setDuration(on ? inMs : outMs);
    run->setEasingCurve(QEasingCurve::OutCubic);
    connect(run, &QVariantAnimation::valueChanged, self, [this, part, view = QPointer(const_cast<QWidget *>(widget))](const QVariant &value) {
        const auto moving = view ? m_motions.find(view.data()) : m_motions.end();
        if (moving == m_motions.end()) return;
        moving->levels[part].value = value.toReal();
        view->update();
    });
    level.run = run;
    run->start(QAbstractAnimation::DeleteWhenStopped);
    return level.value;
}

qreal ThroneStyle::hoverLevel(const QStyleOption *option, const QWidget *widget) const {
    return level(widget, Hover, option->state & State_Enabled && option->state & State_MouseOver, 90, 140);
}

QRectF ThroneStyle::tabShape(const QTabBar *bar, int index, const QRectF &target) const {
    if (bar == nullptr) return target;
    TabSlide &slide = motionOf(bar).tab;
    const bool moved = slide.index >= 0 && slide.index != index && !slide.shown.isNull();
    slide.index = index;
    if (moved && MotionPrefs::enabled()) {
        if (slide.run) slide.run->stop();
        slide.from = slide.shown;
        slide.to = target;
        auto *self = const_cast<ThroneStyle *>(this);
        auto *run = new QVariantAnimation(self);
        run->setStartValue(0.0);
        run->setEndValue(1.0);
        run->setDuration(170);
        run->setEasingCurve(QEasingCurve::InOutCubic);
        connect(run, &QVariantAnimation::valueChanged, self, [this, view = QPointer(const_cast<QTabBar *>(bar))](const QVariant &value) {
            const auto moving = view ? m_motions.find(view.data()) : m_motions.end();
            if (moving == m_motions.end()) return;
            TabSlide &tab = moving->tab;
            const qreal k = value.toReal();
            tab.shown = QRectF(tab.from.x() + (tab.to.x() - tab.from.x()) * k, tab.to.y(), tab.from.width() + (tab.to.width() - tab.from.width()) * k,
                               tab.to.height());
            view->update();
        });
        slide.run = run;
        run->start(QAbstractAnimation::DeleteWhenStopped);
        return slide.shown;
    }
    if (!moved && slide.run && slide.run->state() == QAbstractAnimation::Running) {
        slide.to = target;
        return slide.shown;
    }
    // Scrolling, resizing and dragging move the tab itself.
    slide.shown = slide.to = target;
    return target;
}

qreal ThroneStyle::busyPhase(const QWidget *widget) const {
    if (widget == nullptr || !MotionPrefs::enabled()) return 0.5;
    Motion &motion = motionOf(widget);
    if (!motion.busy || motion.busy->state() != QAbstractAnimation::Running) {
        auto *self = const_cast<ThroneStyle *>(this);
        auto *run = new QVariantAnimation(self);
        run->setStartValue(0.0);
        run->setEndValue(1.0);
        run->setDuration(1300);
        run->setLoopCount(-1);
        run->setEasingCurve(QEasingCurve::InOutSine);
        connect(run, &QVariantAnimation::valueChanged, run, [run, view = QPointer(const_cast<QWidget *>(widget))] {
            if (view && view->isVisible()) view->update();
            else run->stop();
        });
        motion.busy = run;
        run->start(QAbstractAnimation::DeleteWhenStopped);
    }
    return motion.busy->currentValue().toReal();
}

// ---- metrics

int ThroneStyle::pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const {
    switch (metric) {
        case PM_DefaultFrameWidth:
            if (isPopup(widget)) return kPopupFrame;
            return qobject_cast<const QTabWidget *>(widget) || qobject_cast<const QAbstractScrollArea *>(widget) ? 4 : 1;
        case PM_TabBarBaseOverlap: return 1;
        case PM_TabBarBaseHeight: return 0;
        case PM_TabBarTabHSpace: return 2 * (kTabFoot + 9);
        case PM_TabBarTabVSpace: return 10;
        case PM_TabBarTabShiftHorizontal:
        case PM_TabBarTabShiftVertical: return 0;
        case PM_TabBarScrollButtonWidth: return 24;
        case PM_ScrollBarExtent: return 12;
        case PM_ScrollBarSliderMin: return 32;
        case PM_ScrollView_ScrollBarSpacing:
        case PM_ScrollView_ScrollBarOverlap: return 0;
        case PM_IndicatorWidth:
        case PM_IndicatorHeight:
        case PM_ExclusiveIndicatorWidth:
        case PM_ExclusiveIndicatorHeight: return kMark;
        case PM_CheckBoxLabelSpacing:
        case PM_RadioButtonLabelSpacing: return 7;
        case PM_ButtonShiftHorizontal:
        case PM_ButtonShiftVertical:
        case PM_ButtonDefaultIndicator: return 0;
        case PM_SplitterWidth: return 7;
        case PM_HeaderMargin: return 4;
        // One less than a header label's inset, which lines cells up with their header.
        case PM_FocusFrameHMargin: return qobject_cast<const QTreeView *>(widget) || qobject_cast<const QTableView *>(widget) ? 6 : 4;
        case PM_MenuHMargin: return m_menus->isSubmenu(widget) ? ThroneMenuChrome::kSubmenuInset : ThroneMenuChrome::kItemInset;
        case PM_MenuVMargin: return m_menus->isSubmenu(widget) ? 0 : ThroneMenuChrome::kItemInset;
        case PM_MenuPanelWidth:
        case PM_MenuDesktopFrameWidth: return 0;
        case PM_ToolTipLabelFrameWidth: return 7;
        case PM_LayoutLeftMargin:
        case PM_LayoutRightMargin:
        case PM_LayoutBottomMargin:
        case PM_LayoutTopMargin:
            if (widget != nullptr && widget->isWindow()) return 12;
            // A group's rows line up with its title; a bare container inside one adds nothing of its own.
            if (qobject_cast<const QGroupBox *>(widget)) return metric == PM_LayoutTopMargin ? 5 : metric == PM_LayoutBottomMargin ? 9 : 0;
            if (widget != nullptr && widget->metaObject() == &QWidget::staticMetaObject && qobject_cast<const QGroupBox *>(widget->parentWidget())) return 0;
            return 10;
        // Kept equal: a layout nested in a grid whose two spacings differ gets none at all.
        case PM_LayoutHorizontalSpacing:
        case PM_LayoutVerticalSpacing: return 7;
        default: return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

int ThroneStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *data) const {
    switch (hint) {
        case SH_DialogButtonBox_ButtonsHaveIcons:
        case SH_EtchDisabledText:
        case SH_ComboBox_Popup:
        case SH_UnderlineShortcut: return 0;
        case SH_ItemView_ShowDecorationSelected:
        case SH_Menu_SloppySubMenus: return 1;
        case SH_TabBar_Alignment: return Qt::AlignLeft;
        case SH_Table_GridLineColor: return 0;
        case SH_GroupBox_TextLabelColor: return static_cast<int>(m_look.ink.rgba());
        default: return QProxyStyle::styleHint(hint, option, widget, data);
    }
}

QSize ThroneStyle::sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size, const QWidget *widget) const {
    switch (type) {
        case CT_ToolButton: {
            const auto *button = qstyleoption_cast<const QStyleOptionToolButton *>(option);
            if (button != nullptr && isTile(button)) return {std::max(size.width() + 20, 64), std::max(size.height() + 10, 54)};
            if (button != nullptr && button->toolButtonStyle == Qt::ToolButtonIconOnly && !button->icon.isNull()) return button->iconSize + QSize(11, 11);
            if (button != nullptr && isMenuWord(button)) return {size.width() + 10 + kComboArrow, std::max(size.height() + 6, kFieldHeight)};
            return {size.width() + 12, std::max(size.height() + 6, kFieldHeight)};
        }
        case CT_PushButton: {
            const auto *button = qstyleoption_cast<const QStyleOptionButton *>(option);
            const int height = std::max(size.height() + 8, kFieldHeight);
            const bool bare = button != nullptr && button->text.isEmpty();
            return QSize(bare ? std::max(size.width() + 12, height) : std::max(size.width() + 26, 78), height).grownBy(rowMargins(widget));
        }
        case CT_LineEdit: return {size.width() + 12, std::max(size.height() + 6, kFieldHeight)};
        case CT_ComboBox: return {size.width() + 10 + kComboArrow + 6, std::max(size.height() + 6, kFieldHeight)};
        case CT_SpinBox: return {size.width() + 12, std::max(size.height(), kFieldHeight)};
        case CT_TabBarTab: return size;
        case CT_TabWidget: return size + QSize(kTabBarShift + 2 * kPaneInset, 2 * kPaneInset);
        case CT_HeaderSection: {
            const auto *header = qstyleoption_cast<const QStyleOptionHeader *>(option);
            if (header == nullptr || header->orientation != Qt::Horizontal) break;
            const int arrow = header->sortIndicator != QStyleOptionHeader::None ? 14 : 0;
            const auto *list = widget != nullptr ? gridList(widget->parentWidget()) : nullptr;
            return {header->fontMetrics.horizontalAdvance(header->text) + 14 + leadRoom(list, header->section) + arrow,
                    header->fontMetrics.height() + 8 + (list != nullptr ? kLineRoom + kTitleGap : 0)};
        }
        case CT_MenuItem: {
            const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option);
            if (item == nullptr) break;
            if (item->menuItemType == QStyleOptionMenuItem::Separator) {
                if (item->text.isEmpty()) return {10, 9};
                return {item->fontMetrics.horizontalAdvance(item->text) + 2 * kMenuText + 24, item->fontMetrics.height() + 10};
            }
            const int shortcutGap = item->text.contains(QLatin1Char('\t')) ? 28 : 0;
            const auto columns = menuColumns(item, widget);
            // Keep the menu's check column in the width even when its widest label has no check.
            const int padding = std::max(columns.text + columns.trailingMark, item->menuHasCheckableItems ? kMenuMark : kMenuText);
            return {size.width() + padding + shortcutGap + 26, std::max(size.height() + 8, kFieldHeight)};
        }
        case CT_ItemViewItem: {
            QSize item = QProxyStyle::sizeFromContents(type, option, size, widget);
            if (!qobject_cast<const QTableView *>(widget) && !qobject_cast<const QTreeView *>(widget)) item.setHeight(std::max(item.height() + 5, 24));
            else if (gridList(widget) != nullptr) item.rheight() += 2 * kRowPadding;
            item.rwidth() += leadRoom(qstyleoption_cast<const QStyleOptionViewItem *>(option), widget);
            return item;
        }
        default: break;
    }
    return QProxyStyle::sizeFromContents(type, option, size, widget);
}

QRect ThroneStyle::subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const {
    QStyleOptionViewItem cell;
    if (element == SE_ItemViewItemCheckIndicator || element == SE_ItemViewItemDecoration || element == SE_ItemViewItemText) {
        const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(option);
        if (const int lead = leadRoom(item, widget); lead > 0) {
            cell = *item;
            cell.rect = visualRect(option->direction, option->rect, option->rect.adjusted(lead, 0, 0, 0));
            option = &cell;
        }
    }
    const QRect r = QProxyStyle::subElementRect(element, option, widget);
    switch (element) {
        case SE_TabWidgetTabBar: {
            const auto *frame = qstyleoption_cast<const QStyleOptionTabWidgetFrame *>(option);
            const int corner = frame != nullptr && frame->rightCornerWidgetSize.width() > 0 ? frame->rightCornerWidgetSize.width() + 4 : 0;
            QRect bar = visualRect(option->direction, option->rect, r).translated(kTabBarShift, 0);
            bar.setRight(std::min(bar.right(), option->rect.right() - corner));
            return visualRect(option->direction, option->rect, bar);
        }
        case SE_TabWidgetTabContents: {
            const QRect pane = QProxyStyle::subElementRect(SE_TabWidgetTabPane, option, widget);
            if (widget != nullptr && widget->property(kEdgeToEdge).toBool()) return pane.adjusted(kGridSide, kGridTop, -kGridSide, -kGridFoot);
            return pane.adjusted(kPaneInset, kPaneInset, -kPaneInset, -kPaneInset);
        }
        case SE_TabWidgetRightCorner: return r.translated(option->direction == Qt::RightToLeft ? 2 : -2, -2);
        case SE_TabBarTearIndicatorLeft: return visualRect(option->direction, option->rect, QRect(option->rect.left(), option->rect.top(), kTear, option->rect.height()));
        case SE_TabBarTearIndicatorRight: {
            const QRect arrows = visualRect(option->direction, option->rect, QProxyStyle::subElementRect(SE_TabBarScrollLeftButton, option, widget));
            return visualRect(option->direction, option->rect, QRect(arrows.left() - kTear, option->rect.top(), kTear, option->rect.height()));
        }
        case SE_LineEditContents: return option->rect.adjusted(7, 1, -7, -1);
        case SE_HeaderLabel: {
            const auto *header = qstyleoption_cast<const QStyleOptionHeader *>(option);
            if (header != nullptr && header->orientation == Qt::Vertical) return option->rect;
            const int lead = header != nullptr && widget != nullptr ? leadRoom(gridList(widget->parentWidget()), header->section) : 0;
            return visualRect(option->direction, option->rect, option->rect.adjusted(7 + lead, 0, -7, 0));
        }
        case SE_ProgressBarGroove:
        case SE_ProgressBarContents:
        case SE_ProgressBarLabel: {
            const auto *bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            const bool labelled = bar != nullptr && bar->textVisible && !bar->text.isEmpty();
            const int text = labelled ? std::max(bar->fontMetrics.horizontalAdvance(bar->text), bar->fontMetrics.horizontalAdvance(QStringLiteral("100%"))) + 1 : 0;
            const QRect whole = option->rect;
            if (element == SE_ProgressBarLabel) return visualRect(option->direction, whole, QRect(whole.right() + 1 - text, whole.top(), text, whole.height()));
            return visualRect(option->direction, whole, whole.adjusted(0, 0, labelled ? -text - 10 : 0, 0));
        }
        case SE_ShapedFrameContents:
            if (const auto *list = gridList(widget)) {
                if (paneOf(list) != nullptr) return option->rect;
                const QHeaderView *titles = titlesOf(list);
                return option->rect.adjusted(kGridSide, titles != nullptr && !titles->isHidden() ? kGridTop : kGridFoot, -kGridSide, -kGridFoot);
            }
            return r;
        case SE_PushButtonFocusRect: return option->rect.marginsRemoved(rowMargins(widget));
        case SE_CheckBoxFocusRect:
        case SE_RadioButtonFocusRect: return option->rect;
        // Text sits a little under the middle of its line; the mark follows it.
        case SE_CheckBoxIndicator:
        case SE_RadioButtonIndicator:
        case SE_ItemViewItemCheckIndicator: return r.bottom() < option->rect.bottom() ? r.translated(0, 1) : r;
        case SE_CheckBoxContents:
        case SE_RadioButtonContents: {
            const QRect mark = QProxyStyle::subElementRect(element == SE_CheckBoxContents ? SE_CheckBoxIndicator : SE_RadioButtonIndicator, option, widget);
            return mark.bottom() < option->rect.bottom() ? r : r.translated(0, -1);
        }
        default: return r;
    }
}

QRect ThroneStyle::subControlRect(ComplexControl control, const QStyleOptionComplex *option, SubControl sub, const QWidget *widget) const {
    const QRect r = option->rect;
    const auto visual = [&](const QRect &logical) { return visualRect(option->direction, r, logical); };
    switch (control) {
        case CC_ComboBox:
            switch (sub) {
                case SC_ComboBoxFrame:
                case SC_ComboBoxListBoxPopup: return r;
                case SC_ComboBoxArrow: return visual(QRect(r.right() - kComboArrow + 1, r.top(), kComboArrow, r.height()));
                case SC_ComboBoxEditField: {
                    // The line edit of an editable box brings its own margins.
                    const auto *combo = qstyleoption_cast<const QStyleOptionComboBox *>(option);
                    return visual(r.adjusted(combo != nullptr && combo->editable ? 2 : 10, 1, -kComboArrow - 2, -1));
                }
                default: break;
            }
            break;
        case CC_SpinBox:
            switch (sub) {
                case SC_SpinBoxFrame: return r;
                case SC_SpinBoxUp: return visual(QRect(r.right() - kSpinArrow - 2, r.top() + 2, kSpinArrow, r.height() / 2 - 2));
                case SC_SpinBoxDown: return visual(QRect(r.right() - kSpinArrow - 2, r.top() + r.height() / 2, kSpinArrow, r.height() / 2 - 2));
                case SC_SpinBoxEditField: {
                    const auto *spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
                    const bool bare = spin != nullptr && spin->buttonSymbols == QAbstractSpinBox::NoButtons;
                    return visual(r.adjusted(2, 1, bare ? -2 : -kSpinArrow - 5, -1));
                }
                default: break;
            }
            break;
        case CC_ScrollBar: {
            const auto *bar = qstyleoption_cast<const QStyleOptionSlider *>(option);
            if (bar == nullptr) break;
            const bool horizontal = bar->orientation == Qt::Horizontal;
            // It stands beside the rows, not beside the titles.
            const auto *list = horizontal ? nullptr : scrolledGrid(widget);
            const QRect track = list == nullptr ? r : r.adjusted(0, std::max(0, list->viewport()->y() - widget->mapTo(list, QPoint()).y()), 0, 0);
            const int length = horizontal ? track.width() : track.height();
            const qint64 range = static_cast<qint64>(bar->maximum) - bar->minimum;
            int thumb = length;
            if (range > 0) thumb = std::max(static_cast<int>(static_cast<qint64>(length) * bar->pageStep / (range + bar->pageStep)), std::min(32, length));
            const int at = sliderPositionFromValue(bar->minimum, bar->maximum, bar->sliderPosition, length - thumb, bar->upsideDown);
            const auto span = [&](int from, int size) {
                return horizontal ? QRect(track.left() + from, track.top(), size, track.height()) : QRect(track.left(), track.top() + from, track.width(), size);
            };
            switch (sub) {
                case SC_ScrollBarGroove: return track;
                case SC_ScrollBarSlider: return span(at, thumb);
                case SC_ScrollBarSubPage: return span(0, at);
                case SC_ScrollBarAddPage: return span(at + thumb, length - at - thumb);
                default: return {};
            }
        }
        case CC_GroupBox: {
            const auto *box = qstyleoption_cast<const QStyleOptionGroupBox *>(option);
            if (box == nullptr) break;
            QFont font = widget != nullptr ? widget->font() : QApplication::font();
            font.setWeight(QFont::DemiBold);
            const QFontMetrics metrics(font);
            const bool checkable = box->subControls & SC_GroupBoxCheckBox;
            const int title = checkable || !box->text.isEmpty() ? metrics.height() + 4 : 0;
            switch (sub) {
                case SC_GroupBoxCheckBox: return visual(QRect(r.left(), r.top() + (title - kMark) / 2, kMark, kMark));
                case SC_GroupBoxLabel: return visual(QRect(r.left() + (checkable ? kMark + 7 : 0), r.top(), metrics.horizontalAdvance(box->text) + 4, title));
                case SC_GroupBoxContents:
                case SC_GroupBoxFrame: return r.adjusted(0, title, 0, 0);
                default: break;
            }
            break;
        }
        default: break;
    }
    return QProxyStyle::subControlRect(control, option, sub, widget);
}

// ---- painting

QColor ThroneStyle::fieldFill(const QWidget *widget) const {
    if (!onSheet(widget)) return m_look.well;
    return m_look.dark ? m_look.back : ThronePaint::over(m_look.wash(0.028), m_look.sheet);
}

void ThroneStyle::drawFocus(const QStyleOption *option, QPainter *p, const QRectF &rect, qreal radius) const {
    if (keyboardFocus(option)) strokeRounded(p, rect, radius, m_look.accent, 1.5);
}

void ThroneStyle::drawButtonFace(const QStyleOptionButton *option, QPainter *p, const QWidget *widget) const {
    const bool enabled = option->state & State_Enabled;
    const bool down = option->state & (State_Sunken | State_On);
    const qreal hover = hoverLevel(option, widget);
    const QRect face = option->rect.marginsRemoved(rowMargins(widget));
    if (isAccepting(option, widget)) {
        fillRounded(p, face, kControlRadius, down ? mixed(m_look.fill, Qt::black, 0.18) : mixed(m_look.fill, Qt::white, 0.12 * hover));
        return;
    }
    const bool lifted = option->features & QStyleOptionButton::DefaultButton;
    const qreal rest = option->features & QStyleOptionButton::Flat ? 0 : lifted ? m_look.controlHover : enabled ? m_look.control : m_look.control * 0.55;
    const qreal wash = down ? m_look.controlDown : rest + (m_look.controlHover - m_look.control) * hover;
    if (wash <= 0) return;
    QColor color = m_look.wash(wash);
    if (const auto *list = gridUnder(widget)) { // solid, for the soft end of the row's fill not to show in it
        ThroneLook::Row row;
        row.selected = list->selectionModel()->isSelected(list->indexAt(widget->geometry().center())) ? 1 : 0;
        color = ThronePaint::over(color, m_look.rowFill(row));
    }
    fillRounded(p, face, kControlRadius, color);
}

void ThroneStyle::drawField(const QStyleOption *option, QPainter *p, const QWidget *widget, const QColor &fill) const {
    const bool enabled = option->state & State_Enabled;
    const qreal radius = option->rect.height() <= kFieldHeight ? 6 : kControlRadius;
    const qreal focus = level(widget, Focus, enabled && option->state & State_HasFocus, 110, 140);
    const qreal hover = level(widget, FieldHover, enabled && option->state & State_MouseOver, 90, 140);
    fillRounded(p, option->rect, radius, enabled ? fill : withAlpha(fill, 0.5));
    strokeRounded(p, option->rect, radius, mixed(m_look.wash(m_look.fieldLine * (enabled ? 1 + 0.6 * hover : 0.6)), m_look.accent, focus), 1 + 0.5 * focus);
}

void ThroneStyle::drawFrame(const QStyleOption *option, QPainter *p, const QWidget *widget) const {
    const QColor base = option->palette.color(QPalette::Base);
    if (widget != nullptr && widget->isWindow()) {
        p->fillRect(option->rect, base);
        if (!onWindows11()) strokeRounded(p, option->rect, 0.5, m_look.wash(0.18), 1);
        return;
    }
    const auto *area = qobject_cast<const QAbstractScrollArea *>(widget);
    if (area == nullptr) strokeRounded(p, option->rect, kControlRadius, m_look.wash(m_look.line), 1);
    else if (isTypedArea(area)) drawField(option, p, widget, base);
    else if (!onSheet(widget)) drawPane(p, option->rect, widget, nullptr);
    else if (!fillsPage(widget)) strokeRounded(p, option->rect, kControlRadius, m_look.wash(m_look.fieldLine), 1);
}

// A tab widget's pane or what lies behind a list. In a grid the titles lie on a brighter tone, which fades down to the line under them.
void ThroneStyle::drawPane(QPainter *p, const QRect &rect, const QWidget *widget, const QAbstractItemView *list) const {
    const QRectF pane = snapped(p, rect);
    fillRounded(p, pane, kPaneRadius, m_look.sheet);
    if (const QHeaderView *titles = list != nullptr ? titlesOf(list) : nullptr; titles != nullptr && !titles->isHidden()) {
        const int end = list->viewport()->mapTo(widget, QPoint()).y() - kTitleGap;
        const QRectF band = snapped(p, QRectF(rect.left(), rect.top(), rect.width(), end - rect.top()));
        QLinearGradient melt(band.topLeft(), band.bottomLeft());
        melt.setColorAt(0, m_look.band);
        melt.setColorAt(0.35, mixed(m_look.sheet, m_look.band, 0.92));
        melt.setColorAt(1, m_look.sheet);
        fillRounded(p, band, kPaneRadius, melt, Qt::BottomEdge);
        lineBelow(p, band.adjusted(kGridSide, 0, -kGridSide, 0), m_look.wash(m_look.titleLine));
    }
    strokeRounded(p, pane, kPaneRadius, m_look.sheetWash(m_look.paneLine), thinLine(p));
}

void ThroneStyle::drawCheckMark(const QStyleOption *option, QPainter *p, const QRectF &box, const QColor &fill, qreal ticked, qreal hover, bool partly) const {
    const bool enabled = option->state & State_Enabled;
    const QRectF face = box.adjusted(0.5, 0.5, -0.5, -0.5);
    if (ticked < 1) strokeRounded(p, face, 4.5, m_look.wash((enabled ? 0.46 + 0.25 * hover : 0.26) * (1 - ticked)), 1.25);
    if (ticked <= 0) return;
    fillRounded(p, face, 4.5, withAlpha(fill, ticked * (enabled ? 1 : 0.45)));
    if (partly) fillRounded(p, QRectF(box.center().x() - 3.5, box.center().y() - 0.9, 7, 1.8), 0.9, withAlpha(m_look.onFill, ticked));
    else ThronePaint::tick(p, box, m_look.onFill, ticked);
}

void ThroneStyle::drawRow(const QStyleOptionViewItem *option, QPainter *p, const QWidget *widget) const {
    if (option->backgroundBrush.style() != Qt::NoBrush) p->fillRect(option->rect, option->backgroundBrush);
    const bool selected = option->state & State_Selected;
    const auto *table = qobject_cast<const QTableView *>(widget);
    const bool inGrid = gridList(widget) != nullptr;
    if (inGrid && !selectsCells(table)) return; // the row itself shows these
    if (const auto *tree = qobject_cast<const QTreeView *>(widget)) {
        // The row itself already painted its hover.
        if (selected) fillTreeRow(p, tree, option->rect, m_look.wash(m_look.selected));
        return;
    }
    const bool hover = option->state & State_MouseOver && option->state & State_Enabled && (table == nullptr || selectsCells(table));
    if (!selected && !hover) return;
    if (inGrid) {
        fillRounded(p, cellFace(p, option->rect), kCellRadius, m_look.wash(selected ? m_look.rowSelected : m_look.rowHover));
        return;
    }
    const QRectF band = QRectF(option->rect).adjusted(0, 0.5, 0, -0.5);
    const QColor wash = m_look.wash(selected ? m_look.selected : m_look.hover);
    if (selected && table != nullptr) fillTableCell(p, table, band, wash);
    else fillRounded(p, band, kRowRadius, wash);
}

// Qt paints a row in pieces, one per column and one for a tree's branch: each shows its part of the whole.
void ThroneStyle::drawGridCell(const QStyleOptionViewItem *option, QPainter *p, const QAbstractItemView *list) const {
    const QRect &cell = option->rect;
    const auto *table = qobject_cast<const QTableView *>(list);
    // Qt leaves the selection out of a tree's or a list's rows, and tells a table only about the hovered cell.
    const auto indexAt = [&](int y) { return list->indexAt(QPoint(cell.center().x(), y)); };
    const auto rowOf = [&](const QModelIndex &index) {
        ThroneLook::Row row;
        row.exists = index.isValid();
        row.selected = row.exists && !selectsCells(table) && list->selectionModel()->isSelected(index) ? 1 : 0;
        row.line = m_look.rowLine;
        return row;
    };
    const QModelIndex own = indexAt(cell.center().y()), above = indexAt(cell.top() - 1);
    // A tree also names its first row for what lies above it.
    std::array rows{rowOf(above == own ? QModelIndex() : above), rowOf(own), rowOf(indexAt(cell.bottom() + 1))};
    if (table == nullptr && option->state & State_MouseOver && option->state & State_Enabled) rows[1].hover = 1;
    p->save();
    p->setClipRect(snapped(p, cell), Qt::IntersectClip);
    ThronePaint::gridRow(p, m_look, gridRow(list, cell), rows, openSide(list));
    p->restore();
}

void ThroneStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *p, const QWidget *widget) const {
    const bool enabled = option->state & State_Enabled;
    const bool on = option->state & State_On;
    switch (element) {
        case PE_FrameFocusRect: {
            const QColor ring = withAlpha(m_look.accent, 0.8);
            // Where Qt outlines a tree's whole row, it names the tree only as the style object, and always claims that the keyboard is in use.
            if (const auto *tree = widget == nullptr ? gridList(qobject_cast<QWidget *>(option->styleObject)) : nullptr) {
                const QRectF row = gridRow(tree, option->rect);
                if (tree->window()->testAttribute(Qt::WA_KeyboardFocusChange) && !tree->selectionModel()->isSelected(tree->indexAt(row.center().toPoint())))
                    strokeRounded(p, fillFace(p, row, openSide(tree)), ThronePaint::kFillRadius, ring, 1);
            } else if (gridList(widget) != nullptr) {
                if (option->state & State_Item) strokeRounded(p, cellFace(p, option->rect), kCellRadius, ring, 1);
            } else if (option->state & State_Item) strokeRounded(p, QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5), kRowRadius - 1, ring, 1);
            else drawFocus(option, p, option->rect, kControlRadius);
            return;
        }
        case PE_PanelButtonCommand:
            if (const auto *button = qstyleoption_cast<const QStyleOptionButton *>(option)) drawButtonFace(button, p, widget);
            return;
        case PE_PanelButtonTool: {
            const qreal wash = std::max(m_look.controlHover * hoverLevel(option, widget), option->state & (State_Sunken | State_On) ? m_look.selected + 0.02 : 0);
            if (wash > 0) fillRounded(p, option->rect, 6, m_look.wash(wash));
            return;
        }
        case PE_FrameDefaultButton:
        case PE_FrameTabBarBase:
        case PE_FrameStatusBarItem:
        case PE_FrameLineEdit:
        case PE_FrameGroupBox:
        case PE_FrameMenu:
        case PE_IndicatorHeaderArrow:
        case PE_PanelScrollAreaCorner: return;
        case PE_FrameTabWidget: drawPane(p, option->rect, widget, openList(widget)); return;
        case PE_PanelLineEdit: {
            const auto *frame = qstyleoption_cast<const QStyleOptionFrame *>(option);
            if (frame != nullptr && frame->lineWidth <= 0) return;
            const QWidget *holder = widget != nullptr ? widget->parentWidget() : nullptr;
            if (qobject_cast<const QAbstractSpinBox *>(holder) || qobject_cast<const QComboBox *>(holder)) return;
            drawField(option, p, widget, fieldFill(widget));
            return;
        }
        case PE_Frame: drawFrame(option, p, widget); return;
        case PE_PanelMenu:
            if (const auto *menu = qobject_cast<const QMenu *>(widget); menu && m_menus->isStyledMenu(menu)) {
                m_menus->drawPanel(menu, p, m_look);
                return;
            }
            [[fallthrough]];
        case PE_PanelTipLabel:
            p->fillRect(option->rect, m_look.popup);
            if (element == PE_PanelTipLabel || !onWindows11()) strokeRounded(p, option->rect, 0.5, m_look.wash(0.18), 1);
            return;
        case PE_IndicatorCheckBox: {
            const QVariant mode = widget != nullptr ? widget->property("lookMode") : QVariant();
            const bool partly = option->state & State_NoChange;
            drawCheckMark(option, p, option->rect, mode.isValid() ? m_look.modeTone(static_cast<ThroneLook::Mode>(mode.toInt())) : m_look.fill,
                          level(widget, Tick, on || partly, 130, 110), hoverLevel(option, widget), partly);
            return;
        }
        case PE_IndicatorItemViewItemCheck: {
            const bool partly = option->state & State_NoChange;
            drawCheckMark(option, p, QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5), m_look.fill, on || partly ? 1 : 0, 0, partly);
            return;
        }
        case PE_IndicatorRadioButton: {
            const QRectF box = QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5);
            // Without a style object one button stands in for many rows, so nothing may fade between them.
            const QWidget *owner = option->styleObject != nullptr ? widget : nullptr;
            const qreal picked = level(owner, Tick, on, 130, 110);
            const qreal hover = hoverLevel(option, owner);
            if (picked < 1) strokeRounded(p, box, box.width() / 2, m_look.wash((enabled ? 0.46 + 0.25 * hover : 0.26) * (1 - picked)), 1.25);
            if (picked > 0) {
                const qreal dot = 3 * picked;
                fillRounded(p, box, box.width() / 2, withAlpha(m_look.fill, picked * (enabled ? 1 : 0.45)));
                fillRounded(p, QRectF(box.center() - QPointF(dot, dot), QSizeF(2 * dot, 2 * dot)), dot, m_look.onFill);
            }
            return;
        }
        case PE_IndicatorArrowDown:
        case PE_IndicatorArrowLeft:
        case PE_IndicatorArrowUp:
        case PE_IndicatorArrowRight: {
            const int turns = element == PE_IndicatorArrowDown ? 0 : element == PE_IndicatorArrowLeft ? 1 : element == PE_IndicatorArrowUp ? 2 : 3;
            ThronePaint::chevron(p, QRectF(option->rect).center(), 3.5, whenEnabled(option, m_look.ink2), turns);
            return;
        }
        case PE_IndicatorBranch:
            if (option->state & State_Children) {
                const int closed = option->direction == Qt::RightToLeft ? 1 : 3;
                const qreal line = gridList(widget) != nullptr ? kLineRoom : 0;
                ThronePaint::chevron(p, QRectF(option->rect).center() + QPointF(0, 0.8 - line / 2), 3.3, m_look.ink2, option->state & State_Open ? 0 : closed);
            }
            return;
        // Tabs that go on under the scroll arrows fade out.
        case PE_IndicatorTabTearLeft:
        case PE_IndicatorTabTearRight: {
            const QRectF r = option->rect;
            const bool fadesRight = (element == PE_IndicatorTabTearLeft) == (option->direction != Qt::RightToLeft);
            QLinearGradient fade(fadesRight ? r.topLeft() : r.topRight(), fadesRight ? r.topRight() : r.topLeft());
            fade.setColorAt(0, m_look.back);
            fade.setColorAt(1, withAlpha(m_look.back, 0));
            p->fillRect(r.adjusted(0, 0, 0, -1), fade);
            return;
        }
        case PE_IndicatorItemViewItemDrop: {
            const QRectF r = option->rect;
            if (option->rect.height() <= 1) fillRounded(p, QRectF(r.left() + 6, r.top() - 1, r.width() - 12, 2), 1, m_look.accent);
            else strokeRounded(p, r, kRowRadius, m_look.accent, 1.5);
            return;
        }
        case PE_PanelItemViewRow: {
            const auto *row = qstyleoption_cast<const QStyleOptionViewItem *>(option);
            if (row == nullptr) return;
            // A list passes its viewport as the widget.
            if (const auto *list = gridList(row->widget)) {
                if (list->alternatingRowColors()) drawGridCell(row, p, list);
            } else if (const auto *tree = qobject_cast<const QTreeView *>(widget)) {
                // Selected comes here only for the branch; the other pieces get theirs in drawRow().
                const qreal wash = option->state & State_Selected ? m_look.selected : enabled && option->state & State_MouseOver ? m_look.hover : 0;
                if (wash > 0) fillTreeRow(p, tree, option->rect, m_look.wash(wash));
            }
            return;
        }
        case PE_PanelItemViewItem:
            if (const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(option)) drawRow(item, p, widget);
            return;
        default: QProxyStyle::drawPrimitive(element, option, p, widget);
    }
}

void ThroneStyle::drawTab(const QStyleOptionTab *option, QPainter *p, const QWidget *widget) const {
    const auto *bar = qobject_cast<const QTabBar *>(widget);
    const QRectF r = option->rect;
    if (!(option->state & State_Selected)) {
        const qreal hover = level(widget, FirstTab + option->tabIndex, option->state & State_MouseOver && option->state & State_Enabled, 90, 140);
        if (hover > 0) fillRounded(p, r.adjusted(kTabFoot - 4, 3, -(kTabFoot - 4), -4), kRowRadius, m_look.wash(m_look.hover * hover));
        return;
    }
    const QRectF target = r.adjusted(kTabFoot, 1, -kTabFoot, 0);
    const QRectF body = option->position == kDraggedTab ? target : tabShape(bar, option->tabIndex, target);
    constexpr qreal R = 2 * kTabRadius, F = 2 * kTabFoot;
    // The outline's middle. The pane's own lies in the last pixel under the bar: the feet end on it, and between them the tab covers it.
    const qreal thin = thinLine(p), half = thin / 2;
    const qreal foot = snapped(p, QRectF(r.left(), r.bottom() - 1, 1, 1)).top() + half;
    const QRectF line = snapped(p, body).adjusted(half, half, -half, 0);
    QPainterPath edge(QPointF(line.left() - kTabFoot - 1, foot));
    edge.lineTo(line.left() - kTabFoot, foot);
    edge.arcTo(QRectF(line.left() - F, foot - F, F, F), 270, 90);
    edge.arcTo(QRectF(line.left(), line.top(), R, R), 180, -90);
    edge.arcTo(QRectF(line.right() - R, line.top(), R, R), 90, -90);
    edge.arcTo(QRectF(line.right(), foot - F, F, F), 180, 90);
    edge.lineTo(line.right() + kTabFoot + 1, foot);
    QPainterPath shape = edge;
    shape.lineTo(line.right() + kTabFoot, r.bottom());
    shape.lineTo(line.left() - kTabFoot, r.bottom());
    shape.closeSubpath();
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->fillPath(shape, bar != nullptr && openList(bar->parentWidget()) != nullptr ? m_look.band : m_look.sheet);
    p->strokePath(edge, QPen(m_look.sheetWash(m_look.paneLine), thin, Qt::SolidLine, Qt::FlatCap));
    // The selected tab is painted last, so on its way the shape covers the labels it passes.
    if (bar != nullptr && body != target) {
        p->setPen(m_look.ink2);
        for (int i = 0; i < bar->count(); ++i) {
            if (i != option->tabIndex && bar->isTabVisible(i) && QRectF(bar->tabRect(i)).intersects(body))
                p->drawText(bar->tabRect(i), Qt::AlignCenter | Qt::TextHideMnemonic, bar->tabText(i));
        }
    }
    p->restore();
}

void ThroneStyle::drawTabLabel(const QStyleOptionTab *option, QPainter *p, const QWidget *widget) const {
    const bool selected = option->state & State_Selected;
    const qreal lit = selected ? 1 : level(widget, FirstTab + option->tabIndex, option->state & State_MouseOver && option->state & State_Enabled, 90, 140);
    const QRect r = option->rect;
    p->save();
    p->setPen(whenEnabled(option, mixed(m_look.ink2, m_look.ink, lit)));
    if (option->icon.isNull()) {
        p->drawText(r, Qt::AlignCenter | Qt::TextHideMnemonic, option->text);
    } else {
        const QSize icon = option->iconSize.isValid() ? option->iconSize : QSize(kMark, kMark);
        const int text = option->fontMetrics.size(Qt::TextHideMnemonic, option->text).width();
        const int left = r.center().x() - (icon.width() + 6 + text) / 2;
        const auto visual = [&](int x, int width) { return visualRect(option->direction, r, QRect(x, r.top(), width, r.height())); };
        option->icon.paint(p, visual(left, icon.width()), Qt::AlignCenter, option->state & State_Enabled ? QIcon::Normal : QIcon::Disabled);
        p->drawText(visual(left + icon.width() + 6, text), Qt::AlignCenter | Qt::TextHideMnemonic, option->text);
    }
    p->restore();
    if (selected) drawFocus(option, p, r.adjusted(kTabFoot + 3, 4, -kTabFoot - 3, -3), 5);
}

void ThroneStyle::drawControl(ControlElement element, const QStyleOption *option, QPainter *p, const QWidget *widget) const {
    switch (element) {
        case CE_PushButtonBevel: drawPrimitive(PE_PanelButtonCommand, option, p, widget); return;
        case CE_PushButtonLabel: {
            const auto *button = qstyleoption_cast<const QStyleOptionButton *>(option);
            if (button == nullptr) return;
            QStyleOptionButton label(*button);
            label.rect = button->rect.marginsRemoved(rowMargins(widget));
            if (isAccepting(button, widget)) label.palette.setColor(QPalette::ButtonText, m_look.onFill);
            if (button->features & QStyleOptionButton::HasMenu) {
                const QRect r = label.rect;
                const QRectF arrow = visualRect(option->direction, r, QRect(r.right() - 18, r.top(), 14, r.height()));
                ThronePaint::chevron(p, arrow.center(), 3.5, whenEnabled(option, m_look.ink2));
                label.rect = visualRect(option->direction, r, r.adjusted(0, 0, -14, 0));
                label.features &= ~QStyleOptionButton::HasMenu;
            }
            QProxyStyle::drawControl(element, &label, p, widget);
            return;
        }
        case CE_TabBarTabShape:
            if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option)) drawTab(tab, p, widget);
            return;
        case CE_TabBarTabLabel:
            if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option)) drawTabLabel(tab, p, widget);
            return;
        case CE_CheckBox:
        case CE_RadioButton: {
            // Qt's own version asks itself, not the proxy, where the mark and the text go.
            const auto *button = qstyleoption_cast<const QStyleOptionButton *>(option);
            if (button == nullptr) return;
            const bool radio = element == CE_RadioButton;
            QStyleOptionButton part(*button);
            part.rect = subElementRect(radio ? SE_RadioButtonIndicator : SE_CheckBoxIndicator, button, widget);
            drawPrimitive(radio ? PE_IndicatorRadioButton : PE_IndicatorCheckBox, &part, p, widget);
            part.rect = subElementRect(radio ? SE_RadioButtonContents : SE_CheckBoxContents, button, widget);
            drawControl(radio ? CE_RadioButtonLabel : CE_CheckBoxLabel, &part, p, widget);
            if (keyboardFocus(option)) strokeRounded(p, QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5), 4, withAlpha(m_look.accent, 0.8), 1);
            return;
        }
        case CE_Header: {
            const auto *header = qstyleoption_cast<const QStyleOptionHeader *>(option);
            if (header == nullptr) return;
            QStyleOptionHeader label(*header);
            label.rect = subElementRect(SE_HeaderLabel, option, widget);
            p->save();
            p->setClipRect(option->rect, Qt::IntersectClip);
            drawControl(CE_HeaderSection, option, p, widget);
            drawControl(CE_HeaderLabel, &label, p, widget);
            p->restore();
            return;
        }
        case CE_HeaderSection: {
            if (widget != nullptr && gridList(widget->parentWidget()) != nullptr) return;
            drawControl(CE_HeaderEmptyArea, option, p, widget);
            const auto *header = qstyleoption_cast<const QStyleOptionHeader *>(option);
            if (header == nullptr || header->orientation != Qt::Horizontal || header->position == QStyleOptionHeader::OnlyOneSection) return;
            const bool mirrored = option->direction == Qt::RightToLeft;
            // Mirrored, Qt calls the leftmost section the beginning.
            if (header->position == (mirrored ? QStyleOptionHeader::Beginning : QStyleOptionHeader::End)) return;
            const QRect strip = headerStrip(header, false);
            const qreal x = (mirrored ? strip.left() : strip.right()) + 0.5;
            hairline(p, QLineF(x, strip.center().y() - 4, x, strip.center().y() + 7), m_look.wash(0.15));
            return;
        }
        case CE_HeaderEmptyArea:
            if (widget == nullptr || gridList(widget->parentWidget()) == nullptr) p->fillRect(option->rect, m_look.sheet);
            return;
        case CE_HeaderLabel: {
            const auto *header = qstyleoption_cast<const QStyleOptionHeader *>(option);
            if (header == nullptr) return;
            const bool sorted = header->sortIndicator != QStyleOptionHeader::None;
            const QRect strip = headerStrip(header, widget != nullptr && gridList(widget->parentWidget()) != nullptr);
            const QString text = header->fontMetrics.elidedText(header->text, Qt::ElideRight, strip.width() - (sorted ? 14 : 0));
            const Qt::Alignment align = header->orientation == Qt::Horizontal ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter;
            p->save();
            p->setPen(sorted || option->state & State_MouseOver ? m_look.ink : m_look.ink2);
            p->drawText(strip, static_cast<int>(align), text);
            p->restore();
            if (sorted) {
                const int past = header->fontMetrics.horizontalAdvance(text) + 9;
                const int x = option->direction == Qt::RightToLeft ? strip.right() - past : strip.left() + past;
                ThronePaint::chevron(p, QPointF(x, strip.center().y() + 1), 3, m_look.ink2, header->sortIndicator == QStyleOptionHeader::SortDown ? 2 : 0, 1.3);
            }
            return;
        }
        case CE_Splitter: {
            const qreal hover = hoverLevel(option, widget);
            const QSizeF grip = option->rect.width() > option->rect.height() ? QSizeF(34, 3) : QSizeF(3, 34);
            fillRounded(p, QRectF(QRectF(option->rect).center() - QPointF(grip.width() / 2, grip.height() / 2), grip), 1.5, m_look.wash(0.15 + 0.17 * hover));
            return;
        }
        case CE_MenuItem:
            if (const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option)) drawMenuItem(item, p, widget);
            return;
        case CE_MenuEmptyArea: return;
        case CE_ComboBoxLabel: {
            const auto *combo = qstyleoption_cast<const QStyleOptionComboBox *>(option);
            if (combo == nullptr) return;
            const QRect field = subControlRect(CC_ComboBox, combo, SC_ComboBoxEditField, widget);
            const int icon = combo->currentIcon.isNull() ? 0 : combo->iconSize.width() + 6;
            const auto visual = [&](int from, int width) {
                return visualRect(option->direction, field, QRect(field.left() + from, field.top(), width, field.height()));
            };
            if (icon > 0) combo->currentIcon.paint(p, visual(0, combo->iconSize.width()), Qt::AlignCenter, option->state & State_Enabled ? QIcon::Normal : QIcon::Disabled);
            if (combo->editable || combo->currentText.isEmpty()) return;
            p->save();
            p->setPen(option->palette.color(QPalette::ButtonText));
            p->drawText(visual(icon, field.width() - icon), visualAlignment(option->direction, Qt::AlignLeft | Qt::AlignVCenter),
                        combo->fontMetrics.elidedText(combo->currentText, Qt::ElideRight, field.width() - icon));
            p->restore();
            return;
        }
        case CE_ItemViewItem: {
            const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(option);
            if (item == nullptr) return;
            drawPrimitive(PE_PanelItemViewItem, item, p, widget);
            if (keyboardFocus(item) && !(item->state & State_Selected)) {
                QStyleOptionViewItem focus(*item);
                focus.state |= State_Item;
                drawPrimitive(PE_FrameFocusRect, &focus, p, widget);
            }
            // A selected row is only washed over, so its text and icon stay as they are.
            QStyleOptionViewItem plain(*item);
            plain.state &= ~(State_Selected | State_MouseOver | State_HasFocus);
            plain.backgroundBrush = Qt::NoBrush;
            // In the middle of what the line leaves. The profile table sees to that itself.
            if (const auto *list = gridList(widget); list != nullptr && list->alternatingRowColors()) {
                const int room = qobject_cast<const QListView *>(list) != nullptr ? 0 : kRowPadding - kLineRoom / 2;
                plain.rect.adjust(0, room, 0, -room - kLineRoom);
            }
            QProxyStyle::drawControl(element, &plain, p, widget);
            return;
        }
        case CE_ShapedFrame: {
            if (const auto *list = gridList(widget)) {
                if (paneOf(list) == nullptr) drawPane(p, option->rect, list, list);
                return;
            }
            const auto *frame = qstyleoption_cast<const QStyleOptionFrame *>(option);
            if (frame == nullptr || (frame->frameShape != QFrame::HLine && frame->frameShape != QFrame::VLine)) break;
            const QRectF r = option->rect;
            const QPointF c = r.center();
            hairline(p, frame->frameShape == QFrame::HLine ? QLineF(r.left(), c.y(), r.right(), c.y()) : QLineF(c.x(), r.top() + 3, c.x(), r.bottom() - 3),
                     m_look.wash(m_look.line * 1.5));
            return;
        }
        // With a stylesheet set, a progress bar comes only in these pieces.
        case CE_ProgressBarGroove:
        case CE_ProgressBarContents:
        case CE_ProgressBarLabel:
            if (const auto *bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option)) drawProgress(element, bar, p, widget);
            return;
        default: break;
    }
    QProxyStyle::drawControl(element, option, p, widget);
}

void ThroneStyle::drawMenuItem(const QStyleOptionMenuItem *option, QPainter *p, const QWidget *widget) const {
    const QRect r = option->rect;
    const auto visual = [&](const QRect &logical) { return visualRect(option->direction, r, logical); };
    if (option->menuItemType == QStyleOptionMenuItem::Separator) {
        int from = r.left() + 8;
        if (!option->text.isEmpty()) {
            const int text = option->fontMetrics.horizontalAdvance(option->text);
            p->save();
            p->setFont(option->font);
            p->setPen(m_look.ink2);
            p->drawText(visual(QRect(r.left() + kMenuText, r.top() + 2, text + 2, r.height() - 2)), Qt::AlignCenter | Qt::TextHideMnemonic, option->text);
            p->restore();
            from = r.left() + kMenuText + text + 8;
        }
        const QRectF line = visual(QRect(from, r.center().y() + 1, r.right() - 8 - from + 1, 1));
        hairline(p, QLineF(line.left(), line.center().y(), line.right(), line.center().y()), m_look.wash(m_look.line));
        return;
    }
    const bool enabled = option->state & State_Enabled;
    const auto *menu = qobject_cast<const QMenu *>(widget);
    Qt::Edges join;
    bool openSubmenu = false;
    if (menu && option->menuItemType == QStyleOptionMenuItem::SubMenu) {
        const auto *action = menu->actionAt(r.center());
        const auto *child = action ? action->menu() : nullptr;
        if (child) {
            openSubmenu = child->isVisible();
            join = m_menus->joinedEdges(child);
        }
    }
    if (enabled && ((option->state & State_Selected) || openSubmenu || join)) {
        const QRect row = m_menus->isSubmenu(menu)
                              ? r.adjusted(0, ThroneMenuChrome::kSubmenuInset, 0, -ThroneMenuChrome::kSubmenuInset)
                              : r;
        fillRounded(p, row, kRowRadius, m_look.wash(m_look.selected - 0.015));
    }

    const MenuColumns columns = menuColumns(option, widget);
    const auto slot = [&](int left) { return visual(QRect(r.left() + left, r.center().y() - 7, kMark, kMark)); };
    if (option->checked) {
        const QColor mark = whenEnabled(option, m_look.accent);
        const int tick = columns.trailingMark ? r.width() - kMenuEnd - kMark / 2 : columns.tick;
        const QRectF box = QRectF(slot(tick)).translated(0, -0.5);
        if (!columns.trailingMark && option->checkType == QStyleOptionMenuItem::Exclusive) {
            fillRounded(p, QRectF(box.center() - QPointF(2.5, 2.5), QSizeF(5, 5)), 2.5, mark);
        } else {
            ThronePaint::tick(p, box, mark);
        }
    }
    if (!option->icon.isNull() && (columns.trailingMark || !option->checked || columns.icon != columns.tick))
        option->icon.paint(p, slot(columns.icon), Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);

    const qsizetype tab = option->text.indexOf(QLatin1Char('\t'));
    p->save();
    p->setFont(option->font);
    p->setPen(option->palette.color(QPalette::Text));
    p->drawText(visual(r.adjusted(columns.text, 0, 0, 0)), visualAlignment(option->direction, Qt::AlignLeft | Qt::AlignVCenter) | Qt::TextHideMnemonic,
                tab < 0 ? option->text : option->text.left(tab));
    if (tab >= 0) {
        p->setPen(whenEnabled(option, m_look.ink2));
        const int inset = kMenuText + columns.trailingMark + (option->menuItemType == QStyleOptionMenuItem::SubMenu ? kMenuEnd : 0);
        p->drawText(visual(r.adjusted(0, 0, -inset, 0)), visualAlignment(option->direction, Qt::AlignRight | Qt::AlignVCenter), option->text.mid(tab + 1));
    }
    p->restore();
    if (option->menuItemType == QStyleOptionMenuItem::SubMenu) {
        // A popup can flip at the screen edge. Turn the arrow in its own
        // column so it never lands on the start of the label.
        const bool mirrored = option->direction == Qt::RightToLeft;
        const bool pointsLeft = join ? join.testFlag(Qt::RightEdge) : mirrored;
        const int inset = columns.arrow + columns.trailingMark;
        ThronePaint::chevron(p, QPointF(mirrored ? r.left() + inset : r.right() - inset, r.center().y() + 0.5), 3.3, whenEnabled(option, m_look.ink2), pointsLeft ? 1 : 3);
    }
}

void ThroneStyle::drawToolButton(const QStyleOptionToolButton *option, QPainter *p, const QWidget *widget) const {
    const QRect r = option->rect;
    const bool enabled = option->state & State_Enabled;
    const bool tile = isTile(option), menuWord = isMenuWord(option);
    const qreal radius = tile ? kPaneRadius : menuWord ? kControlRadius : 6;
    const qreal rest = tile ? m_look.control * 0.72 : menuWord ? m_look.control : 0;
    const qreal lit = tile || menuWord ? m_look.controlHover : m_look.controlHover * 0.9;
    qreal wash = rest + (lit - rest) * hoverLevel(option, widget);
    if (option->state & (State_Sunken | State_On)) wash = std::max(wash, m_look.selected + (tile ? 0.03 : 0));
    m_menus->trackToolButton(option, widget);
    const auto *button = tile ? qobject_cast<const QToolButton *>(widget) : nullptr;
    const auto join = button ? m_menus->buttonJoin(button) : Qt::Edges();
    if (join) {
        // Clip the touching pair of corners so no line crosses the join.
        QRectF cap = snapped(p, r);
        if (join & Qt::TopEdge) cap.adjust(0, 0, 0, radius);
        else cap.adjust(0, -radius, 0, 0);
        p->save();
        p->setClipRect(r, Qt::IntersectClip);
        fillRounded(p, cap, radius, m_look.popup);
        strokeRounded(p, cap, radius, m_look.wash(0.18), thinLine(p));
        p->restore();
    } else if (wash > 0) {
        fillRounded(p, r, radius, m_look.wash(wash));
    }
    if (!join) drawFocus(option, p, r, radius);

    const auto visual = [&](const QRect &logical) { return visualRect(option->direction, r, logical); };
    const QIcon::Mode mode = enabled ? QIcon::Normal : QIcon::Disabled;
    const QIcon::State state = option->state & State_On ? QIcon::On : QIcon::Off;
    const QSize icon = option->iconSize;
    p->save();
    p->setPen(option->palette.color(QPalette::ButtonText));
    p->setFont(option->font);
    if (tile) {
        const int line = option->fontMetrics.height();
        const int top = r.top() + (r.height() - (icon.height() + 3 + line)) / 2;
        option->icon.paint(p, QRect(r.left() + (r.width() - icon.width() + 1) / 2, top, icon.width(), icon.height()), Qt::AlignCenter, mode, state);
        p->drawText(QRect(r.left(), top + icon.height() + 3, r.width(), line), Qt::AlignCenter | Qt::TextHideMnemonic, option->text);
    } else {
        const QRect room = menuWord ? r.adjusted(10, 0, -kComboArrow, 0) : r;
        const bool hasIcon = !option->icon.isNull() && option->toolButtonStyle != Qt::ToolButtonTextOnly;
        const bool hasText = !option->text.isEmpty() && (option->toolButtonStyle != Qt::ToolButtonIconOnly || option->icon.isNull());
        const int before = hasIcon ? icon.width() + (hasText ? 5 : 0) : 0;
        const QString text = hasText ? option->fontMetrics.elidedText(option->text, Qt::ElideRight, room.width() - before, Qt::TextHideMnemonic) : QString();
        const int width = hasText ? option->fontMetrics.size(Qt::TextHideMnemonic, text).width() : 0;
        const int left = room.left() + (room.width() - before - width + 1) / 2;
        if (hasIcon) option->icon.paint(p, visual(QRect(left, r.top() + (r.height() - icon.height() + 1) / 2, icon.width(), icon.height())), Qt::AlignCenter, mode, state);
        if (hasText) p->drawText(visual(QRect(left + before, r.top(), width, r.height())), Qt::AlignCenter | Qt::TextDontClip | Qt::TextHideMnemonic, text);
        if (menuWord) ThronePaint::chevron(p, QRectF(visual(QRect(r.right() - kComboArrow + 1, r.top(), kComboArrow, r.height()))).center() + QPointF(0, 0.5), 3.6, whenEnabled(option, m_look.ink2));
    }
    p->restore();
}

void ThroneStyle::drawProgress(ControlElement part, const QStyleOptionProgressBar *option, QPainter *p, const QWidget *widget) const {
    const QRect r = option->rect;
    if (part == CE_ProgressBarLabel) {
        p->save();
        p->setPen(m_look.ink2);
        p->drawText(r, static_cast<int>(visualAlignment(option->direction, Qt::AlignRight | Qt::AlignVCenter)), option->text);
        p->restore();
        return;
    }
    const qreal thick = std::min(6, r.height());
    const QRectF track(r.left(), r.top() + std::floor((r.height() - thick) / 2), r.width(), thick);
    if (part == CE_ProgressBarGroove) {
        fillRounded(p, track, thick / 2, m_look.wash(0.12));
        return;
    }

    QRectF filled = track;
    if (option->maximum <= option->minimum) {
        // Slides in at one end and out at the other.
        filled.setWidth(track.width() * 0.3);
        filled.moveLeft(track.left() - filled.width() + (track.width() + filled.width()) * busyPhase(widget));
        filled &= track;
    } else {
        const qreal share = std::clamp<qreal>(static_cast<qreal>(option->progress - option->minimum) / (option->maximum - option->minimum), 0, 1);
        if (share <= 0) return;
        filled.setWidth(std::max(thick, track.width() * share));
    }
    if ((option->direction == Qt::RightToLeft) != option->invertedAppearance) filled.moveRight(track.left() + track.right() - filled.left());
    fillRounded(p, filled, thick / 2, whenEnabled(option, m_look.fill));
}

void ThroneStyle::drawScrollBar(const QStyleOptionSlider *option, QPainter *p, const QWidget *widget) const {
    if (option->maximum <= option->minimum) return;
    const qreal hover = level(widget, Hover, option->state & (State_MouseOver | State_Sunken), 110, 200);
    const QRectF slider = subControlRect(CC_ScrollBar, option, SC_ScrollBarSlider, widget);
    const qreal thick = 5 + 2 * hover;
    const bool horizontal = option->orientation == Qt::Horizontal;
    // Between a grid's rows and its outline, or near the edge of what it scrolls.
    const qreal off = scrolledGrid(widget) != nullptr ? ((horizontal ? slider.height() : slider.width()) - thick) / 2 : 2;
    QRectF thumb(slider.right() - off - thick, slider.top() + 2, thick, slider.height() - 4);
    if (horizontal) thumb = QRectF(slider.left() + 2, slider.bottom() - off - thick, slider.width() - 4, thick);
    fillRounded(p, thumb, thick / 2, m_look.wash(0.20 + 0.18 * hover));
}

void ThroneStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex *option, QPainter *p, const QWidget *widget) const {
    const bool enabled = option->state & State_Enabled;
    switch (control) {
        case CC_ToolButton:
            if (const auto *button = qstyleoption_cast<const QStyleOptionToolButton *>(option)) drawToolButton(button, p, widget);
            return;
        case CC_ScrollBar:
            if (const auto *bar = qstyleoption_cast<const QStyleOptionSlider *>(option)) drawScrollBar(bar, p, widget);
            return;
        case CC_ComboBox: {
            const auto *combo = qstyleoption_cast<const QStyleOptionComboBox *>(option);
            if (combo == nullptr) return;
            if (combo->editable) {
                drawField(option, p, widget, fieldFill(widget));
            } else {
                QStyleOptionButton face;
                face.QStyleOption::operator=(*option);
                face.features = combo->frame ? QStyleOptionButton::None : QStyleOptionButton::Flat;
                drawButtonFace(&face, p, widget);
                drawFocus(option, p, option->rect, kControlRadius);
            }
            const QRectF arrow = subControlRect(CC_ComboBox, option, SC_ComboBoxArrow, widget);
            ThronePaint::chevron(p, arrow.center() + QPointF(option->direction == Qt::RightToLeft ? 1 : -1, 0.5), 3.6, whenEnabled(option, m_look.ink2));
            return;
        }
        case CC_SpinBox: {
            const auto *spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
            if (spin == nullptr) return;
            if (spin->frame) drawField(option, p, widget, fieldFill(widget));
            if (spin->buttonSymbols == QAbstractSpinBox::NoButtons) return;
            const auto step = [&](SubControl sub, QAbstractSpinBox::StepEnabledFlag direction, int turns) {
                const QRectF box = subControlRect(CC_SpinBox, option, sub, widget);
                const bool can = enabled && spin->stepEnabled & direction;
                if (can && option->activeSubControls == sub && option->state & State_MouseOver) fillRounded(p, box.adjusted(1, 1, -1, -1), 4, m_look.wash(m_look.controlHover));
                ThronePaint::chevron(p, box.center() + QPointF(0, 0.5), 2.9, can ? m_look.ink2 : withAlpha(m_look.ink2, 0.4), turns, 1.3);
            };
            step(SC_SpinBoxUp, QAbstractSpinBox::StepUpEnabled, 2);
            step(SC_SpinBoxDown, QAbstractSpinBox::StepDownEnabled, 0);
            return;
        }
        case CC_GroupBox: {
            const auto *box = qstyleoption_cast<const QStyleOptionGroupBox *>(option);
            if (box == nullptr) return;
            const QRect label = subControlRect(CC_GroupBox, option, SC_GroupBoxLabel, widget);
            if (box->subControls & SC_GroupBoxCheckBox) {
                QStyleOptionButton mark;
                mark.QStyleOption::operator=(*box);
                mark.rect = subControlRect(CC_GroupBox, option, SC_GroupBoxCheckBox, widget);
                drawPrimitive(PE_IndicatorCheckBox, &mark, p, widget);
                if (keyboardFocus(option)) strokeRounded(p, QRectF(mark.rect).adjusted(-2, -2, 2, 2), 6, m_look.accent, 1.5);
            }
            if (box->text.isEmpty()) return;
            QFont font = widget != nullptr ? widget->font() : p->font();
            font.setWeight(QFont::DemiBold);
            p->save();
            p->setFont(font);
            p->setPen(option->palette.color(QPalette::WindowText));
            p->drawText(label, visualAlignment(option->direction, Qt::AlignLeft | Qt::AlignVCenter) | Qt::TextHideMnemonic, box->text);
            p->restore();
            const int from = option->direction == Qt::RightToLeft ? option->rect.left() : label.right() + 8;
            const int to = option->direction == Qt::RightToLeft ? label.left() - 8 : option->rect.right();
            const qreal y = label.center().y() + 1.5;
            if (to > from) hairline(p, QLineF(from, y, to, y), m_look.wash(m_look.line));
            return;
        }
        default: QProxyStyle::drawComplexControl(control, option, p, widget);
    }
}
