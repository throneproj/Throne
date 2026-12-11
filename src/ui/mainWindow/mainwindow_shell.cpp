#include <QEventLoop>
#include <QLibrary>
#include <QPointer>
#include <QWindow>
#include <QMouseEvent>
#include <algorithm>
#include <QGroupBox>
#include <QTimer>
#include "include/ui/mainwindow.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCoreApplication>
#include <QMenu>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QTabWidget>
#include <QAction>
#include <QVBoxLayout>

#include "include/configs/common/Outbound.h"
#include "include/database/RoutesRepo.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/global/RunningProfiles.hpp"
#include "include/global/Configs.hpp"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"
#include "include/ui/utils/ServerListView.h"
#include "include/ui/widget/ConnectCard.h"
#include "include/ui/widget/SettingsPage.h"


namespace {
    // Popup menus get rounded, shadow-less, translucent windows so the QSS radius shows; Shadowrocket theme only.
    class MenuStyler : public QObject {
    public:
        using QObject::QObject;

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (event->type() == QEvent::Polish && themeManager()->current_theme.compare(QStringLiteral("shadowrocket"), Qt::CaseInsensitive) == 0) {
                if (auto *menu = qobject_cast<QMenu *>(watched); menu != nullptr && !menu->isVisible() && !menu->testAttribute(Qt::WA_TranslucentBackground)) {
                    menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
                    menu->setAttribute(Qt::WA_TranslucentBackground);
                }
            }
            return false;
        }
    };
}

// The window's own chrome: the connect card on Home, the settings list, and the host page that shows
// former dialog windows inside the window.

namespace {
    // A thin strip on a window edge that hands the drag to the system's resize.
    class EdgeGrip : public QWidget {
    public:
        EdgeGrip(Qt::Edges edges, QWidget *window) : QWidget(window), m_edges(edges), m_window(window) {
            setAttribute(Qt::WA_TranslucentBackground);
            const bool horiz = edges & (Qt::LeftEdge | Qt::RightEdge);
            const bool vert = edges & (Qt::TopEdge | Qt::BottomEdge);
            if (horiz && vert) setCursor((edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge)) ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
            else setCursor(horiz ? Qt::SizeHorCursor : Qt::SizeVerCursor);
        }

    protected:
        void mousePressEvent(QMouseEvent *e) override {
            if (e->button() == Qt::LeftButton && m_window->windowHandle()) m_window->windowHandle()->startSystemResize(m_edges);
        }

    private:
        Qt::Edges m_edges;
        QWidget *m_window;
    };

    // The title area drags the window and toggles maximize on double click.
    class DragFilter : public QObject {
    public:
        explicit DragFilter(QWidget *window) : QObject(window), m_window(window) {}

    protected:
        bool eventFilter(QObject *, QEvent *e) override {
            if (e->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) {
                if (m_window->windowHandle()) m_window->windowHandle()->startSystemMove();
                return true;
            }
            if (e->type() == QEvent::MouseButtonDblClick && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) {
                if (m_window->isMaximized()) m_window->showNormal();
                else m_window->showMaximized();
                return true;
            }
            return false;
        }

    private:
        QWidget *m_window;
    };
}

