#include "include/ui/utils/SearchListPopup.h"

#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/setting/route/RouteEditorCommon.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodQueryEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

namespace {
    enum class SearchListKind { Section, Option, Note };

    constexpr int searchListKindRole = Qt::UserRole;
    constexpr int searchListCurrentRole = Qt::UserRole + 1;
    constexpr int searchListPad = 8;
    constexpr int searchListPageStep = 5;
    constexpr int searchListMaxRows = 24;

    QFont searchListSmallFont(const QFont& base) {
        QFont font = base;
        if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * 0.88);
        else if (font.pixelSize() > 0) font.setPixelSize(qMax(8, qRound(font.pixelSize() * 0.88)));
        return font;
    }

    SearchListKind searchListKindOf(const QModelIndex& index) {
        return static_cast<SearchListKind>(index.data(searchListKindRole).toInt());
    }

    SearchListKind searchListKindOf(const QListWidgetItem* item) {
        return static_cast<SearchListKind>(item->data(searchListKindRole).toInt());
    }

    class SearchListDelegate : public QStyledItemDelegate {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;

        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            const auto& tokens = themeManager()->tokens;
            const SearchListKind kind = searchListKindOf(index);
            const QString text = index.data(Qt::DisplayRole).toString();
            const QRect area = option.rect.adjusted(searchListPad, 0, -searchListPad, 0);
            painter->save();
            if (kind != SearchListKind::Option) {
                QFont font = searchListSmallFont(option.font);
                if (kind == SearchListKind::Section) font.setWeight(QFont::DemiBold);
                const QFontMetrics metrics(font);
                painter->setFont(font);
                painter->setPen(tokens.muted);
                const Qt::Alignment align = Qt::AlignLeft | (kind == SearchListKind::Section ? Qt::AlignBottom : Qt::AlignVCenter);
                painter->drawText(area.adjusted(0, 0, 0, -2), align, metrics.elidedText(text, Qt::ElideRight, area.width()));
                painter->restore();
                return;
            }

            painter->setRenderHint(QPainter::Antialiasing, true);
            if (option.state & QStyle::State_Selected) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(RouteEditor::Mix(tokens.accent, tokens.surface, 0.16));
                painter->drawRoundedRect(QRectF(option.rect).adjusted(2.5, 0.5, -2.5, -0.5), 5, 5);
            }
            const QFontMetrics metrics(option.font);
            const int mark = metrics.height();
            const QRect textArea = area.adjusted(0, 5, -(mark + 6), -5);
            const QRect labelRect(textArea.left(), textArea.top(), textArea.width(), metrics.height());
            painter->setFont(option.font);
            painter->setPen(tokens.onSurface);
            painter->drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(text, Qt::ElideRight, labelRect.width()));
            if (index.data(searchListCurrentRole).toBool()) {
                const QRectF box(area.right() - mark + 1, labelRect.top(), mark, mark);
                QPainterPath check;
                check.moveTo(box.left() + box.width() * 0.2, box.top() + box.height() * 0.52);
                check.lineTo(box.left() + box.width() * 0.42, box.top() + box.height() * 0.74);
                check.lineTo(box.left() + box.width() * 0.8, box.top() + box.height() * 0.3);
                painter->setPen(QPen(tokens.accent, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter->setBrush(Qt::NoBrush);
                painter->drawPath(check);
            }
            painter->restore();
        }

        [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            const QFontMetrics small(searchListSmallFont(option.font));
            switch (searchListKindOf(index)) {
                case SearchListKind::Section: return {0, small.height() + 10};
                case SearchListKind::Note: return {0, small.height() + 8};
                case SearchListKind::Option: break;
            }
            return {0, QFontMetrics(option.font).height() + 10};
        }
    };
} // namespace

