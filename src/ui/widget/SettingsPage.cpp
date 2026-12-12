#include "include/ui/widget/SettingsPage.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QStyleFactory>
#include <QAction>
#include <QFrame>
#include <QHash>
#include <functional>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScrollArea>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"
#include "include/ui/widget/ConnectCard.h"

namespace {
    // Lucide icon per well-known action; anything else gets a generic one so the text still lines up.
    QString iconFor(const QString &name) {
        static const QHash<QString, QString> map = {
            {"menu_basic_settings", "settings"},        {"menu_routing_settings", "route"},     {"menu_vpn_settings", "shield-check"},
            {"menu_preset_settings", "puzzle"},         {"menu_integration_settings", "link"},  {"menu_otp_manager", "key-round"}, {"menu_keyboard_shortcuts", "keyboard"},
            {"menu_manage_groups", "folders"},          {"menu_add_subscription", "rss"},       {"actionAdd_New_Group", "plus"},
            {"actionUpdate_All_Subscriptions", "refresh-cw"}, {"menu_update_subscription", "refresh-cw"}, {"actionEdit_Group", "pencil"},
            {"actionDelete_Group", "trash-2"},          {"actionTraffic_Stats", "chart-column"}, {"menu_exit", "log-out"},
            {"menu_scan_qr", "scan-line"},              {"menu_add_from_clipboard", "clipboard-paste"}, {"menu_add_from_input", "keyboard"},
            {"actionUrl_Test_Group", "zap"},            {"actionSpeedtest_Group", "gauge"},     {"actionAdblock", "ban"},
            {"actionAdd_profile_from_File", "file-up"}, {"actionAuto_Selector", "wand-sparkles"}, {"menu_open_dashboard", "layout-dashboard"},
            {"actionRule_Tester", "flask-conical"},     {"actionUpdate_Rule_Sets", "cloud-download"}, {"actionRestart_Proxy", "rotate-cw"},
            {"menu_open_config_folder", "folder-open"}, {"actionAllow_LAN", "wifi"},            {"actionStart_with_system", "power"},
            {"actionRemember_last_proxy", "history"},   {"actionCheck_For_Update", "download"}, {"actionAbout", "info"},
            {"actionHide_window", "eye-off"},           {"actionRestart_Program", "rotate-cw"}, {"menu_add_from_input", "keyboard"},
        };
        return map.value(name, QStringLiteral("sliders-horizontal"));
    }

    QString cleaned(QString text) {
        text.remove(QLatin1Char('&'));
        while (text.endsWith(QLatin1Char('.')) ) text.chop(1);
        return text.trimmed();
    }

    class Row : public QAbstractButton {
    public:
        Row(QAction *action, QWidget *parent) : QAbstractButton(parent), m_action(action) {
            setCursor(Qt::PointingHandCursor);
            setFocusPolicy(Qt::NoFocus);
            setMinimumHeight(38);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            if (action->isCheckable()) {
                m_toggle = new ToggleSwitch(this);
                m_toggle->setOn(action->isChecked(), false);
                m_toggle->setAttribute(Qt::WA_TransparentForMouseEvents);
                connect(action, &QAction::toggled, m_toggle, [this](bool on) { m_toggle->setOn(on); });
            }
            connect(action, &QAction::changed, this, [this] { sync(); });
            connect(this, &QAbstractButton::clicked, action, [action] { action->trigger(); });
            sync();
        }

        QSize sizeHint() const override { return {200, 38}; }

    protected:
        void paintEvent(QPaintEvent *) override {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            if (underMouse() || isDown()) {
                p.fillRect(rect(), palette().color(QPalette::Button).lighter(isDown() ? 125 : 108));
            }
            const QColor text = isEnabled() ? palette().color(QPalette::Text) : palette().color(QPalette::PlaceholderText);
            QFont f = font();
            f.setPixelSize(13);
            p.setFont(f);
            p.setPen(text);
            p.drawPixmap(14, (height() - 16) / 2, Lucide::pixmap(iconFor(m_action->objectName()), palette().color(QPalette::Link), 16, devicePixelRatioF()));
            p.drawText(QRect(44, 0, width() - 44 - 60, height()), Qt::AlignLeft | Qt::AlignVCenter,
                       fontMetrics().elidedText(m_label, Qt::ElideRight, width() - 44 - 60));
            if (!m_toggle) {
                p.drawPixmap(width() - 30, (height() - 16) / 2,
                             Lucide::pixmap(QStringLiteral("chevron-right"), palette().color(QPalette::PlaceholderText), 16, devicePixelRatioF()));
            }
        }

        void resizeEvent(QResizeEvent *) override {
            if (m_toggle) m_toggle->move(width() - m_toggle->width() - 12, (height() - m_toggle->height()) / 2);
        }

    private:
        void sync() {
            m_label = cleaned(m_action->text());
            setEnabled(m_action->isEnabled());
            setVisible(m_action->isVisible());
            update();
        }

        QPointer<QAction> m_action;
        ToggleSwitch *m_toggle = nullptr;
        QString m_label;
    };
}

QLabel *SettingsPage::heading(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text.toUpper(), parent);
    label->setObjectName(QStringLiteral("settingsHeading"));
    return label;
}

QFrame *SettingsPage::newCard(QWidget *parent) {
    auto *frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("settingsCard"));
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    return frame;
}

void SettingsPage::addCardSeparator(QVBoxLayout *card, int leftMargin) {
    auto *sep = new QFrame;
    sep->setObjectName(QStringLiteral("cardSeparator"));
    sep->setFixedHeight(1);
    auto *wrap = new QHBoxLayout;
    wrap->setContentsMargins(leftMargin, 0, 0, 0);
    wrap->addWidget(sep);
    card->addLayout(wrap);
}

