#include "include/ui/setting/ThroneLook.hpp"

#include "include/ui/setting/ThemeManager.hpp"

#include <QLineF>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <cmath>

using ThronePaint::over;
using ThronePaint::withAlpha;

ThroneLook ThroneLook::forScheme(bool dark) {
    ThroneLook look;
    look.dark = dark;
    look.onFill = QColor(0xFF, 0xFF, 0xFF);
    if (dark) {
        look.back = QColor(0x1B, 0x1D, 0x1C);
        look.sheet = QColor(0x25, 0x28, 0x27);
        look.popup = QColor(0x2C, 0x30, 0x2E);
        look.well = QColor(0x17, 0x19, 0x18);
        look.ink = QColor(0xE4, 0xE8, 0xE5);
        look.ink2 = QColor(0xA3, 0xAA, 0xA5);
        look.ink3 = QColor(0x78, 0x80, 0x7B);
        look.accent = QColor(0x8A, 0xCB, 0x63);
        look.fill = QColor(0x3F, 0x85, 0x29);
        look.good = QColor(0x86, 0xC4, 0x76);
        look.fair = QColor(0xD9, 0xB4, 0x5E);
        look.slow = QColor(0xE8, 0x86, 0x76);
        look.info = QColor(0x7F, 0xB8, 0xE8);
        look.danger = QColor(0xEE, 0x80, 0x78);
        look.stripe = 0.028;
        look.hover = 0.055;
        look.selected = 0.115;
        look.control = 0.075;
        look.controlHover = 0.12;
        look.controlDown = 0.05;
        look.line = 0.09;
        look.fieldLine = 0.14;
    } else {
        look.back = QColor(0xEC, 0xEE, 0xEC);
        look.sheet = QColor(0xFD, 0xFE, 0xFD);
        look.popup = QColor(0xFF, 0xFF, 0xFF);
        look.well = QColor(0xFF, 0xFF, 0xFF);
        look.ink = QColor(0x1D, 0x22, 0x1F);
        look.ink2 = QColor(0x5A, 0x63, 0x5D);
        look.ink3 = QColor(0x86, 0x8F, 0x89);
        look.accent = QColor(0x33, 0x7F, 0x22);
        look.fill = QColor(0x38, 0x81, 0x2A);
        look.good = QColor(0x2F, 0x7D, 0x22);
        look.fair = QColor(0x93, 0x68, 0x00);
        look.slow = QColor(0xB8, 0x3E, 0x2C);
        look.info = QColor(0x1B, 0x6C, 0xB0);
        look.danger = QColor(0xBC, 0x34, 0x2C);
        look.stripe = 0.030;
        look.hover = 0.050;
        look.selected = 0.105;
        look.control = 0.065;
        look.controlHover = 0.105;
        look.controlDown = 0.15;
        look.line = 0.09;
        look.fieldLine = 0.17;
    }
    return look;
}

QColor ThroneLook::wash(qreal alpha) const { return withAlpha(ink, alpha); }

// The tray icons' hues, calmer: at the start button's size the icons' own strength shouts.
ThroneLook::Shades ThroneLook::shades(Mode mode) const {
    switch (mode) {
        case Mode::Core: return {QColor(0x8F, 0xC9, 0x73), QColor(0x55, 0xA3, 0x3B), QColor(0x2F, 0x74, 0x24)};
        case Mode::SystemProxy: return {QColor(0x74, 0xBE, 0xEB), QColor(0x34, 0x90, 0xCF), QColor(0x22, 0x67, 0x9B)};
        case Mode::Tun: return {QColor(0xE5, 0x80, 0x77), QColor(0xC8, 0x45, 0x3E), QColor(0x8F, 0x2B, 0x2A)};
        case Mode::Working: return {QColor(0xF2, 0xCB, 0x77), QColor(0xDC, 0xA2, 0x36), QColor(0xA1, 0x74, 0x22)};
        case Mode::Off: break;
    }
    const QColor mid = over(wash(0.25), back);
    return dark ? Shades{over(wash(0.36), back), mid, over(wash(0.16), back)} : Shades{over(wash(0.16), back), mid, over(wash(0.36), back)};
}

QColor ThroneLook::modeTone(Mode mode) const { return shades(mode).mid; }

QColor ThroneLook::modeInk(Mode mode) const {
    const Shades tones = shades(mode);
    return ContrastSeparated(dark ? tones.light : tones.dark, sheet, 5.0);
}

QPalette ThroneLook::palette() const {
    QPalette p;
    const auto all = [&p](QPalette::ColorRole role, const QColor &color) {
        for (const auto group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) p.setColor(group, role, color);
    };
    const QColor button = over(wash(control), back);
    all(QPalette::Window, back);
    all(QPalette::WindowText, ink);
    all(QPalette::Base, sheet);
    all(QPalette::AlternateBase, over(wash(stripe), sheet));
    all(QPalette::Text, ink);
    all(QPalette::Button, button);
    all(QPalette::ButtonText, ink);
    all(QPalette::BrightText, Qt::white);
    all(QPalette::Highlight, fill);
    all(QPalette::HighlightedText, onFill);
    all(QPalette::Link, info);
    all(QPalette::LinkVisited, info);
    all(QPalette::ToolTipBase, popup);
    all(QPalette::ToolTipText, ink);
    all(QPalette::PlaceholderText, ink3);
    all(QPalette::Light, button.lighter(120));
    all(QPalette::Midlight, button.lighter(108));
    all(QPalette::Mid, over(wash(0.2), back));
    all(QPalette::Dark, over(wash(0.3), back));
    all(QPalette::Shadow, Qt::black);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    all(QPalette::Accent, accent);
#endif
    const QColor faded = over(wash(0.42), back);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::Link}) p.setColor(QPalette::Disabled, role, faded);
    return p;
}