SearchListPopup::SearchListPopup(QWidget* anchorWidget) : QFrame(anchorWidget, Qt::Popup), anchor(anchorWidget) {
    setAttribute(Qt::WA_DeleteOnClose);
    setFrameShape(QFrame::StyledPanel);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    search = new QLineEdit(this);
    search->setPlaceholderText(QCoreApplication::translate("RouteThenPicker", "Search profiles"));
    search->setClearButtonEnabled(true);
    search->installEventFilter(this);
    layout->addWidget(search);

    list = new QListWidget(this);
    list->setFrameShape(QFrame::NoFrame);
    list->setFocusPolicy(Qt::NoFocus);
    list->setMouseTracking(true);
    list->viewport()->setMouseTracking(true);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setItemDelegate(new SearchListDelegate(list));
    layout->addWidget(list, 1);

    connect(search, &QLineEdit::textChanged, this, [this] {
        rebuild();
        fit();
        syncInputMethod(Qt::ImQueryInput);
    });
    connect(search, &QLineEdit::cursorPositionChanged, this, [this] { syncInputMethod(Qt::ImQueryInput); });
    connect(list, &QListWidget::entered, this, [this](const QModelIndex& index) {
        if (searchListKindOf(index) == SearchListKind::Option) list->setCurrentRow(index.row());
    });
    connect(list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) { pickItem(item); });
}

void SearchListPopup::popUp() {
    rebuild();
    if (!anchor->hasFocus()) anchor->setFocus(Qt::OtherFocusReason);
    fit();
    show();
    search->setFocus(Qt::PopupFocusReason);
    bridgeInputMethod(true);
}

bool SearchListPopup::eventFilter(QObject* watched, QEvent* event) {
    if (bridged && watched == anchor.data()) {
        if (event->type() == QEvent::InputMethod) {
            QCoreApplication::sendEvent(search, event);
            syncInputMethod(Qt::ImQueryInput);
            return true;
        }
        if (event->type() == QEvent::InputMethodQuery) {
            auto* query = static_cast<QInputMethodQueryEvent*>(event);
            QCoreApplication::sendEvent(search, query);
            for (const auto rectQuery : {Qt::ImCursorRectangle, Qt::ImAnchorRectangle, Qt::ImInputItemClipRectangle}) {
                if (query->queries().testFlag(rectQuery)) query->setValue(rectQuery, toInputItem(query->value(rectQuery).toRectF()));
            }
            return true;
        }
    }
    if (watched == search && event->type() == QEvent::KeyPress) {
        switch (static_cast<QKeyEvent*>(event)->key()) {
            case Qt::Key_Up: moveCurrent(-1); return true;
            case Qt::Key_Down: moveCurrent(1); return true;
            case Qt::Key_PageUp: moveCurrent(-searchListPageStep); return true;
            case Qt::Key_PageDown: moveCurrent(searchListPageStep); return true;
            case Qt::Key_Return:
            case Qt::Key_Enter: pickItem(list->currentItem()); return true;
            case Qt::Key_Escape: close(); return true;
            default: break;
        }
    }
    return QFrame::eventFilter(watched, event);
}

void SearchListPopup::mousePressEvent(QMouseEvent* event) {
    // A press on the picker that opened the popup only closes it, rather than reopening it.
    if (anchor != nullptr && !rect().contains(event->position().toPoint())) {
        if (anchor->rect().contains(anchor->mapFromGlobal(event->globalPosition().toPoint()))) setAttribute(Qt::WA_NoMouseReplay);
    }
    QFrame::mousePressEvent(event);
}

void SearchListPopup::hideEvent(QHideEvent* event) {
    bridgeInputMethod(false);
    QFrame::hideEvent(event);
}

// A popup never becomes the focus window, so input methods compose into the widget that opened it; relay that to the search field.
void SearchListPopup::bridgeInputMethod(bool on) {
    if (anchor == nullptr || bridged == on) return;
    bridged = on;
    if (on) {
        anchorTookInput = anchor->testAttribute(Qt::WA_InputMethodEnabled);
        anchor->installEventFilter(this);
        anchor->setAttribute(Qt::WA_InputMethodEnabled);
        syncInputMethod(Qt::ImQueryAll);
    } else {
        anchor->removeEventFilter(this);
        anchor->setAttribute(Qt::WA_InputMethodEnabled, anchorTookInput);
    }
}

void SearchListPopup::syncInputMethod(Qt::InputMethodQueries queries) const {
    if (bridged && anchor != nullptr && QGuiApplication::focusObject() == anchor.data()) QGuiApplication::inputMethod()->update(queries);
}

// Input methods apply the item transform in the anchor's window coordinates, but the search field's focus-in set it from the popup.
QRectF SearchListPopup::toInputItem(const QRectF& rect) const {
    if (!rect.isValid() || anchor == nullptr) return rect;
    const QPointF inWindow = anchor->window()->mapFromGlobal(search->mapToGlobal(rect.topLeft()));
    return QGuiApplication::inputMethod()->inputItemTransform().inverted().mapRect(QRectF(inWindow, rect.size()));
}

