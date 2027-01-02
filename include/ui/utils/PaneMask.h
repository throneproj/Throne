#pragma once

#include <QEvent>
#include <QPainterPath>
#include <QRegion>
#include <QWidget>

// Clip the content stack and all its descendants, leaving the tab pane's border intact.
class PaneMask : public QObject {
public:
    explicit PaneMask(QWidget *widget, int radius) : QObject(widget), m_widget(widget), m_radius(radius) {
        widget->installEventFilter(this);
        updateMask();
    }

    void setRadius(int radius) {
        m_radius = radius;
        updateMask();
    }

protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Resize) updateMask();
        return false;
    }

private:
    void updateMask() {
        if (m_radius <= 0) {
            // Only give back the mask this object applied. A style may be masking the same widget, and
            // this object's event filter runs after the style's on every resize, so it would clear that.
            if (m_widget->mask() == m_applied) m_widget->clearMask();
            m_applied = QRegion();
            return;
        }
        QPainterPath path;
        const QRectF content = QRectF(m_widget->rect()).adjusted(1, 1, -1, -1);
        if (!content.isEmpty()) path.addRoundedRect(content, m_radius, m_radius);
        m_applied = QRegion(path.toFillPolygon().toPolygon());
        m_widget->setMask(m_applied);
    }

    QWidget *m_widget;
    int m_radius;
    QRegion m_applied; // what this object last set, so a foreign mask is left alone
};