QPalette ThroneLook::viewPalette() const {
    QPalette p = palette();
    p.setColor(QPalette::Highlight, over(wash(selected), sheet));
    p.setColor(QPalette::HighlightedText, ink);
    return p;
}

namespace ThronePaint {
    QColor mixed(const QColor &a, const QColor &b, qreal t) {
        const auto u = static_cast<float>(std::clamp<qreal>(t, 0, 1));
        return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * u, a.greenF() + (b.greenF() - a.greenF()) * u,
                                a.blueF() + (b.blueF() - a.blueF()) * u, a.alphaF() + (b.alphaF() - a.alphaF()) * u);
    }

    QColor over(const QColor &top, const QColor &bottom) {
        const float a = top.alphaF();
        return QColor::fromRgbF(top.redF() * a + bottom.redF() * (1 - a), top.greenF() * a + bottom.greenF() * (1 - a),
                                top.blueF() * a + bottom.blueF() * (1 - a));
    }

    QColor withAlpha(QColor color, qreal alpha) {
        color.setAlphaF(static_cast<float>(std::clamp<qreal>(alpha, 0, 1)));
        return color;
    }

    QRectF snapped(const QPainter *p, const QRectF &rect) {
        const QTransform &toDevice = p->deviceTransform();
        const QRectF on = toDevice.mapRect(rect);
        const QPointF from(std::round(on.left()), std::round(on.top())), to(std::round(on.right()), std::round(on.bottom()));
        return toDevice.inverted().mapRect(QRectF(from, to));
    }

    void fillRounded(QPainter *p, const QRectF &rect, qreal radius, const QColor &color, Qt::Edges square) {
        QPainterPath shape;
        shape.setFillRule(Qt::WindingFill);
        shape.addRoundedRect(rect, radius, radius);
        if (square & Qt::LeftEdge) shape.addRect(rect.adjusted(0, 0, -rect.width() / 2, 0));
        if (square & Qt::RightEdge) shape.addRect(rect.adjusted(rect.width() / 2, 0, 0, 0));
        if (square & Qt::TopEdge) shape.addRect(rect.adjusted(0, 0, 0, -rect.height() / 2));
        if (square & Qt::BottomEdge) shape.addRect(rect.adjusted(0, rect.height() / 2, 0, 0));
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(color);
        if (square) p->drawPath(shape.simplified());
        else p->drawRoundedRect(rect, radius, radius);
        p->restore();
    }

    void strokeRounded(QPainter *p, const QRectF &rect, qreal radius, const QColor &color, qreal width) {
        const qreal inset = width / 2;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(color, width));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(rect.adjusted(inset, inset, -inset, -inset), radius - inset, radius - inset);
        p->restore();
    }

    void hairline(QPainter *p, const QLineF &line, const QColor &color) {
        QPen pen(color, std::max<qreal>(1, std::floor(p->device()->devicePixelRatioF())), Qt::SolidLine, Qt::FlatCap);
        pen.setCosmetic(true);
        p->save();
        p->setRenderHint(QPainter::Antialiasing, false);
        p->setPen(pen);
        p->drawLine(line);
        p->restore();
    }

    void ring(QPainter *p, const QPointF &center, qreal outer, qreal width, const QColor &color, qreal from, qreal span) {
        const qreal radius = outer - width / 2;
        const QRectF box(center.x() - radius, center.y() - radius, 2 * radius, 2 * radius);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
        p->setBrush(Qt::NoBrush);
        if (span >= 1) p->drawEllipse(box);
        else p->drawArc(box, qRound((90 - from) * 16), -qRound(span * 360 * 16));
        p->restore();
    }

    void chevron(QPainter *p, const QPointF &center, qreal half, const QColor &color, int quarterTurns, qreal pen) {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->translate(center);
        p->rotate(90 * quarterTurns);
        p->setPen(QPen(color, pen, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        p->drawPolyline(QPolygonF{{-half, -half / 2}, {0, half / 2}, {half, -half / 2}});
        p->restore();
    }

    void tick(QPainter *p, const QRectF &box, const QColor &color, qreal progress) {
        const qreal unit = box.width() / 16;
        const QPointF a = box.topLeft() + QPointF(4.2, 8.3) * unit;
        const QPointF b = box.topLeft() + QPointF(6.9, 11.0) * unit;
        const QPointF c = box.topLeft() + QPointF(11.9, 5.4) * unit;
        const QLineF down(a, b), up(b, c);
        const qreal drawn = std::clamp<qreal>(progress, 0, 1) * (down.length() + up.length());
        if (drawn <= 0) return;
        QPolygonF line{a};
        if (drawn <= down.length()) line << down.pointAt(drawn / down.length());
        else line << b << up.pointAt((drawn - down.length()) / up.length());
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(color, 1.8 * unit, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        p->drawPolyline(line);
        p->restore();
    }
}