// Windows only: our own title bar (the header strip) with minimise/maximise/close, so the sidebar can start at the very top.
void MainWindow::setupFramelessChrome(QHBoxLayout *bar) {
#ifdef Q_OS_WIN
    m_frameless = true;
    setWindowFlag(Qt::FramelessWindowHint, true);
    const auto sc = ShellColors::from(qApp->palette());
    const auto makeButton = [&](const QString &icon, const QString &tip) {
        auto *b = new QToolButton(this);
        b->setObjectName(QStringLiteral("plusButton"));
        b->setIcon(Lucide::icon(icon, sc.muted, sc.text, 16));
        b->setIconSize(QSize(16, 16));
        b->setFixedSize(32, 28);
        b->setToolTip(tip);
        b->setCursor(Qt::ArrowCursor);
        bar->addWidget(b);
        return b;
    };
    auto *minimize = makeButton(QStringLiteral("minus"), tr("Minimize"));
    connect(minimize, &QToolButton::clicked, this, &QWidget::showMinimized);
    m_maxButton = makeButton(QStringLiteral("square"), tr("Maximize"));
    connect(m_maxButton, &QAbstractButton::clicked, this, [this] {
        if (isMaximized()) showNormal();
        else showMaximized();
    });
    auto *close = makeButton(QStringLiteral("x"), tr("Close"));
    connect(close, &QToolButton::clicked, this, &QWidget::close);
    // Windows 11 rounds the corners of a window that asks for it; a frameless one is square otherwise. Older Windows ignores this.
    QTimer::singleShot(0, this, [this] {
        QLibrary dwm(QStringLiteral("dwmapi"));
        using SetAttribute = long(__stdcall *)(void *, unsigned long, const void *, unsigned long);
        if (auto set = reinterpret_cast<SetAttribute>(dwm.resolve("DwmSetWindowAttribute"))) {
            const unsigned long roundCorners = 2;  // DWMWCP_ROUND
            set(reinterpret_cast<void *>(winId()), 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &roundCorners, sizeof(roundCorners));
        }
    });
    for (const Qt::Edges edges : {Qt::Edges(Qt::LeftEdge), Qt::Edges(Qt::RightEdge), Qt::Edges(Qt::TopEdge), Qt::Edges(Qt::BottomEdge), Qt::Edges(Qt::LeftEdge | Qt::TopEdge),
                             Qt::Edges(Qt::RightEdge | Qt::TopEdge), Qt::Edges(Qt::LeftEdge | Qt::BottomEdge), Qt::Edges(Qt::RightEdge | Qt::BottomEdge)}) {
        m_grips << new EdgeGrip(edges, this);
    }
#else
    Q_UNUSED(bar)
#endif
}

