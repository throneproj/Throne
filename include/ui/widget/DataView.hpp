#pragma once

#include "include/ui/utils/DataViewContent.h"

#include <QElapsedTimer>
#include <QList>
#include <QRect>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <array>

class QPainter;

// The top bar's status, painted: up to two rows, each toned text with links or a segmented bar with its caption.
// Its 25 fps timer runs only while something moves; hidden, minimized or with animations off, every change lands at once.
class DataView : public QWidget {
    Q_OBJECT
public:
    explicit DataView(QWidget *parent = nullptr);

    // UI thread. Equal content is a no-op, so it may be called at 10 Hz with unchanged data.
    void setContent(const DataViewContent &content);
    const DataViewContent &content() const { return m_current.content; }

    QSize sizeHint() const override;
    // 0 x 0: the top bar's minimum width must not grow.
    QSize minimumSizeHint() const override;

signals:
    void actionTriggered(const QString &action);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    bool focusNextPrevChild(bool next) override;

private:
    static constexpr int kMaxRows = 2;

    struct SpanBox {
        QString text;
        QRectF rect;
        int baseline = 0;
        DataViewContent::Tone tone = DataViewContent::Tone::Text;
        int link = -1;
    };
    struct RowBox {
        QRect rect;
        int firstSpan = 0;
        int spanCount = 0;
        bool bar = false;
        QRect barRect;
        QRect groupRect;  // bar, gap and caption, row high
        QString caption;
        QPointF captionPos;
        bool cut = false;
    };
    struct LinkBox {
        QRect rect;
        QString action;
    };
    struct Layout {
        QList<SpanBox> spans;
        std::array<RowBox, kMaxRows> rows;
        int rowCount = 0;
        int underline = 1;  // pixel rows below the baseline
        int hoverUnderline = 1;
        QList<LinkBox> links;  // content order
    };
    struct Tween {
        qint64 start = 0;
        int duration = 0;
        QList<qreal> from;
        QList<qreal> to;  // shares of the bar, 0..1
        qreal at(qsizetype index, qint64 t) const;
        QList<qreal> shownAt(qint64 t) const;
        bool runningAt(qint64 t) const { return duration > 0 && t < start + duration; }
        bool changedBetween(qint64 since, qint64 t) const { return duration > 0 && start < t && start + duration > since; }
    };
    struct Fade {
        qint64 start = 0;
        int duration = 0;
        qreal fromOpacity = 1;
        qreal toOpacity = 1;
        int fromDy = 0;
        int toDy = 0;
        qreal progress(qint64 t) const;
        qreal opacity(qint64 t) const;
        int dy(qint64 t) const;
        bool runningAt(qint64 t) const { return duration > 0 && t < start + duration; }
        bool changedBetween(qint64 since, qint64 t) const { return duration > 0 && start < t && start + duration > since; }
    };
    struct Layer {
        DataViewContent content;
        Layout layout;
        std::array<Tween, kMaxRows> bars;
        Fade fade;
        // Row 0's bar carried over a key change: drawn at full opacity, gliding by barShift back to its own place.
        bool sharedBar = false;
        QPoint barShift;
        // Row 0's bar is drawn by the newer layer.
        bool barHandedOn = false;
    };

    qint64 now() const { return m_clock.elapsed(); }
    // What moving things are painted at: the last tick's time, so a paint matches the region that tick dirtied.
    qint64 frameTime() const { return m_timer.isActive() ? m_lastTick : now(); }
    bool canRun() const;
    bool moving(qint64 t) const;
    void ensureTimer();
    void tick();
    void settle();

    Layout layOut(const DataViewContent &content) const;
    void relayout();
    void updateInPlace(const DataViewContent &content, bool animate, qint64 t);
    void replace(const DataViewContent &content, bool animate, qint64 t);
    static Tween tweenTo(const QList<qreal> &shown, QList<qreal> target, bool animate, qint64 t);
    static QPoint barOffset(const Layer &layer, qint64 t);

    QColor toneColor(DataViewContent::Tone tone) const;
    void paintLayer(QPainter &painter, const Layer &layer, qint64 t, const QRect &dirty, bool current) const;
    void paintBar(QPainter &painter, const Layer &layer, int row, qint64 t, const QPoint &offset) const;

    int linkAt(const QPoint &pos) const;
    QString focusedAction() const;
    void linksChanged(const QString &focusAction);
    void refreshHover();
    void syncFocusRect();
    QString toolTipAt(const QPoint &pos, QRect *area) const;

    Layer m_current;
    QList<Layer> m_leaving;  // fading out, oldest first
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastTick = 0;

    int m_hoverLink = -1;
    QRect m_hoverRect;
    int m_focusLink = -1;
    QRect m_focusRect;
    int m_pressedLink = -1;
    QString m_pressedAction;
    QPoint m_mousePos;
    bool m_mouseInside = false;
};
