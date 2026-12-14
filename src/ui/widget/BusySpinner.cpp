#include "include/ui/widget/BusySpinner.hpp"

#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/MotionPrefs.h"
#include "include/ui/utils/ProfilesTableMotion.h"

#include <QPainter>

namespace {
    constexpr int kFrameMs = 40;
    constexpr int kTurnMs = 900;
    constexpr int kReach = ProfilesTableMotion::kSpinnerRadius + 2;
}

BusySpinner::BusySpinner(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(sizeHint());
    m_clock.start();
    m_timer.setTimerType(Qt::CoarseTimer);
    m_timer.setInterval(kFrameMs);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        if (MotionPrefs::enabled()) update();
        else hide();
    });
    hide();
}

QSize BusySpinner::sizeHint() const {
    return {2 * kReach, 2 * kReach};
}

void BusySpinner::start() {
    m_started = true;
    if (!MotionPrefs::enabled()) {
        hide();
        return;
    }
    show();
    syncTimer();
}

void BusySpinner::stop() {
    m_started = false;
    m_timer.stop();
    hide();
}

void BusySpinner::syncTimer() {
    if (m_started && isVisible()) {
        if (!m_timer.isActive()) m_timer.start();
    } else {
        m_timer.stop();
    }
}

void BusySpinner::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    syncTimer();
}

void BusySpinner::hideEvent(QHideEvent *event) {
    m_timer.stop();
    QWidget::hideEvent(event);
}

void BusySpinner::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    const qreal angle = qreal(m_clock.elapsed() % kTurnMs) * 360 / kTurnMs;
    ProfilesTableMotion::paintSpinner(&painter, QRectF(rect()).center(), angle, themeManager()->tokens.accent);
}