void MainWindow::setupShell() {
    qApp->installEventFilter(new MenuStyler(qApp));
    // The old toolbar: everything on it now lives in the settings page, except the three switches below.
    for (QWidget *w : std::initializer_list<QWidget *>{
             ui->toolButton_program, ui->toolButton_preferences, ui->toolButton_testing, ui->toolButton_routing, ui->toolButton_tools,
             ui->toolButton_startstop, ui->checkBox_VPN, ui->checkBox_SystemProxy, ui->data_view}) {
        w->hide();
    }

    // The card belongs to Home only; the other pages use the full height.
    connectCard = new ConnectCard(ui->pageHome);
    {
        // The card and the list share one scroll area, so scrolling the list carries the card away too.
        auto *scroll = new QScrollArea(ui->pageHome);
        scroll->setObjectName(QStringLiteral("homeScroll"));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *body = new QWidget;
        body->setObjectName(QStringLiteral("homeBody"));
        auto *bl = new QVBoxLayout(body);
        bl->setContentsMargins(0, 4, 6, 10);
        bl->setSpacing(14);
        bl->addWidget(connectCard);
        bl->addWidget(serverList);
        bl->addStretch(1);
        scroll->setWidget(body);
        ui->pageHomeLayout->addWidget(scroll, 1);
    }
    ui->pageHomeLayout->setSpacing(0);

    // Top bar: title and the "+" menu for adding configs and subscriptions.
    {
        auto *bar = new QHBoxLayout;
        bar->setContentsMargins(6, 2, 6, 10);
        auto *scan = new QToolButton(ui->pageHome);
        scan->setObjectName(QStringLiteral("plusButton"));
        scan->setCursor(Qt::PointingHandCursor);
        scan->setToolTip(tr("Scan QR code"));
        scan->setFixedSize(30, 30);
        const auto paintScan = [scan] {
            const auto c = ShellColors::from(qApp->palette());
            scan->setIcon(Lucide::icon(QStringLiteral("scan-line"), c.text, c.accent, 18));
            scan->setIconSize(QSize(18, 18));
        };
        paintScan();
        connect(themeManager(), &ThemeManager::themeChanged, scan, paintScan);
        connect(scan, &QToolButton::clicked, ui->menu_scan_qr, &QAction::trigger);
        bar->addWidget(scan);
        bar->addStretch(1);
        auto *title = new QLabel(QStringLiteral("Throne"), ui->pageHome);
        title->setObjectName(QStringLiteral("appTitle"));
        title->setAlignment(Qt::AlignCenter);
        bar->addWidget(title);
        bar->addStretch(1);
        auto *plus = new QToolButton(ui->pageHome);
        plus->setObjectName(QStringLiteral("plusButton"));
        plus->setCursor(Qt::PointingHandCursor);
        plus->setToolTip(tr("Add"));
        plus->setFixedSize(30, 30);
        const auto paintPlus = [plus] {
            plus->setIcon(Lucide::icon(QStringLiteral("plus"), ShellColors::from(qApp->palette()).text, ShellColors::from(qApp->palette()).accent, 18));
            plus->setIconSize(QSize(18, 18));
        };
        paintPlus();
        connect(themeManager(), &ThemeManager::themeChanged, plus, paintPlus);
        connect(plus, &QToolButton::clicked, this, [this, plus] {
            QMenu menu(this);
            const QColor fg = palette().color(QPalette::WindowText);
            const auto add = [&](const QString &icon, const QString &text, QAction *action) {
                auto *entry = menu.addAction(Lucide::icon(icon, fg, fg, 16), text);
                entry->setEnabled(action->isEnabled());
                connect(entry, &QAction::triggered, action, &QAction::trigger);
            };
            add(QStringLiteral("clipboard-paste"), tr("Paste from clipboard"), ui->menu_add_from_clipboard);
            add(QStringLiteral("keyboard"), tr("Enter manually"), ui->menu_add_from_input);
            add(QStringLiteral("file-up"), tr("Import from file"), ui->actionAdd_profile_from_File);
            add(QStringLiteral("scan-line"), tr("Scan QR code"), ui->menu_scan_qr);
            menu.addSeparator();
            add(QStringLiteral("rss"), tr("Add subscription"), ui->menu_add_subscription);
            add(QStringLiteral("folders"), tr("New group"), ui->actionAdd_New_Group);
            menu.exec(plus->mapToGlobal(QPoint(plus->width() - menu.sizeHint().width(), plus->height() + 4)));
        });
        bar->addWidget(plus);
        // The title bar belongs to the window chrome (it sits above every page), not to the Home page.
        auto *header = new QWidget(ui->contentPane);
        header->setObjectName(QStringLiteral("headerBar"));
        header->setLayout(bar);
        bar->setContentsMargins(10, 6, 6, 6);
        setupFramelessChrome(bar);
        if (m_frameless) header->installEventFilter(new DragFilter(this));
        ui->verticalLayout_3->insertWidget(1, header);
        ui->verticalLayout_3->setContentsMargins(0, 0, 0, 0);
        ui->verticalLayout_3->setSpacing(0);
    }

    connect(connectCard, &ConnectCard::routingClicked, this, [this] {
        QMenu menu(this);
        const QColor fg = palette().color(QPalette::WindowText);
        const int current = Configs::ActiveRouteId();
        for (const auto &route : Configs::dataManager->routesRepo->GetAllRouteProfiles()) {
            auto *entry = menu.addAction(route->id == current ? Lucide::icon(QStringLiteral("check"), fg, fg, 16) : QIcon(), route->name);
            connect(entry, &QAction::triggered, this, [this, id = route->id] {
                connection()->chooseRoute(id);
                updateConnectCard();
            });
        }
        if (menu.isEmpty()) menu.addAction(tr("No routing profiles"))->setEnabled(false);
        auto *row = connectCard->routingRow();
        menu.exec(row->mapToGlobal(QPoint(row->width() - menu.sizeHint().width() - 8, row->height())));
    });

    // Running state, inbound address and traffic live in the sidebar now.
    {
        auto *box = new QFrame(ui->sidebar);
        box->setObjectName(QStringLiteral("sidebarStatus"));
        auto *sl = new QVBoxLayout(box);
        sl->setContentsMargins(10, 8, 10, 8);
        sl->setSpacing(2);
        for (QLabel *l : {static_cast<QLabel *>(ui->label_running), ui->label_inbound, ui->label_speed}) {
            l->setParent(box);
            l->setWordWrap(l != static_cast<QLabel *>(ui->label_running));
            l->setObjectName(l->objectName());
            sl->addWidget(l);
        }
        // What the app is busy with (tests, downloads, scans) with its progress; hidden while idle.
        auto *activity = new QLabel(box);
        activity->setObjectName(QStringLiteral("sidebarActivity"));
        activity->setWordWrap(true);
        activity->setTextFormat(Qt::RichText);
        activity->setOpenExternalLinks(false);
        activity->hide();
        connect(activity, &QLabel::linkActivated, this, [this](const QString &link) { emit ui->data_view->anchorClicked(QUrl(link)); });
        sl->addSpacing(4);
        sl->addWidget(activity);
        // The latest test failure (e.g. a timeout); clears itself.
        auto *testError = new QLabel(box);
        testError->setObjectName(QStringLiteral("sidebarTestError"));
        testError->setWordWrap(true);
        testError->setTextFormat(Qt::RichText);
        testError->setStyleSheet(QStringLiteral("color:#FF453A;font-size:11px;"));
        testError->hide();
        sl->addWidget(testError);
        // Where the last tested config really exits: IP and country.
        auto *exitInfo = new QLabel(box);
        exitInfo->setObjectName(QStringLiteral("sidebarExitInfo"));
        exitInfo->setWordWrap(true);
        exitInfo->setTextFormat(Qt::PlainText);
        exitInfo->setStyleSheet(QStringLiteral("color:#30D158;font-size:11px;"));
        exitInfo->hide();
        sl->addWidget(exitInfo);
        ui->label_running->setProperty("statusRole", "title");
        ui->sidebarLayout->addWidget(box);
        ui->horizontalLayout->setContentsMargins(0, 0, 0, 0);
    }
    // Settings pages need room: the old 800x600 floor clips the wider dialogs.
    // Small floor so the window fits phones-sized and landscape screens; below ~720px the sidebar folds to icons.
    setMinimumSize(360, 480);
    resize(qMax(width(), 1040), qMax(height(), 720));
    ui->sidebar->setFixedWidth(200);
    connect(connectCard->startSwitch(), &QAbstractButton::clicked, ui->toolButton_startstop, &QAbstractButton::click);
    connect(connectCard->proxySwitch(), &QAbstractButton::clicked, ui->checkBox_SystemProxy, &QAbstractButton::click);
    connect(connectCard->tunSwitch(), &QAbstractButton::clicked, ui->checkBox_VPN, &QAbstractButton::click);
    connect(ui->checkBox_SystemProxy, &QCheckBox::toggled, connectCard->proxySwitch(), [this](bool on) { connectCard->proxySwitch()->setOn(on); });
    connect(ui->checkBox_VPN, &QCheckBox::toggled, connectCard->tunSwitch(), [this](bool on) { connectCard->tunSwitch()->setOn(on); });
    connectCard->proxySwitch()->setOn(ui->checkBox_SystemProxy->isChecked(), false);
    connectCard->tunSwitch()->setOn(ui->checkBox_VPN->isChecked(), false);

    // Same dialog as Integration settings, opened on its Shortcuts tab.
    auto *shortcutsAction = new QAction(tr("Keyboard shortcuts"), this);
    shortcutsAction->setObjectName(QStringLiteral("menu_keyboard_shortcuts"));
    connect(shortcutsAction, &QAction::triggered, this, [this] {
        on_menu_integration_settings_triggered();
        if (auto *d = qobject_cast<QDialog *>(dialogScroll->widget())) {
            if (auto *tabs = d->findChild<QTabWidget *>(QStringLiteral("tabWidget"))) {
                for (int i = 0; i < tabs->count(); i++)
                    if (tabs->tabText(i) == tr("Shortcuts") || tabs->tabText(i) == QStringLiteral("Shortcuts")) tabs->setCurrentIndex(i);
            }
        }
    });

    // Settings: every entry of the old toolbar menus, as rows.
    auto *settingsPage = new SettingsPage(
        {
            {tr("Appearance"), {}, true},
            {tr("General"), {ui->menu_basic_settings, ui->menu_vpn_settings, ui->menu_preset_settings, ui->menu_integration_settings, shortcutsAction, ui->menu_otp_manager}},
            {tr("Network"), {ui->actionAllow_LAN, ui->actionRemember_last_proxy, ui->actionStart_with_system, ui->actionRestart_Proxy}},
            {tr("Tools"), {ui->actionAuto_Selector, ui->menu_open_dashboard, ui->actionTraffic_Stats, ui->actionRule_Tester, ui->actionUpdate_Rule_Sets, ui->menu_open_config_folder}},
            {tr("About"), {ui->actionCheck_For_Update, ui->actionAbout, ui->actionHide_window, ui->actionRestart_Program, ui->menu_exit}},
        },
        ui->pages);
    pageSettings = settingsPage;
    settingsPage->setCurrentTheme(Configs::dataManager->settingsRepo->theme);
    connect(settingsPage, &SettingsPage::themePicked, this, [](const QString &theme) {
        themeManager()->ApplyTheme(theme);
        Configs::dataManager->settingsRepo->theme = theme;
        Configs::dataManager->settingsRepo->Save();
    });
    ui->pages->addWidget(pageSettings);
    setupRoutingPage();
    setupSubscriptionsPage();
    ui->rootLayout->setContentsMargins(4, 0, 0, 0);
    ui->rootLayout->setSpacing(0);

    // Host page for dialogs.
    pageDialog = new QWidget(ui->pages);
    auto *v = new QVBoxLayout(pageDialog);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(6);
    auto *bar = new QHBoxLayout;
    auto *back = new QPushButton(tr("Back"), pageDialog);
    back->setObjectName(QStringLiteral("backButton"));
    back->setCursor(Qt::PointingHandCursor);
    back->setIcon(Lucide::icon(QStringLiteral("arrow-left"), palette().color(QPalette::Link), palette().color(QPalette::Link), 16));
    dialogTitle = new QLabel(pageDialog);
    dialogTitle->setObjectName(QStringLiteral("pageTitle"));
    dialogTitle->setAlignment(Qt::AlignCenter);
    dialogApply = new QPushButton(tr("Apply"), pageDialog);
    dialogApply->setObjectName(QStringLiteral("applyButton"));
    dialogApply->setCursor(Qt::PointingHandCursor);
    dialogApply->setDefault(false);
    dialogApply->setAutoDefault(false);
    back->setMinimumWidth(84);
    dialogApply->setMinimumWidth(84);
    {
        auto sp = dialogApply->sizePolicy();
        sp.setRetainSizeWhenHidden(true);
        dialogApply->setSizePolicy(sp);
    }
    dialogApply->hide();
    bar->addWidget(back);
    bar->addWidget(dialogTitle, 1);
    bar->addWidget(dialogApply);
    v->addLayout(bar);
    dialogScroll = new QScrollArea(pageDialog);
    dialogScroll->setWidgetResizable(true);
    dialogScroll->setFrameShape(QFrame::NoFrame);
    v->addWidget(dialogScroll, 1);
    ui->pages->addWidget(pageDialog);
    connect(back, &QPushButton::clicked, this, [this] {
        if (auto *d = qobject_cast<QDialog *>(dialogScroll->widget())) d->reject();
        else syncSidebar();
    });

    // Leaving the dialog page any other way than Back (a sidebar click) closes the dialog, or it would keep the
    // one-settings-dialog slot taken and every Settings entry would stop opening.
    {
        auto last = std::make_shared<QPointer<QWidget>>(ui->pages->currentWidget());
        connect(ui->pages, &QStackedWidget::currentChanged, this, [this, last] {
            QWidget *now = ui->pages->currentWidget();
            if (last->data() == pageDialog && now != pageDialog) {
                if (auto *d = qobject_cast<QDialog *>(dialogScroll->widget())) d->reject();
            }
            *last = now;
        });
    }

    // Sidebar: Lucide line icons, muted until the page is active; recoloured when the theme changes.
    struct Entry { QPushButton *button; const char *icon; QString text; };
    const QList<Entry> entries = {
        {ui->sideBtn_home, "house", tr("Home")},
        {ui->sideBtn_config, "route", tr("Routing")},
        {ui->sideBtn_data, "rss", tr("Subscriptions")},
        {ui->sideBtn_logs, "scroll-text", tr("Logs")},
        {sideBtnConnections, "activity", tr("Connections")},
        {ui->sideBtn_settings, "settings", tr("Settings")},
    };
    const auto paintIcons = [entries] {
        const auto sc = ShellColors::from(qApp->palette());
        for (const auto &e : entries) {
            e.button->setIcon(Lucide::icon(QString::fromLatin1(e.icon), sc.muted, sc.accent, 16));
            e.button->setIconSize(QSize(16, 16));
        }
    };
    for (const auto &e : entries) e.button->setText(e.text);
    paintIcons();
    connect(themeManager(), &ThemeManager::themeChanged, this, paintIcons);
    // Data and Logs were the same page: one entry is enough.
    // A little air between the sidebar and every page, as in Shadowrocket.
    for (int i = 0; i < ui->pages->count(); ++i) {
        if (auto *l = ui->pages->widget(i)->layout()) {
            const auto m = l->contentsMargins();
            l->setContentsMargins(m.left() + 10, m.top() + 10, m.right() + 8, m.bottom() + 6);
        }
    }
    updateConnectCard();
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    applyCompactSidebar();
}

