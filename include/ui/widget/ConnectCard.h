#pragma once

#include <QAbstractButton>
#include <QFrame>

class QLabel;
class QVariantAnimation;

// iOS-style switch. It never flips itself on click: the owner decides and calls setOn(), so the knob
// always shows the real state (a start that fails, a toggle the engine refuses).
class ToggleSwitch : public QAbstractButton {
    Q_OBJECT
public:
    explicit ToggleSwitch(QWidget *parent = nullptr);

    bool isOn() const { return m_on; }
    void setOn(bool on, bool animate = true);
    void setBusy(bool busy);

    QSize sizeHint() const override { return {38, 22}; }

protected:
    void paintEvent(QPaintEvent *) override;
    void nextCheckState() override {} // owner-driven

private:
    bool m_on = false;
    bool m_busy = false;
    qreal m_pos = 0; // 0 off .. 1 on
    QVariantAnimation *m_anim = nullptr;
};

// The card on top of Home: connection, system proxy and Tun mode, like Shadowrocket's.
class ConnectCard : public QFrame {
    Q_OBJECT
public:
    explicit ConnectCard(QWidget *parent = nullptr);

    ToggleSwitch *startSwitch() const { return m_start; }
    ToggleSwitch *proxySwitch() const { return m_proxy; }
    ToggleSwitch *tunSwitch() const { return m_tun; }

    void setConnection(bool on, bool busy, const QString &title, const QString &subtitle);
    // The routing profile shown on the fourth row; a click asks the owner to open a chooser.
    void setRoutingName(const QString &name);
    QWidget *routingRow() const { return m_routingRow; }

signals:
    void routingClicked();

private:
    struct Row {
        QWidget *widget = nullptr;
        QLabel *title = nullptr;
        QLabel *subtitle = nullptr;
        ToggleSwitch *toggle = nullptr;
    };
    Row addRow(const QString &iconName, const QString &title, const QString &subtitle, bool separatorAbove);

    ToggleSwitch *m_start = nullptr;
    ToggleSwitch *m_proxy = nullptr;
    ToggleSwitch *m_tun = nullptr;
    QLabel *m_startTitle = nullptr;
    QLabel *m_startSubtitle = nullptr;
    QWidget *m_routingRow = nullptr;
    QLabel *m_routingValue = nullptr;
};