QWidget *SettingsPage::newScrollPage(QStackedWidget *pages, QVBoxLayout *&body) {
    auto *page = new QWidget(pages);
    page->setObjectName(QStringLiteral("settingsPage"));
    auto *outer = new QVBoxLayout(page);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);
    auto *content = new QWidget;
    content->setObjectName(QStringLiteral("settingsBody"));
    body = new QVBoxLayout(content);
    body->setContentsMargins(0, 4, 6, 16);
    body->setSpacing(6);
    scroll->setWidget(content);
    pages->addWidget(page);
    return page;
}

void SettingsPage::clearPage(QVBoxLayout *body) {
    while (auto *item = body->takeAt(0)) {
        if (auto *w = item->widget()) w->deleteLater();
        if (auto *l = item->layout()) {
            while (auto *sub = l->takeAt(0)) {
                if (auto *sw = sub->widget()) sw->deleteLater();
                delete sub;
            }
        }
        delete item;
    }
}

SettingsPage::SettingsPage(const QList<Section> &sections, QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("settingsPage"));
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);

    auto *body = new QWidget;
    body->setObjectName(QStringLiteral("settingsBody"));
    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(0, 4, 6, 16);
    lay->setSpacing(6);
    scroll->setWidget(body);

    for (const auto &section : sections) {
        lay->addSpacing(8);
        lay->addWidget(heading(section.title, body));
        auto *frame = SettingsPage::newCard(body);
    auto *card = static_cast<QVBoxLayout *>(frame->layout());
        lay->addWidget(frame);

        bool first = true;
        const auto addSeparator = [&] {
            SettingsPage::addCardSeparator(card, 44);
        };

        if (section.themePicker) {
            auto *row = new QWidget(frame);
            row->setMinimumHeight(42);
            auto *h = new QHBoxLayout(row);
            h->setContentsMargins(14, 4, 12, 4);
            h->setSpacing(10);
            auto *icon = new QLabel(row);
            icon->setPixmap(Lucide::pixmap(QStringLiteral("palette"), palette().color(QPalette::Link), 16, devicePixelRatioF()));
            icon->setFixedWidth(22);
            h->addWidget(icon);
            h->addWidget(new QLabel(tr("Theme"), row), 1);
            themeCombo = new QComboBox(row);
            themeCombo->setMinimumWidth(170);
            themeCombo->addItem(QStringLiteral("System"));
            themeCombo->addItems(QStyleFactory::keys());
            themeCombo->addItems({QStringLiteral("QDarkStyle"), QStringLiteral("FlatGray"), QStringLiteral("LightBlue"),
                                  QStringLiteral("SoftPink"), QStringLiteral("BlackSoft"), QStringLiteral("Shadowrocket")});
            connect(themeCombo, &QComboBox::activated, this, [this](int i) { emit themePicked(themeCombo->itemText(i)); });
            h->addWidget(themeCombo);
            card->addWidget(row);
            first = false;
        }
        for (QAction *action : section.actions) {
            if (action == nullptr) continue;
            if (!first) addSeparator();
            card->addWidget(new Row(action, body));
            first = false;
        }
    }
    lay->addStretch(1);
}

void SettingsPage::setCurrentTheme(const QString &theme) {
    if (themeCombo == nullptr) return;
    const int i = themeCombo->findText(theme, Qt::MatchFixedString);
    if (i >= 0) themeCombo->setCurrentIndex(i);
}

QWidget *SettingsPage::cardOf(const QList<QAction *> &actions, QWidget *parent) {
    auto *frame = SettingsPage::newCard(parent);
    auto *card = static_cast<QVBoxLayout *>(frame->layout());
    bool first = true;
    for (QAction *action : actions) {
        if (action == nullptr) continue;
        if (!first) {
            SettingsPage::addCardSeparator(card, 44);
        }
        card->addWidget(new Row(action, frame));
        first = false;
    }
    return frame;
}

ListRow::ListRow(const QPixmap &leading, const QString &title, const QString &detail, int minHeight, bool wrapDetail,
                 const QString &badge, QWidget *parent) : QWidget(parent) {
    setCursor(Qt::PointingHandCursor);
    setMinimumHeight(minHeight);
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(14, 6, 8, 6);
    h->setSpacing(12);
    auto *icon = new QLabel(this);
    icon->setPixmap(leading);
    icon->setFixedWidth(24);
    h->addWidget(icon);
    auto *col = new QVBoxLayout;
    col->setSpacing(1);
    auto *titleLabel = new QLabel(title, this);
    titleLabel->setObjectName(QStringLiteral("cardTitle"));
    auto *sub = new QLabel(detail, this);
    sub->setObjectName(QStringLiteral("cardSubtitle"));
    sub->setWordWrap(wrapDetail);
    col->addWidget(titleLabel);
    col->addWidget(sub);
    h->addLayout(col, 1);
    if (!badge.isEmpty()) {
        auto *badgeLabel = new QLabel(badge, this);
        badgeLabel->setObjectName(QStringLiteral("activeBadge"));
        h->addWidget(badgeLabel);
    }
    for (auto *child : findChildren<QLabel *>()) child->setAttribute(Qt::WA_TransparentForMouseEvents);
}

QToolButton *ListRow::addButton(const QString &iconName, const QString &tip) {
    const auto sc = ShellColors::from(qApp->palette());
    auto *b = new QToolButton(this);
    b->setIcon(Lucide::icon(iconName, sc.muted, sc.text, 16));
    b->setIconSize(QSize(16, 16));
    b->setToolTip(tip);
    b->setFixedSize(30, 30);
    b->setCursor(Qt::PointingHandCursor);
    layout()->addWidget(b);
    return b;
}

void ListRow::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && onClick) onClick();
}