// Narrow window: the sidebar keeps only its icons, like a phone's tab bar.
void MainWindow::applyCompactSidebar() {
    if (!m_grips.isEmpty()) {
        const int t = 6, w = width(), h = height();
        const bool max = isMaximized();
        const QList<QRect> rects = {{0, t, t, h - 2 * t}, {w - t, t, t, h - 2 * t}, {t, 0, w - 2 * t, t}, {t, h - t, w - 2 * t, t},
                                    {0, 0, t, t}, {w - t, 0, t, t}, {0, h - t, t, t}, {w - t, h - t, t, t}};
        for (int i = 0; i < m_grips.size(); ++i) {
            m_grips[i]->setGeometry(rects[i]);
            m_grips[i]->setVisible(!max);
            m_grips[i]->raise();
        }
    }
    const bool compact = width() < 720;
    if (compact == m_compactSidebar && ui->sidebar->width() != 0) return;
    m_compactSidebar = compact;
    for (auto *b : {ui->sideBtn_home, ui->sideBtn_config, ui->sideBtn_data, ui->sideBtn_logs, sideBtnConnections, ui->sideBtn_settings}) {
        if (b->property("fullText").isNull()) b->setProperty("fullText", b->text());
        b->setToolTip(b->property("fullText").toString());
        b->setText(compact ? QString() : b->property("fullText").toString());
        b->setStyleSheet(compact ? QStringLiteral("padding:8px 0px;text-align:center;") : QString());
    }
    ui->sidebar->setFixedWidth(compact ? 52 : 200);
    if (auto *box = ui->sidebar->findChild<QFrame *>(QStringLiteral("sidebarStatus"))) box->setVisible(!compact);
}