void SearchListPopup::addSection(const QString& title) {
    auto* item = new QListWidgetItem(title, list);
    item->setFlags(Qt::NoItemFlags);
    item->setData(searchListKindRole, static_cast<int>(SearchListKind::Section));
}

void SearchListPopup::addNote(const QString& text) {
    auto* item = new QListWidgetItem(text, list);
    item->setFlags(Qt::NoItemFlags);
    item->setData(searchListKindRole, static_cast<int>(SearchListKind::Note));
}

QListWidgetItem* SearchListPopup::addOption(const QString& label, bool isCurrent) {
    auto* item = new QListWidgetItem(label, list);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setData(searchListKindRole, static_cast<int>(SearchListKind::Option));
    item->setData(searchListCurrentRole, isCurrent);
    if (isCurrent) item->setData(Qt::AccessibleDescriptionRole, QCoreApplication::translate("RouteThenPicker", "Current choice"));
    return item;
}

void SearchListPopup::rebuild() {
    list->clear();
    fill(search->text().trimmed());
    if (list->count() == 0) addNote(QCoreApplication::translate("RouteThenPicker", "Nothing matches."));

    int row = -1;
    for (int i = 0; i < list->count(); ++i) {
        const auto* item = list->item(i);
        if (searchListKindOf(item) != SearchListKind::Option) continue;
        if (row < 0 || item->data(searchListCurrentRole).toBool()) row = i;
        if (item->data(searchListCurrentRole).toBool()) break;
    }
    if (row >= 0) list->setCurrentRow(row);
}

void SearchListPopup::moveCurrent(int step) {
    const int count = list->count();
    if (count == 0 || step == 0) return;
    const int direction = step > 0 ? 1 : -1;
    int row = list->currentRow();
    if (row < 0) row = direction > 0 ? -1 : count;
    int target = -1;
    int remaining = qAbs(step);
    for (int i = row + direction; i >= 0 && i < count && remaining > 0; i += direction) {
        if (searchListKindOf(list->item(i)) != SearchListKind::Option) continue;
        target = i;
        --remaining;
    }
    if (target >= 0) list->setCurrentRow(target);
}

void SearchListPopup::pickItem(const QListWidgetItem* item) {
    if (item == nullptr || searchListKindOf(item) != SearchListKind::Option) return;
    const auto callback = pickOf(item);
    close();
    if (callback) callback();
}

void SearchListPopup::fit() {
    if (anchor == nullptr) return;
    const QRect avail = anchor->screen()->availableGeometry();
    const QFontMetrics metrics(list->font());
    const QFontMetrics small(searchListSmallFont(list->font()));
    int textWidth = 0;
    int listHeight = 2 * list->frameWidth() + 2;
    for (int i = 0; i < list->count(); ++i) {
        const auto* item = list->item(i);
        const SearchListKind kind = searchListKindOf(item);
        int width = (kind == SearchListKind::Option ? metrics : small).horizontalAdvance(item->text());
        if (kind == SearchListKind::Option) width += metrics.height() + 6;
        textWidth = qMax(textWidth, width);
        if (i < searchListMaxRows) listHeight += list->sizeHintForRow(i);
    }
    const QMargins margins = layout()->contentsMargins();
    const int chromeWidth = 2 * searchListPad + list->verticalScrollBar()->sizeHint().width() + margins.left() + margins.right() + 2 * frameWidth() + 4;
    const int widest = qMax(anchor->width(), avail.width() / 3);
    const int width = qMin(qBound(anchor->width(), textWidth + chromeWidth, widest), avail.width());
    int height = margins.top() + margins.bottom() + layout()->spacing() + search->sizeHint().height() + 2 * frameWidth() + listHeight;

    const QPoint below = anchor->mapToGlobal(QPoint(0, anchor->height()));
    const QPoint top = anchor->mapToGlobal(QPoint(0, 0));
    const int spaceBelow = avail.bottom() - below.y();
    const int spaceAbove = top.y() - avail.top();
    if (!placed) {
        above = height > spaceBelow && spaceAbove > spaceBelow;
        placed = true;
    }
    height = qMin(height, above ? spaceAbove : spaceBelow);
    const int x = qBound(avail.left(), below.x(), qMax(avail.left(), avail.right() - width + 1));
    const int y = above ? top.y() - height : below.y();
    setGeometry(x, y, width, height);
}
