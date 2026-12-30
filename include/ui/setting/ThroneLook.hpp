#pragma once

#include <QColor>
#include <QPalette>
#include <QPointF>
#include <QRectF>

class QLineF;
class QPainter;

// The colours ThroneStyle paints with: three surface tones instead of outlines, and the tray icon's state colours.
struct ThroneLook {
    enum class Mode { Off, Core, SystemProxy, Tun, Working };

    bool dark = false;
    QColor back;   // windows
    QColor sheet;  // panes, lists, the selected tab
    QColor popup;  // menus, tooltips
    QColor well;   // fields that lie on back
    QColor ink;
    QColor softInk; // icons, which look brighter than text
    QColor ink2;    // titles, tabs, row numbers
    QColor muted;   // hints, a log line's time and marks
    QColor ink3;    // placeholders, small marks
    QColor accent;  // focus and other lines
    QColor fill;    // ticked boxes, the accepting button
    QColor onFill;
    QColor good, fair, slow, info, danger;
    qreal tintLight = 0, tintChroma = 0; // of coloured text
    qreal mutedLight = 0; // of coloured words in the log, as bright as muted

    // Steps between surfaces: how strongly ink is washed over whatever lies below.
    qreal stripe = 0, hover = 0, selected = 0;
    qreal control = 0, controlHover = 0, controlDown = 0;
    qreal line = 0, fieldLine = 0;

    static ThroneLook forScheme(bool dark);

    [[nodiscard]] QColor wash(qreal alpha) const;
    // The hue of `color`, as bright as every other tint: no colour is louder than the next.
    [[nodiscard]] QColor tint(const QColor &color, qreal strength = 1) const;
    [[nodiscard]] QColor mutedTint(const QColor &color, qreal strength = 1) const; // for the log, so its messages stand out
    [[nodiscard]] QColor solidTint(const QColor &color, qreal strength = 1) const; // for icons, nearer to the surface as softInk is
    [[nodiscard]] QColor modeTone(Mode mode) const; // for shapes; grey when off
    [[nodiscard]] QColor modeInk(Mode mode) const { return tint(modeTone(mode)); }
    // The running row keeps one colour in every mode: red beside a server would read as a fault.
    [[nodiscard]] QColor runningInk() const { return modeInk(Mode::SystemProxy); }
    [[nodiscard]] QColor runningLight() const { return dark ? runningInk() : modeTone(Mode::SystemProxy); }

    [[nodiscard]] QPalette palette() const;
    [[nodiscard]] QPalette viewPalette() const; // item views: the selection is a wash, not a colour
};

namespace ThronePaint {
    QColor mixed(const QColor &a, const QColor &b, qreal t);
    QColor over(const QColor &top, const QColor &bottom);
    QColor withAlpha(QColor color, qreal alpha);
    // The hue of `color` at an Oklab lightness and chroma. HSL's lightness looks different in every hue, Oklab's doesn't.
    QColor toned(const QColor &color, qreal lightness, qreal chroma);

    // On whole device pixels, so that parts painted by two widgets meet without a step.
    QRectF snapped(const QPainter *p, const QRectF &rect);
    // The corners at `square` edges stay square, where the shape runs on into the next one.
    void fillRounded(QPainter *p, const QRectF &rect, qreal radius, const QColor &color, Qt::Edges square = {});
    void strokeRounded(QPainter *p, const QRectF &rect, qreal radius, const QColor &color, qreal width);
    // Equally thick wherever it lands: at a fractional scale a one pixel rect covers one device pixel or two.
    void hairline(QPainter *p, const QLineF &line, const QColor &color);
    // Closed, or an arc of `span` (0 to 1) that starts `from` degrees clockwise of the top.
    void ring(QPainter *p, const QPointF &center, qreal outer, qreal width, const QColor &color, qreal from = 0, qreal span = 1);
    // Points down, plus quarter turns clockwise.
    void chevron(QPainter *p, const QPointF &center, qreal half, const QColor &color, int quarterTurns = 0, qreal pen = 1.4);
    void tick(QPainter *p, const QRectF &box, const QColor &color, qreal progress = 1);
}