void MainWindow::syncSidebar() {
    QWidget *page = ui->pages->currentWidget();
    if (page == ui->pageHome) ui->sideBtn_home->setChecked(true);
    else if (page == pageSettings) ui->sideBtn_settings->setChecked(true);
    else if (page == pageRouting) ui->sideBtn_config->setChecked(true);
    else if (page == pageSubscriptions) ui->sideBtn_data->setChecked(true);
    else if (page == pageConnections && sideBtnConnections) sideBtnConnections->setChecked(true);
    else if (page == ui->pageLogs) {
        ui->sideBtn_logs->setChecked(true);
    }
}

namespace {
    // Keeps the header's Apply button enabled exactly when the dialog's own accept button is.
    class EnableMirror : public QObject {
    public:
        EnableMirror(QAbstractButton *source, QAbstractButton *mirror) : QObject(source), m_mirror(mirror) {
            source->installEventFilter(this);
            mirror->setEnabled(source->isEnabled());
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (event->type() == QEvent::EnabledChange && m_mirror) m_mirror->setEnabled(static_cast<QWidget *>(watched)->isEnabled());
            return false;
        }

    private:
        QPointer<QAbstractButton> m_mirror;
    };
}

// The dialog's OK/Cancel row is replaced by the header: Back cancels, Apply saves. Apply on an existing item
// keeps the dialog open; on a new item it is the one save, so it returns like OK always did.
void MainWindow::attachApplyButton(QDialog *dialog) {
    disconnect(dialogApplyConn);
    dialogApply->hide();
    QAbstractButton *accept = nullptr;
    for (auto *box : dialog->findChildren<QDialogButtonBox *>()) {
        for (auto *b : box->buttons()) {
            const auto role = box->buttonRole(b);
            if (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::ApplyRole) {
                if (accept == nullptr) accept = b;
                b->hide();
            } else if (role == QDialogButtonBox::RejectRole) {
                b->hide();
            }
        }
        bool anyLeft = false;
        for (auto *b : box->buttons()) anyLeft = anyLeft || !b->isHidden();
        if (!anyLeft) box->hide();
    }
    if (accept == nullptr) return;
    new EnableMirror(accept, dialogApply);
    dialogApply->show();
    dialogApplyConn = connect(dialogApply, &QPushButton::clicked, dialog, [this, dialog, accept] {
        const bool stay = !dialog->property("throneCreates").toBool();
        const bool wasUsing = dialog_is_using;
        dialogStayAfterAccept = stay;
        accept->click();
        dialogStayAfterAccept = false;
        if (stay && dialog->result() == QDialog::Accepted && dialogStayPending) {
            dialogStayPending = false;
            if (wasUsing) setDialogInUse(true);
        }
    });
}

