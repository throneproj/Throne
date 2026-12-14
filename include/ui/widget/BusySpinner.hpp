#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

// A small turning ring, on the motion engine's 25 fps cadence; nothing runs while it is stopped or animations are off.
class BusySpinner : public QWidget {
public:
    explicit BusySpinner(QWidget *parent = nullptr);

    // Shows it and turns it; stays hidden while MotionPrefs::enabled() is false.
    void start();
    void stop();

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void syncTimer();

    QTimer m_timer;
    QElapsedTimer m_clock;
    bool m_started = false;
};
