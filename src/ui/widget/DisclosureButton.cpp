#include "include/ui/widget/DisclosureButton.hpp"

#include <QPainter>
#include <QStyleOptionFocusRect>

#include <cmath>

namespace {
    constexpr int kChevronBox = 12;
    constexpr int kTitleLeft = kChevronBox + 6;
    constexpr int kLineGap = 10;
    constexpr int kShortestLine = 14;

    QColor faded(QColor color, qreal strength) {
        color.setAlphaF(color.alphaF() * strength);
        return color;
    }
}

DisclosureButton::DisclosureButton(QWidget *parent) : QToolButton(parent) {
    setCheckable(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAttribute(Qt::WA_Hover);
}

DisclosureButton::DisclosureButton(const QString &text, QWidget *parent) : DisclosureButton(parent) {
    setText(text);
}

int DisclosureButton::titleWidth() const {
    return fontMetrics().size(Qt::TextShowMnemonic, text()).width();
}

QSize DisclosureButton::sizeHint() const {
    return {kTitleLeft + titleWidth() + kLineGap + kShortestLine, qMax(kChevronBox, fontMetrics().height()) + 8};
}

void DisclosureButton::paintEvent(QPaintEvent *) {
    QStyleOptionFocusRect option;
    option.initFrom(this);
    const auto place = [this](const QRect &area) { return QStyle::visualRect(layoutDirection(), rect(), area); };
    const QColor ink = palette().color(QPalette::WindowText);
    const bool hot = isEnabled() && (underMouse() || isDown());
    const int titleEnd = kTitleLeft + titleWidth();

    QPainter painter(this);
    painter.setPen(ink);
    painter.drawText(place(QRect(kTitleLeft, 0, titleEnd - kTitleLeft, height())), Qt::AlignCenter | Qt::TextShowMnemonic, text());

    const int lineLeft = titleEnd + kLineGap;
    // Cosmetic, or a fractional scale draws it one or two pixels thick depending on where it lands.
    QPen linePen(faded(ink, hot ? 0.38 : 0.2), qMax(1.0, std::floor(devicePixelRatioF())));
    linePen.setCosmetic(true);
    painter.setPen(linePen);
    const QRect line = place(QRect(lineLeft, height() / 2, width() - lineLeft, 1));
    painter.drawLine(line.topLeft(), line.topRight());

    if (hasFocus() && option.state & QStyle::State_KeyboardFocusChange) {
        option.rect = place(QRect(0, 0, titleEnd + kLineGap / 2, height()));
        style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &painter, this);
    }

    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(QRectF(place(QRect(0, (height() - kChevronBox) / 2, kChevronBox, kChevronBox))).center());
    painter.rotate(isChecked() ? 90 : isRightToLeft() ? 180 : 0);
    painter.setPen(QPen(faded(ink, hot ? 1.0 : 0.7), 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(QPolygonF{{-1.9, -3.8}, {1.9, 0}, {-1.9, 3.8}});
}
