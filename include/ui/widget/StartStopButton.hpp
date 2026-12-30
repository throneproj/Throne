#pragma once

#include <QToolButton>
#include <QColor>
#include <QPixmap>

class QPainter;
class QPropertyAnimation;
struct ThroneLook;

class StartStopButton : public QToolButton {
    Q_OBJECT
    Q_PROPERTY(qreal morph READ morph WRITE setMorph)
    Q_PROPERTY(qreal spin READ spin WRITE setSpin)
    Q_PROPERTY(qreal dim READ dim WRITE setDim)
    Q_PROPERTY(qreal press READ press WRITE setPress)
    Q_PROPERTY(QColor ringColor READ ringColor WRITE setRingColor)
    Q_PROPERTY(qreal sweep READ sweep WRITE setSweep)
    Q_PROPERTY(qreal hover READ hover WRITE setHover)

public:
    enum class State { Disabled, Idle, Connecting, Running, Disconnecting };
    Q_ENUM(State)

    // Mirrors the tray-icon modes computed in MainWindow::refresh_status.
    enum class Mode { Off, Core, SystemProxy, Tun };
    Q_ENUM(Mode)

    enum class Lock { Hidden, Pending, Blocking, Passing, Fault };
    Q_ENUM(Lock)

    explicit StartStopButton(QWidget *parent = nullptr);

    void setState(State s);
    State state() const { return m_state; }

    void setMode(Mode m);
    Mode mode() const { return m_mode; }

    void setLock(Lock l);
    Lock lock() const { return m_lock; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

    qreal morph() const { return m_morph; }
    void setMorph(qreal v) { m_morph = v; update(); }
    qreal spin() const { return m_spin; }
    void setSpin(qreal v) { m_spin = v; update(); }
    qreal dim() const { return m_dim; }
    void setDim(qreal v) { m_dim = v; update(); }
    qreal press() const { return m_press; }
    void setPress(qreal v) { m_press = v; update(); }
    QColor ringColor() const { return m_ringColor; }
    void setRingColor(const QColor &c) { m_ringColor = c; update(); }
    qreal sweep() const { return m_sweep; }
    void setSweep(qreal v) { m_sweep = v; update(); }
    qreal hover() const { return m_hover; }
    void setHover(qreal v) { m_hover = v; update(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    void enterEvent(QEnterEvent *) override;
    void leaveEvent(QEvent *) override;
    void changeEvent(QEvent *) override;
    bool event(QEvent *e) override;

private:
    void applyState(bool animated);
    void animate(QPropertyAnimation *anim, const QVariant &to, int duration);
    void setLoopRunning(QPropertyAnimation *anim, bool running);
    void updateLoops();
    void updateToolTip();
    void ensureChromeCache();
    void paintLook(QPainter &p, const ThroneLook &look);
    QRectF lockBox(const QRectF &area) const;
    QColor lockColor() const;
    qreal lockOpacity() const;
    void paintLock(QPainter &p, const QRectF &area);

    QColor modeColor(Mode m) const;
    QColor idleRingColor() const;
    QColor glyphColor() const;
    QColor targetRingColor() const;

    State m_state = State::Idle; // forced to Disabled in the constructor
    Mode m_mode = Mode::Off;
    Lock m_lock = Lock::Hidden;

    qreal m_morph = 0.0; // 0 = play triangle, 1 = stop square
    qreal m_spin = 0.0;
    qreal m_dim = 1.0;
    qreal m_press = 0.0;
    QColor m_ringColor;
    // The Throne theme only.
    qreal m_sweep = 0.0; // 0 = an arc that turns, 1 = a closed ring
    qreal m_hover = 0.0;

    QPropertyAnimation *m_morphAnim = nullptr;
    QPropertyAnimation *m_dimAnim = nullptr;
    QPropertyAnimation *m_pressAnim = nullptr;
    QPropertyAnimation *m_ringColorAnim = nullptr;
    QPropertyAnimation *m_spinAnim = nullptr;
    QPropertyAnimation *m_sweepAnim = nullptr;
    QPropertyAnimation *m_hoverAnim = nullptr;

    bool m_shown = false;

    QPixmap m_chromeCache;
    QSize m_chromeKeySize;
    qreal m_chromeKeyDpr = 0.0;
    uint m_chromeKeyState = 0;
    uint m_chromeKeySub = 0;

    QPixmap m_lockCache;
    Lock m_lockKeyLock = Lock::Hidden;
    qreal m_lockKeySize = 0.0;
    qreal m_lockKeyDpr = 0.0;
};
