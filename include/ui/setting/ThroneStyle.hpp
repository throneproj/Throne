#pragma once

#include "include/ui/setting/ThroneLook.hpp"

#include <QHash>
#include <QPointer>
#include <QProxyStyle>

#include <memory>

class QAbstractItemView;
class ThroneMenuChrome;
class QStyleOptionButton;
class QStyleOptionFrame;
class QStyleOptionMenuItem;
class QStyleOptionProgressBar;
class QStyleOptionSlider;
class QStyleOptionTab;
class QStyleOptionToolButton;
class QStyleOptionViewItem;
class QTabBar;
class QVariantAnimation;

// Fusion's behaviour with a ThroneLook painted over it. A check box with a "lookMode" property (ThroneLook::Mode) ticks in that mode's colour.
class ThroneStyle : public QProxyStyle {
public:
    explicit ThroneStyle(const ThroneLook &look);
    ~ThroneStyle() override;

    QPalette standardPalette() const override;
    void polish(QWidget *widget) override;
    void unpolish(QWidget *widget) override;
    using QProxyStyle::polish;
    using QProxyStyle::unpolish;

    int pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const override;
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *data) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size, const QWidget *widget) const override;
    QRect subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const override;
    QRect subControlRect(ComplexControl control, const QStyleOptionComplex *option, SubControl sub, const QWidget *widget) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *p, const QWidget *widget) const override;
    void drawControl(ControlElement element, const QStyleOption *option, QPainter *p, const QWidget *widget) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex *option, QPainter *p, const QWidget *widget) const override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    // What fades on a widget; a tab bar's tabs follow from FirstTab on.
    enum Part { Hover, Focus, FieldHover, Tick, FirstTab };

    struct Level {
        qreal value = 0;
        qreal target = 0;
        QPointer<QVariantAnimation> run;
    };

    struct TabSlide {
        int index = -1;
        QRectF shown, from, to;
        QPointer<QVariantAnimation> run;
    };

    struct Motion {
        QHash<int, Level> levels;
        TabSlide tab;
        QPointer<QVariantAnimation> busy;
    };

    Motion &motionOf(const QWidget *widget) const;
    // 0 to 1, on its way to whether `on` holds.
    qreal level(const QWidget *widget, int part, bool on, int inMs, int outMs) const;
    qreal hoverLevel(const QStyleOption *option, const QWidget *widget) const;
    QRectF tabShape(const QTabBar *bar, int index, const QRectF &target) const;
    qreal busyPhase(const QWidget *widget) const;

    QColor fieldFill(const QWidget *widget) const;
    void drawFocus(const QStyleOption *option, QPainter *p, const QRectF &rect, qreal radius) const;
    void drawButtonFace(const QStyleOptionButton *option, QPainter *p, const QWidget *widget) const;
    void drawField(const QStyleOption *option, QPainter *p, const QWidget *widget, const QColor &fill) const;
    void drawFrame(const QStyleOption *option, QPainter *p, const QWidget *widget) const;
    void drawCheckMark(const QStyleOption *option, QPainter *p, const QRectF &box, const QColor &fill, qreal ticked, qreal hover, bool partly) const;
    void drawPane(QPainter *p, const QRect &rect, const QWidget *widget, const QAbstractItemView *list) const;
    void drawRow(const QStyleOptionViewItem *option, QPainter *p, const QWidget *widget) const;
    void drawGridCell(const QStyleOptionViewItem *option, QPainter *p, const QAbstractItemView *list) const;
    void drawTab(const QStyleOptionTab *option, QPainter *p, const QWidget *widget) const;
    void drawTabLabel(const QStyleOptionTab *option, QPainter *p, const QWidget *widget) const;
    void drawToolButton(const QStyleOptionToolButton *option, QPainter *p, const QWidget *widget) const;
    void drawMenuItem(const QStyleOptionMenuItem *option, QPainter *p, const QWidget *widget) const;
    void drawProgress(ControlElement part, const QStyleOptionProgressBar *option, QPainter *p, const QWidget *widget) const;
    void drawScrollBar(const QStyleOptionSlider *option, QPainter *p, const QWidget *widget) const;

    const ThroneLook m_look;
    mutable QHash<const QObject *, Motion> m_motions;
    std::unique_ptr<ThroneMenuChrome> m_menus;
};