void MainWindow::embedDialog(QDialog *dialog) {
    if (pageDialog == nullptr) {
        dialog->show();
        return;
    }
    dialog->setWindowFlags(Qt::Widget);
    dialog->setWindowModality(Qt::NonModal);
    dialog->setSizeGripEnabled(false);
    dialogTitle->setText(dialog->windowTitle());
    connect(dialog, &QWidget::windowTitleChanged, dialogTitle, &QLabel::setText);

    if (ui->pages->currentWidget() != pageDialog) pageBeforeDialog = ui->pages->currentWidget();
    // Never scroll sideways: the dialog takes the page's width and its content squeezes to fit.
    dialogScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    if (auto *l = dialog->layout()) l->setSizeConstraint(QLayout::SetNoConstraint);
    dialog->setMinimumWidth(0);
    dialog->setSizePolicy(QSizePolicy::Ignored, dialog->sizePolicy().verticalPolicy());
    dialogScroll->setWidget(dialog);
    attachApplyButton(dialog);
    ui->pages->setCurrentWidget(pageDialog);
    dialog->show();

    connect(dialog, &QDialog::finished, this, [this, dialog] {
        // Apply on an existing item: the callers' handlers already ran (and queued the dialog's deletion); keep it.
        if (dialogStayAfterAccept) {
            // Saving reshapes a routing profile (empty rules are dropped), so its editor is opened afresh on the saved one.
            if (const auto route = dialog->property("throneReloadRoute"); route.isValid()) {
                QTimer::singleShot(0, this, [this, id = route.toInt()] { openRouteProfileEditor(id); });
                return;
            }
            QCoreApplication::removePostedEvents(dialog, QEvent::DeferredDelete);
            dialog->show();
            dialogStayPending = true;
            return;
        }
        // Leaving through the sidebar already moved on; do not drag the user back.
        if (ui->pages->currentWidget() != pageDialog) return;
        ui->pages->setCurrentWidget(pageBeforeDialog != nullptr ? pageBeforeDialog : ui->pageHome);
        syncSidebar();
    });
}

