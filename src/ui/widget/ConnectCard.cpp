#include "include/ui/widget/ConnectCard.h"

#include <QHBoxLayout>
#include <QMouseEvent>
#include <functional>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include "include/ui/utils/LucideIcon.h"

ToggleSwitch::ToggleSwitch(QWidget *parent) : QAbstractButton(parent) {
    setCheckable(false);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setFixedSize(sizeHint());
    m_anim = new QVariantAnimation(this);
    m_anim->setDuration(140);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
        m_pos = v.toReal();
        update();
    });
}

void ToggleSwitch::setOn(bool on, bool animate) {
    if (m_on == on && !m_anim->state()) return;
    m_on = on;
    m_anim->stop();
    if (animate && isVisible()) {
        m_anim->setStartValue(m_pos);
        m_anim->setEndValue(on ? 1.0 : 0.0);
        m_anim->start();
    } else {
        m_pos = on ? 1.0 : 0.0;
        update();
    }
}

void ToggleSwitch::setBusy(bool busy) {
    if (m_busy == busy) return;
    m_busy = busy;
    update();
}

void ToggleSwitch::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
    const QColor on = palette().color(QPalette::Link);
    const QColor off(0x39, 0x39, 0x3d);
    QColor track(off.red() + int((on.red() - off.red()) * m_pos), off.green() + int((on.green() - off.green()) * m_pos),
                 off.blue() + int((on.blue() - off.blue()) * m_pos));
    if (!isEnabled()) track.setAlphaF(0.5);
    p.setPen(Qt::NoPen);
    p.setBrush(track);
    p.drawRoundedRect(r, r.height() / 2, r.height() / 2);

    const qreal d = r.height() - 4;
    const qreal x = r.left() + 2 + (r.width() - d - 4) * m_pos;
    p.setBrush(Qt::white);
    p.drawEllipse(QRectF(x, r.top() + 2, d, d));
    if (m_busy) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(on, 2, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(QRectF(x + 3, r.top() + 5, d - 6, d - 6), 90 * 16, 100 * 16);
    }
}

namespace {
    class ClickableRow : public QWidget {
    public:
        using QWidget::QWidget;
        std::function<void()> onClick;

    protected:
        void mouseReleaseEvent(QMouseEvent *e) override {
            if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick) onClick();
        }
    };
}

ConnectCard::ConnectCard(QWidget *parent) : QFrame(parent) {
    setObjectName(QStringLiteral("connectCard"));
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 2, 0, 2);
    lay->setSpacing(0);

    auto start = addRow(QStringLiteral("rocket"), tr("Not Connected"), QString(), false);
    m_start = start.toggle;
    m_startTitle = start.title;
    m_startSubtitle = start.subtitle;
    m_proxy = addRow(QStringLiteral("globe"), tr("System Proxy"), QString(), true).toggle;
    m_tun = addRow(QStringLiteral("shield-check"), tr("Tun Mode"), QString(), true).toggle;

    // Routing: shows the active profile, a click opens the chooser.
    auto row = addRow(QStringLiteral("route"), tr("Routing"), QString(), true);
    row.toggle->hide();
    auto *clickable = new ClickableRow(this);
    clickable->setMinimumHeight(40);
    clickable->setCursor(Qt::PointingHandCursor);
    clickable->onClick = [this] { emit routingClicked(); };
    qobject_cast<QVBoxLayout *>(layout())->replaceWidget(row.widget, clickable);
    // Rebuild the row's content inside the clickable one.
    delete row.widget;
    auto *h = new QHBoxLayout(clickable);
    h->setContentsMargins(14, 2, 12, 2);
    h->setSpacing(10);
    auto *icon = new QLabel(clickable);
    icon->setObjectName(QStringLiteral("cardEmoji"));
    icon->setPixmap(Lucide::pixmap(QStringLiteral("route"), palette().color(QPalette::Link), 16));
    icon->setFixedWidth(22);
    icon->setAlignment(Qt::AlignCenter);
    h->addWidget(icon);
    auto *title = new QLabel(tr("Routing"), clickable);
    title->setObjectName(QStringLiteral("cardTitle"));
    h->addWidget(title, 1);
    m_routingValue = new QLabel(clickable);
    m_routingValue->setObjectName(QStringLiteral("cardSubtitle"));
    h->addWidget(m_routingValue);
    auto *chev = new QLabel(clickable);
    chev->setPixmap(Lucide::pixmap(QStringLiteral("chevron-right"), palette().color(QPalette::PlaceholderText), 16));
    chev->setObjectName(QStringLiteral("cardEmoji"));
    h->addWidget(chev);
    m_routingRow = clickable;
}

void ConnectCard::setRoutingName(const QString &name) {
    if (m_routingValue != nullptr) m_routingValue->setText(name);
}

ConnectCard::Row ConnectCard::addRow(const QString &iconName, const QString &title, const QString &subtitle, bool separatorAbove) {
    auto *lay = qobject_cast<QVBoxLayout *>(layout());
    if (separatorAbove) {
        auto *sep = new QFrame(this);
        sep->setObjectName(QStringLiteral("cardSeparator"));
        sep->setFixedHeight(1);
        auto *wrap = new QHBoxLayout;
        wrap->setContentsMargins(44, 0, 0, 0);
        wrap->addWidget(sep);
        lay->addLayout(wrap);
    }
    Row row;
    row.widget = new QWidget(this);
    row.widget->setMinimumHeight(subtitle.isEmpty() ? 40 : 46);
    auto *h = new QHBoxLayout(row.widget);
    h->setContentsMargins(14, 2, 14, 2);
    h->setSpacing(10);

    auto *icon = new QLabel(row.widget);
    icon->setObjectName(QStringLiteral("cardEmoji"));
    icon->setPixmap(Lucide::pixmap(iconName, palette().color(QPalette::Link), 16));
    icon->setFixedWidth(22);
    icon->setAlignment(Qt::AlignCenter);
    h->addWidget(icon);

    auto *col = new QVBoxLayout;
    col->setSpacing(0);
    row.title = new QLabel(title, row.widget);
    row.title->setObjectName(QStringLiteral("cardTitle"));
    row.subtitle = new QLabel(subtitle, row.widget);
    row.subtitle->setObjectName(QStringLiteral("cardSubtitle"));
    row.subtitle->setVisible(!subtitle.isEmpty());
    col->addWidget(row.title);
    col->addWidget(row.subtitle);
    h->addLayout(col, 1);

    row.toggle = new ToggleSwitch(row.widget);
    h->addWidget(row.toggle);
    lay->addWidget(row.widget);
    return row;
}

void ConnectCard::setConnection(bool on, bool busy, const QString &title, const QString &subtitle) {
    m_startTitle->setText(title);
    m_startSubtitle->setText(subtitle);
    m_startSubtitle->setVisible(!subtitle.isEmpty());
    m_start->setBusy(busy);
    m_start->setOn(on);
}
