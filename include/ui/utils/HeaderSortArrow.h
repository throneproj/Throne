#pragma once

#include <QHeaderView>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionHeader>

#include "include/ui/setting/ThemeManager.hpp"

// A static triangle past a top-aligned label; Qt's own sort indicator widens every section and its look varies per style and theme.
// The Throne theme draws its own, past a left-aligned label, where initStyleOption() asks for one.
namespace HeaderSortArrow {
    // Reserved beside the sorted section's label only, on each side of a centred one, so the arrow stays off a narrow column's text.
    constexpr int kRoom = 14;
    inline int room() { return themeManager()->look() != nullptr ? kRoom : 2 * kRoom; }

    inline void initStyleOption(QStyleOptionHeader *option, bool descending) {
        // Qt calls the ascending one down.
        if (themeManager()->look() != nullptr) option->sortIndicator = descending ? QStyleOptionHeader::SortUp : QStyleOptionHeader::SortDown;
    }

    inline void paint(const QHeaderView *header, QPainter *painter, const QRect &rect, int logicalIndex, bool descending) {
        if (themeManager()->look() != nullptr) return;
        const QFontMetrics metrics(header->font());
        const QString label = header->model() ? header->model()->headerData(logicalIndex, header->orientation()).toString() : QString();
        const qreal x = qMin(rect.center().x() + metrics.horizontalAdvance(label) / 2.0 + 10, rect.right() - 6.0);
        const qreal y = rect.top() + header->style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, header) + metrics.height() / 2.0;
        const qreal tip = descending ? 2.5 : -2.5;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(header->palette().color(QPalette::Highlight));
        painter->drawPolygon(QPolygonF{{x - 4, y - tip}, {x + 4, y - tip}, {x, y + tip}});
        painter->restore();
    }
}
