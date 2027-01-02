#include "include/ui/setting/ThroneLook.hpp"

#include <QApplication>
#include <QSettings>

#include <QLineF>
#include <QLinearGradient>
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
    // By perceived brightness (CIE L*), window, pane, a list's titles and text are 8.5, 15, 24 and 100 in dark, 90, 100, 91 and 11 in light.
    // Surfaces that meet without an outline stay about 5 apart or more: any closer, and the eye keeps searching for the edge.
    // The lines between rows stand 17 apart from them in both, and the titles' line about 40, past any row's fill.
    // Each kind of text has at least the contrast it has in Qt's windows11 style: in dark 14:1, titles 11:1, muted 6:1.
    if (dark) {
        look.back = QColor(0x17, 0x19, 0x18);
        look.sheet = QColor(0x26, 0x26, 0x26);
        look.band = QColor(0x38, 0x3A, 0x3A);
        look.running = QColor(0x23, 0x3F, 0x54);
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
        look.rowHover = 0.06;
        look.rowSelected = 0.16;
        look.control = 0.085;
        look.controlHover = 0.137;
        look.controlDown = 0.05;
        look.line = 0.117;
        look.fieldLine = 0.186;
        look.paneLine = 0.175;
        look.rowLine = 0.175;
        look.pinLine = 0.36;
        look.titleLine = 0.46;
    } else {
        look.back = QColor(0xE1, 0xE4, 0xE2);
        look.sheet = QColor(0xFF, 0xFF, 0xFF);
        look.band = QColor(0xE3, 0xE7, 0xE5);
        look.running = QColor(0xD3, 0xE7, 0xF8);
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
        look.rowHover = 0.055;
        look.rowSelected = 0.21;
        look.control = 0.089;
        look.controlHover = 0.144;
        look.controlDown = 0.194;
        look.line = 0.129;
        look.fieldLine = 0.228;
        look.paneLine = 0.29;
        look.rowLine = 0.22;
        look.pinLine = 0.44;
        look.titleLine = 0.474;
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

namespace {
    QColor colorSchemeValue(const QString &path, const QString &key) {
        if (path.isEmpty()) return {};
        QSettings settings(path, QSettings::IniFormat);
        settings.beginGroup(QStringLiteral("Colors:View"));
        const QStringList parts = settings.value(key).toString().split(QLatin1Char(','));
        settings.endGroup();
        if (parts.size() < 3) return {};
        bool ok = false;
        const int r = parts.at(0).trimmed().toInt(&ok);
        if (!ok) return {};
        const int g = parts.at(1).trimmed().toInt(&ok);
        if (!ok) return {};
        const int b = parts.at(2).trimmed().toInt(&ok);
        if (!ok) return {};
        return QColor(r, g, b);
    }
}

ThroneLook ThroneLook::fromPalette(const QPalette &pal) {
    ThroneLook look;
    const auto role = [&pal](QPalette::ColorRole r) { return pal.color(QPalette::Active, r); };
    const auto validOr = [](const QColor &c, const QColor &fallback) { return c.isValid() ? c : fallback; };

    look.back = role(QPalette::Window);
    look.sheet = role(QPalette::Base);
    look.ink = role(QPalette::WindowText);
    look.dark = look.back.lightness() < 128;
    // Keep Throne's pane/window separation even when KColorScheme gives both the same surface.
    if (look.dark && look.sheet == look.back) look.sheet = ThronePaint::mixed(look.back, look.ink, 0.055);

    look.band = role(QPalette::AlternateBase);
    if (look.band == look.sheet) look.band = ThronePaint::mixed(look.sheet, look.ink, look.dark ? 0.08 : 0.045);
    look.popup = validOr(role(QPalette::ToolTipBase), look.back);
    if (look.popup == look.back) look.popup = look.dark ? ThronePaint::mixed(look.back, look.ink, 0.13) : look.sheet;
    look.well = look.dark ? look.back.darker(112) : look.sheet;
    look.ink2 = ThronePaint::mixed(look.ink, look.back, 0.12);
    look.softInk = ThronePaint::mixed(look.ink2, look.ink, 0.5);
    look.muted = validOr(role(QPalette::PlaceholderText), ThronePaint::mixed(look.ink, look.back, 0.38));
    look.ink3 = validOr(role(QPalette::PlaceholderText), ThronePaint::mixed(look.ink, look.back, 0.5));

    look.fill = role(QPalette::Highlight);
    look.onFill = role(QPalette::HighlightedText);
    look.accent = role(QPalette::Highlight);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    if (const QColor accent = role(QPalette::Accent); accent.isValid()) look.accent = accent;
#endif

    const QString schemePath = qApp != nullptr ? qApp->property("KDE_COLOR_SCHEME_PATH").toString() : QString();
    QColor negative = colorSchemeValue(schemePath, QStringLiteral("ForegroundNegative"));
    QColor neutral = colorSchemeValue(schemePath, QStringLiteral("ForegroundNeutral"));
    QColor positive = colorSchemeValue(schemePath, QStringLiteral("ForegroundPositive"));
    QColor link = colorSchemeValue(schemePath, QStringLiteral("ForegroundLink"));
    const QColor focus = colorSchemeValue(schemePath, QStringLiteral("DecorationFocus"));
    if (focus.isValid()) look.accent = focus;
    if (!link.isValid()) link = role(QPalette::Link);
    if (!negative.isValid()) negative = role(QPalette::Link);
    if (!positive.isValid()) positive = role(QPalette::Link);
    if (!neutral.isValid()) neutral = role(QPalette::Link);

    look.info = link;
    look.good = positive;
    look.fair = neutral;
    look.slow = negative;
    look.danger = negative;
    look.running = ThronePaint::mixed(look.sheet, role(QPalette::Highlight), 0.24);

    // The same surface steps as the built-in Throne look, just driven by the KColorScheme palette.
    look.tintLight = look.dark ? 0.785 : 0.50;
    look.mutedLight = look.dark ? 0.745 : 0.49;
    look.tintChroma = look.dark ? 0.142 : 0.15;
    look.stripe = look.dark ? 0.069 : 0.07;
    look.hover = look.dark ? 0.108 : 0.102;
    look.selected = look.dark ? 0.146 : 0.143;
    look.rowHover = look.dark ? 0.06 : 0.055;
    look.rowSelected = look.dark ? 0.16 : 0.21;
    look.control = look.dark ? 0.085 : 0.089;
    look.controlHover = look.dark ? 0.137 : 0.144;
    look.controlDown = look.dark ? 0.05 : 0.194;
    look.line = look.dark ? 0.117 : 0.129;
    look.fieldLine = look.dark ? 0.186 : 0.228;
    look.paneLine = look.dark ? 0.175 : 0.29;
    look.rowLine = look.dark ? 0.175 : 0.22;
    look.pinLine = look.dark ? 0.36 : 0.44;
    look.titleLine = look.dark ? 0.46 : 0.474;
    return look;
}

QColor ThroneLook::sheetWash(qreal alpha) const { return over(wash(alpha), sheet); }

QColor ThroneLook::rowFill(const Row &row) const {
    const qreal hovered = rowHover * row.hover;
    const qreal strength = hovered + (rowSelected - hovered) * row.selected;
    // Less of it over the running row, which is brighter already and has to show both.
    return over(wash(strength * (1 - 0.4 * row.running)), ThronePaint::mixed(sheet, running, row.running));
}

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
    namespace {
        constexpr qreal kFillSide = 3, kLineSide = 5; // what fills and lines leave free beside them
        constexpr qreal kSoftEnd = 24;                // and how long they fade towards it
        constexpr qreal kFillEnd = 0.6;               // a line to nothing, a fill to this

        // Clockwise from the top left, in one outline: QPainterPath::simplified() can lose a part of a rounded rect joined with square ones.
        QPainterPath roundedPath(const QRectF &rect, const std::array<qreal, 4> &radii) {
            QPainterPath path;
            for (int i = 0; i < 4; ++i) {
                const bool right = i == 1 || i == 2, low = i >= 2;
                const qreal r = std::min({radii[i], rect.width() / 2, rect.height() / 2});
                const QPointF corner(right ? rect.right() : rect.left(), low ? rect.bottom() : rect.top());
                if (i == 0) path.moveTo(corner + QPointF(0, r));
                if (r > 0) path.arcTo(corner.x() - (right ? 2 * r : 0), corner.y() - (low ? 2 * r : 0), 2 * r, 2 * r, 180 - 90 * i, -90);
                else path.lineTo(corner);
            }
            path.closeSubpath();
            return path;
        }

        // Eased, for the eye to find no place where a fade starts. Each end is a gradient of its own: along one as wide
        // as the row Qt's rounding adds up, and a partial repaint would put the fade elsewhere.
        void fillSoft(QPainter *p, const QRectF &rect, const std::array<qreal, 4> &radii, const QColor &end, const QColor &middle) {
            const qreal length = std::min(kSoftEnd, rect.width() / 2);
            const QRectF body = snapped(p, rect.adjusted(length, 0, -length, 0));
            const auto fade = [&](qreal from, qreal to) {
                QLinearGradient color(from, 0, to, 0);
                for (int i = 0; i <= 8; ++i) color.setColorAt(i / 8.0, mixed(end, middle, i * i * (24 - 2 * i) / 512.0));
                return color;
            };
            p->setBrush(fade(rect.left(), body.left()));
            p->drawPath(roundedPath(QRectF(rect.left(), rect.top(), body.left() - rect.left(), rect.height()), {radii[0], 0, 0, radii[3]}));
            p->setBrush(middle);
            p->drawRect(QRectF(body.left(), rect.top(), body.width(), rect.height()));
            p->setBrush(fade(rect.right(), body.right()));
            p->drawPath(roundedPath(QRectF(body.right(), rect.top(), rect.right() - body.right(), rect.height()), {0, radii[1], radii[2], 0}));
        }
    }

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

    int wholePixel(qreal at) { return int(std::floor(at + 0.501)); }

    QRectF snapped(const QPainter *p, const QRectF &rect) {
        const QTransform &toDevice = p->deviceTransform();
        const QRectF on = toDevice.mapRect(rect);
        const QPointF from(wholePixel(on.left()), wholePixel(on.top())), to(wholePixel(on.right()), wholePixel(on.bottom()));
        return toDevice.inverted().mapRect(QRectF(from, to));
    }

    void fillRounded(QPainter *p, const QRectF &rect, qreal radius, const QBrush &brush, Qt::Edges square) {
        const auto corner = [&](Qt::Edges edges) { return square & edges ? 0 : radius; };
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(brush);
        if (!square) p->drawRoundedRect(rect, radius, radius);
        else p->drawPath(roundedPath(rect, {corner(Qt::LeftEdge | Qt::TopEdge), corner(Qt::RightEdge | Qt::TopEdge),
                                            corner(Qt::RightEdge | Qt::BottomEdge), corner(Qt::LeftEdge | Qt::BottomEdge)}));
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

    qreal thinLine(const QPainter *p) {
        const qreal dpr = p->device()->devicePixelRatioF();
        return std::max<qreal>(1, std::floor(dpr)) / dpr;
    }

    int rowLine(qreal dpr) { return qRound(1.5 * dpr); }

    QRectF rowFace(const QPainter *p, const QRectF &row) {
        const qreal dpr = p->device()->devicePixelRatioF();
        return snapped(p, row).adjusted(0, 0, 0, -rowLine(dpr) / dpr);
    }

    QRectF fillFace(const QPainter *p, const QRectF &row, Qt::Edges open) {
        return snapped(p, rowFace(p, row).adjusted(open & Qt::LeftEdge ? 0 : kFillSide, 0, open & Qt::RightEdge ? 0 : -kFillSide, 0));
    }

    QRectF cellFace(const QPainter *p, const QRectF &cell) { return rowFace(p, cell).adjusted(1, 1, -1, -1); }

    void lineBelow(QPainter *p, const QRectF &row, const QColor &color, Qt::Edges open) {
        const auto side = [&](Qt::Edge edge) { return open & edge ? kLineSide - kFillSide : kLineSide; };
        QRectF line = snapped(p, snapped(p, row).adjusted(side(Qt::LeftEdge), 0, -side(Qt::RightEdge), 0));
        line.setTop(rowFace(p, row).bottom());
        p->save();
        p->setPen(Qt::NoPen);
        fillSoft(p, line, {}, withAlpha(color, 0), color);
        p->restore();
    }

    void gridRow(QPainter *p, const ThroneLook &look, const QRectF &row, const std::array<ThroneLook::Row, 3> &rows, Qt::Edges open) {
        const qreal dpr = p->device()->devicePixelRatioF(), line = rowLine(dpr) / dpr;
        const QRectF own = snapped(p, row);
        const auto filled = [&](int i) { return std::max(rows[i].running, rows[i].selected); };
        // From 0 to 1, as how much of the same fill two of them show.
        const auto alike = [&](int a, int b) { return (1 - std::abs(rows[a].running - rows[b].running)) * (1 - std::abs(rows[a].selected - rows[b].selected)); };
        p->save();
        p->setClipRect(own, Qt::IntersectClip);
        p->fillRect(own, look.sheet);
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        for (const int i : {1, 2}) { // the next one's fill covers the line below this one
            const qreal strong = filled(i);
            if (strong <= 0 && (i == 2 || rows[i].hover <= 0)) continue;
            const auto radius = [&](int other) { return kFillRadius * (1 - std::min(strong, filled(other)) * alike(i, other)); };
            // Over the line towards a plain or an equal row, but not towards one with another fill.
            const auto reach = [&](int other) { return line * strong * (1 - filled(other) * (1 - alike(i, other))); };
            const qreal above = rows[i - 1].exists ? reach(i - 1) : 0, below = i == 1 ? reach(2) : 0;
            const qreal top = radius(i - 1), bottom = i == 1 ? radius(2) : kFillRadius;
            const QRectF face = fillFace(p, row.translated(0, (i - 1) * row.height()), open).adjusted(0, -above, 0, below);
            const QColor fill = look.rowFill(rows[i]);
            fillSoft(p, face, {top, top, bottom, bottom}, mixed(look.sheet, fill, kFillEnd), fill);
        }
        if (const qreal shown = rows[1].line * (1 - std::abs(filled(1) - filled(2))); shown > 0) lineBelow(p, row, look.wash(shown), open);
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
