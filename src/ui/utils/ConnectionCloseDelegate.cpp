#include "include/ui/utils/ConnectionCloseDelegate.h"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/ConnectionsTreeModel.h"

#include <QAbstractItemView>
#include <QCursor>
#include <QMouseEvent>
#include <QPainter>

#include <utility>

namespace {
    constexpr qint64 kHoldMs = 1500;

    // The windows11 style writes on a selected row in the scheme's base colour, not in HighlightedText.
    QPalette::ColorRole textRole(const QStyleOptionViewItem &option) {
        if (!(option.state & QStyle::State_Selected)) return QPalette::Text;
        return themeManager()->softTableSelection() ? QPalette::Base : QPalette::HighlightedText;
    }

    bool pointerOver(const QStyleOptionViewItem &option) {
        const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
        return view != nullptr && option.rect.contains(view->viewport()->mapFromGlobal(QCursor::pos()));
    }
}

bool ConnectionCloseDelegate::hasButton(const QModelIndex &index) {
    return index.column() == ConnectionsTreeModel::ColClose
           && !index.data(ConnectionsTreeModel::ConnIdsRole).toStringList().isEmpty();
}

bool ConnectionCloseDelegate::holdsList() {
    if (std::exchange(m_closeSent, false)) return false;
    return m_lastMove.isValid() && m_lastMove.elapsed() < kHoldMs;
}

void ConnectionCloseDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    QStyledItemDelegate::paint(painter, option, index);
    if (!hasButton(index)) return;

    const bool rowHovered = option.state & QStyle::State_MouseOver;
    const bool hovered = rowHovered && pointerOver(option);
    // In the middle of what the row's line leaves.
    const QPointF center = QRectF(option.rect).adjusted(0, 0, 0, themeManager()->look() ? -ThronePaint::kLineRoom : 0).center();
    QColor color = option.palette.color(textRole(option));

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    if (hovered) {
        QColor fill = color;
        fill.setAlphaF(0.18f);
        painter->setPen(Qt::NoPen);
        painter->setBrush(fill);
        painter->drawRoundedRect(QRectF(center - QPointF(9, 9), QSizeF(18, 18)), 4, 4);
    }
    color.setAlphaF(hovered ? 1.0f : rowHovered ? 0.8f : 0.5f);
    painter->setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
    constexpr qreal arm = 3.5;
    painter->drawLine(center - QPointF(arm, arm), center + QPointF(arm, arm));
    painter->drawLine(center - QPointF(arm, -arm), center + QPointF(arm, -arm));
    painter->restore();
}

// Returning true keeps the view from selecting the row.
bool ConnectionCloseDelegate::editorEvent(QEvent *event, QAbstractItemModel *, const QStyleOptionViewItem &, const QModelIndex &index) {
    const auto type = event->type();
    if (type != QEvent::MouseMove && type != QEvent::MouseButtonPress && type != QEvent::MouseButtonRelease
        && type != QEvent::MouseButtonDblClick) return false;
    if (!hasButton(index)) return false;

    const auto *mouse = static_cast<QMouseEvent *>(event);
    if (type == QEvent::MouseMove) {
        m_lastMove.start();
        return mouse->buttons() & Qt::LeftButton;
    }
    if (mouse->button() != Qt::LeftButton) return false;

    if (type == QEvent::MouseButtonRelease) {
        // The view sends a release only to the row that took the press, wherever a refresh moved it.
        if (std::exchange(m_pressed, false)) {
            m_closeSent = true;
            emit closeRequested(index.data(ConnectionsTreeModel::ConnIdsRole).toStringList());
        }
        return true;
    }
    // A double click's second press can land on the row that moved up once the first one closed its own.
    m_pressed = type == QEvent::MouseButtonPress;
    return true;
}