int MainWindow::execEmbedded(QDialog *dialog) {
    QEventLoop loop;
    int result = QDialog::Rejected;
    connect(dialog, &QDialog::finished, &loop, [&](int r) {
        result = r;
        loop.quit();
    });
    dialog->setProperty("throneCreates", true);
    embedDialog(dialog);
    loop.exec();
    return result;
}

void MainWindow::updateConnectCard() {
    if (connectCard == nullptr) return;
    const auto running = runningSnapshot();
    const auto state = connection()->connectionState();
    const bool connecting = state == ConnectionState::Connecting;
    const bool disconnecting = state == ConnectionState::Stopping;
    const auto &settings = Configs::dataManager->settingsRepo;

    QString title;
    QString subtitle;
    if (connecting) title = tr("Connecting…");
    else if (disconnecting) title = tr("Disconnecting…");
    else if (running != nullptr) title = running->outbound != nullptr ? running->outbound->DisplayName() : running->name;
    else title = tr("Not Connected");

    if (running != nullptr && !connecting && !disconnecting) {
        subtitle = settings->spmode_vpn ? tr("Tun mode") : settings->spmode_system_proxy ? tr("System proxy") : tr("Local proxy only");
    }
    {
        auto name = Configs::dataManager->routesRepo->GetRouteProfileName(Configs::ActiveRouteId());
        if (!name) name = Configs::dataManager->routesRepo->GetRouteProfileName(settings->current_route_id);
        connectCard->setRoutingName(name ? *name : QString());
    }
    connectCard->setConnection(running != nullptr || connecting, connecting || disconnecting, title, subtitle);
}
