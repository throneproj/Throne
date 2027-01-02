#pragma once

#include <QBrush>
#include <QColor>
#include <QPalette>
#include <QPointF>
#include <QRectF>

#include <array>

class QLineF;
class QPainter;

// The colours ThroneStyle paints with: the tones of surfaces and of the lines on them, and the tray icon's state colours.
struct ThroneLook {
    enum class Mode { Off, Core, SystemProxy, Tun, Working };

    bool dark = false;
    QColor back;    // windows
    QColor sheet;   // panes, lists
    QColor band;    // behind a list's titles, from where it melts into sheet
    QColor running; // the running profile's row
    QColor popup;   // menus, tooltips
    QColor well;    // fields that lie on back
    QColor ink;
    QColor softInk; // icons, which look brighter than text
    QColor ink2;    // titles, tabs
    QColor muted;   // hints, row numbers, a log line's time and marks
    QColor ink3;    // placeholders, small marks
    QColor accent;  // focus and other lines
    QColor fill;    // ticked boxes, the accepting button
    QColor onFill;
    QColor good, fair, slow, info, danger;
    qreal tintLight = 0, tintChroma = 0; // of coloured text
    qreal mutedLight = 0; // of coloured words in the log, as bright as muted

    // Steps between surfaces: how strongly ink is washed over whatever lies below.
    qreal stripe = 0, hover = 0, selected = 0;
    qreal rowHover = 0, rowSelected = 0; // of rows with lines between them
    qreal control = 0, controlHover = 0, controlDown = 0;
    qreal line = 0, fieldLine = 0, paneLine = 0;
    qreal rowLine = 0, pinLine = 0, titleLine = 0; // in a list: below a row, the last pinned one and the titles

    // A list's row as it shows. Its levels go from 0 to 1, and lie between while they fade.
    struct Row {
        bool exists = false;
        qreal running = 0, selected = 0, hover = 0;
        qreal line = 0; // how strong the one below it is
    };

    static ThroneLook forScheme(bool dark);
    static ThroneLook fromPalette(const QPalette &palette);

    [[nodiscard]] QColor wash(qreal alpha) const;
    [[nodiscard]] QColor sheetWash(qreal alpha) const; // solid, as it looks over sheet
    [[nodiscard]] QColor rowFill(const Row &row) const; // over sheet too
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

    // Halves go up, below zero too and where a rounding error leaves them just short: the screen and a picture of it must agree.
    int wholePixel(qreal at);
    // On whole device pixels, so that parts painted by two widgets meet without a step.
    QRectF snapped(const QPainter *p, const QRectF &rect);
    // The corners at `square` edges stay square, where the shape runs on into the next one.
    void fillRounded(QPainter *p, const QRectF &rect, qreal radius, const QBrush &brush, Qt::Edges square = {});
    void strokeRounded(QPainter *p, const QRectF &rect, qreal radius, const QColor &color, qreal width);

    // Equally thick wherever it lands: at a fractional scale a one pixel rect covers one device pixel or two.
    void hairline(QPainter *p, const QLineF &line, const QColor &color);
    qreal thinLine(const QPainter *p); // the same thickness, in the painter's own units

    // Lists with many columns are grids: a line below each row, and a round fill over each that stands out. Both are softer at their ends.
    // A row's line in device pixels: one and a half logical ones, since one is lost to a quick look and two and a half make buttons of the rows.
    int rowLine(qreal dpr);
    constexpr int kLineRoom = 2; // what it takes of a row at any scale, for the text to stand in the middle of the rest
    constexpr int kTitleGap = 4; // free between the titles' line and the first row
    constexpr qreal kFillRadius = 8, kCellRadius = 6;
    constexpr int kFillReach = 10; // how far a row's fill changes the rows beside it: their lines and their corners
    QRectF rowFace(const QPainter *p, const QRectF &row); // what the line leaves of the row
    QRectF fillFace(const QPainter *p, const QRectF &row, Qt::Edges open = {}); // and the fill's place in it: at `open` sides, where a scroll bar follows, up to the edge
    QRectF cellFace(const QPainter *p, const QRectF &cell); // what a single cell fills
    void lineBelow(QPainter *p, const QRectF &row, const QColor &color, Qt::Edges open = {});
    // The middle one of three rows, `row` in size. The fills of running and selected ones cover the lines they touch, and equal ones side by side join.
    void gridRow(QPainter *p, const ThroneLook &look, const QRectF &row, const std::array<ThroneLook::Row, 3> &rows, Qt::Edges open = {});

    // Closed, or an arc of `span` (0 to 1) that starts `from` degrees clockwise of the top.
    void ring(QPainter *p, const QPointF &center, qreal outer, qreal width, const QColor &color, qreal from = 0, qreal span = 1);
    // Points down, plus quarter turns clockwise.
    void chevron(QPainter *p, const QPointF &center, qreal half, const QColor &color, int quarterTurns = 0, qreal pen = 1.4);
    void tick(QPainter *p, const QRectF &box, const QColor &color, qreal progress = 1);
}
