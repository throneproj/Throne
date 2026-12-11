#pragma once

#include <QColor>
#include <QPalette>

// The layers of the redesigned shell, derived from any theme's palette so every theme gets a window,
// a raised surface and a visible hairline instead of three near-identical greys.
struct ShellColors {
    QColor window, surface, hover, border, text, muted, accent;
    bool dark = true;

    static QColor mix(const QColor &a, const QColor &b, qreal t) {
        return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                                a.blueF() + (b.blueF() - a.blueF()) * t);
    }

    static ShellColors from(const QPalette &p) {
        ShellColors c;
        c.window = p.color(QPalette::Window);
        c.text = p.color(QPalette::WindowText);
        c.dark = c.window.lightness() < 128;
        c.surface = mix(c.window, c.text, c.dark ? 0.075 : 0.04);
        c.hover = mix(c.window, c.text, c.dark ? 0.13 : 0.09);
        c.border = mix(c.window, c.text, c.dark ? 0.17 : 0.16);
        c.muted = mix(c.window, c.text, 0.62);
        c.accent = p.color(QPalette::Link);
        return c;
    }
};
