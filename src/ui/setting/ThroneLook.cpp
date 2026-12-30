#include "include/ui/setting/ThroneLook.hpp"

#include <QLineF>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>

using ThronePaint::over;
using ThronePaint::withAlpha;

ThroneLook ThroneLook::forScheme(bool dark) {
    ThroneLook look;
    look.dark = dark;
    look.onFill = QColor(0xFF, 0xFF, 0xFF);
    // By perceived brightness (CIE L*), window, pane, striped row and text are 8.5, 18.5, 25 and 100 in dark, 90, 100, 94 and 11 in light.
    // Surfaces that meet without an outline stay about 5 apart or more: any closer, and the eye keeps searching for the edge.
    // Panes have the base colour of Qt's windows11 style, and each kind of text the contrast it has there: in dark 14:1, titles 11:1, muted 6:1.
    if (dark) {
        look.back = QColor(0x17, 0x19, 0x18);
        look.sheet = QColor(0x2D, 0x2D, 0x2D);
        look.popup = QColor(0x3B, 0x3D, 0x3C);
        look.well = QColor(0x12, 0x15, 0x13);
        look.ink = QColor(0xFF, 0xFF, 0xFF);
        look.ink2 = QColor(0xE3, 0xE8, 0xE4);
        look.muted = QColor(0xA9, 0xAF, 0xAB);
        look.ink3 = QColor(0x9E, 0xA6, 0xA0);
        look.fill = QColor(0x3C, 0x85, 0x24);
        look.tintLight = 0.785;
        look.mutedLight = 0.745;
        look.tintChroma = 0.142;
        look.stripe = 0.069;
        look.hover = 0.108;
        look.selected = 0.146;
        look.control = 0.085;
        look.controlHover = 0.137;
        look.controlDown = 0.05;
        look.line = 0.117;
        look.fieldLine = 0.186;
    } else {
        look.back = QColor(0xE1, 0xE4, 0xE2);
        look.sheet = QColor(0xFF, 0xFF, 0xFF);
        look.popup = QColor(0xFF, 0xFF, 0xFF);
        look.well = QColor(0xFF, 0xFF, 0xFF);
        look.ink = QColor(0x1B, 0x1D, 0x1C);
        look.ink2 = QColor(0x2F, 0x33, 0x30);
        look.muted = QColor(0x5C, 0x63, 0x5E);
        look.ink3 = QColor(0x80, 0x88, 0x83);
        look.fill = QColor(0x39, 0x82, 0x20);
        look.tintLight = 0.50;
        look.mutedLight = 0.49;
        look.tintChroma = 0.15;
        look.stripe = 0.07;
        look.hover = 0.102;
        look.selected = 0.143;
        look.control = 0.089;
        look.controlHover = 0.144;
        look.controlDown = 0.194;
        look.line = 0.129;
        look.fieldLine = 0.228;
    }
    look.softInk = ThronePaint::mixed(look.ink2, look.ink, 0.5);
    look.accent = look.tint(QColor(0x8A, 0xCB, 0x63), 1.25);
    look.good = look.tint(QColor(0x86, 0xC4, 0x76));
    look.fair = look.tint(QColor(0xD9, 0xB4, 0x5E));
    look.slow = look.tint(QColor(0xE8, 0x86, 0x76));
    look.info = look.tint(QColor(0x7F, 0xB8, 0xE8));
    look.danger = look.tint(QColor(0xEE, 0x80, 0x78));
    return look;
}

QColor ThroneLook::wash(qreal alpha) const { return withAlpha(ink, alpha); }

QColor ThroneLook::tint(const QColor &color, qreal strength) const { return ThronePaint::toned(color, tintLight, tintChroma * strength); }

QColor ThroneLook::mutedTint(const QColor &color, qreal strength) const { return ThronePaint::toned(color, mutedLight, tintChroma * strength); }

QColor ThroneLook::solidTint(const QColor &color, qreal strength) const { return ThronePaint::toned(color, tintLight + (dark ? -0.035 : 0.03), tintChroma * strength); }

// The tray icons' hues, calmer: at the start button's size the icons' own strength shouts.
QColor ThroneLook::modeTone(Mode mode) const {
    switch (mode) {
        case Mode::Core: return {0x5C, 0xA2, 0x46};
        case Mode::SystemProxy: return {0x40, 0x94, 0xCF};
        case Mode::Tun: return {0xCA, 0x5A, 0x51};
        case Mode::Working: return {0xD8, 0xA6, 0x4F};
        case Mode::Off: break;
    }
    return over(wash(0.28), back);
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
    const QColor faded = over(wash(0.56), back);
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

    QColor toned(const QColor &color, qreal lightness, qreal chroma) {
        const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        const auto encoded = [](double v) { return static_cast<float>(v <= 0.0031308 ? 12.92 * std::max(v, 0.0) : std::min(1.055 * std::pow(v, 1 / 2.4) - 0.055, 1.0)); };
        const double r = linear(color.redF()), g = linear(color.greenF()), b = linear(color.blueF());
        const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
        const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
        const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
        const double hue = std::atan2(0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s, 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s);
        for (;; chroma -= 0.004) {
            const double x = std::max(chroma, 0.0) * std::cos(hue), y = std::max(chroma, 0.0) * std::sin(hue);
            const double L = std::pow(lightness + 0.3963377774 * x + 0.2158037573 * y, 3);
            const double M = std::pow(lightness - 0.1055613458 * x - 0.0638541728 * y, 3);
            const double S = std::pow(lightness - 0.0894841775 * x - 1.2914855480 * y, 3);
            const std::array<double, 3> rgb{4.0767416621 * L - 3.3077115913 * M + 0.2309699292 * S, -1.2684380046 * L + 2.6097574011 * M - 0.3413193965 * S,
                                            -0.0041960863 * L - 0.7034186147 * M + 1.7076147010 * S};
            // A colour no screen can show gives up strength, not brightness.
            const bool shown = std::all_of(rgb.begin(), rgb.end(), [](double v) { return v > -0.0005 && v < 1.0005; });
            if (shown || chroma <= 0) return QColor::fromRgbF(encoded(rgb[0]), encoded(rgb[1]), encoded(rgb[2]));
        }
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
