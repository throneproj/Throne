#include "include/ui/mainwindow.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>
#include <functional>

#include "include/database/RoutesRepo.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/services/RouteService.h"
#include "include/global/Configs.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"
#include "include/ui/widget/SettingsPage.h"

// The Routing page: pick the active routing profile, add, copy, share or remove profiles, and reach the
// advanced pieces (DNS, WARP, rule editor) without a maze of tabs. Rule editing itself still uses the
// full rule editor, embedded in the window.

void MainWindow::setupRoutingPage() {
    pageRouting = SettingsPage::newScrollPage(ui->pages, routingBody);
    // Rebuilt every time the page is shown: profiles change from the editor, the API and the connect card.
    connect(ui->pages, &QStackedWidget::currentChanged, this, [this] {
        if (ui->pages->currentWidget() == pageRouting) rebuildRoutingPage();
    });
}

void MainWindow::rebuildRoutingPage() {
    if (routingBody == nullptr) return;
    SettingsPage::clearPage(routingBody);
    auto *body = routingBody->parentWidget();
    const auto &repo = Configs::dataManager->routesRepo;
    const int activeId = Configs::ActiveRouteId();
    const auto sc = ShellColors::from(qApp->palette());

    // Header: title, what this is, and how to add a profile.
    auto *top = new QHBoxLayout;
    auto *titleCol = new QVBoxLayout;
    auto *title = new QLabel(tr("Routing"), body);
    title->setObjectName(QStringLiteral("pageTitle"));
    auto *hint = new QLabel(tr("A routing profile decides which traffic goes through the proxy, which goes direct and which is blocked."), body);
    hint->setObjectName(QStringLiteral("cardSubtitle"));
    hint->setWordWrap(true);
    titleCol->addWidget(title);
    titleCol->addWidget(hint);
    top->addLayout(titleCol, 1);

    auto *newBtn = new QPushButton(tr("New"), body);
    newBtn->setIcon(Lucide::icon(QStringLiteral("plus"), sc.text, sc.text, 16));
    newBtn->setCursor(Qt::PointingHandCursor);
    connect(newBtn, &QPushButton::clicked, this, [this, newBtn] {
        QMenu menu(this);
        const QColor fg = palette().color(QPalette::WindowText);
        menu.addAction(Lucide::icon(QStringLiteral("sliders-horizontal"), fg, fg, 16), tr("Rule list"));
        auto *raw = menu.addAction(Lucide::icon(QStringLiteral("file-code"), fg, fg, 16), tr("Raw JSON"));
        auto *remote = menu.addAction(Lucide::icon(QStringLiteral("cloud-download"), fg, fg, 16), tr("From URL (remote)"));
        menu.addSeparator();
        auto *import = menu.addAction(Lucide::icon(QStringLiteral("clipboard-paste"), fg, fg, 16), tr("Import from clipboard"));
        auto *chosen = menu.exec(newBtn->mapToGlobal(QPoint(newBtn->width() - menu.sizeHint().width(), newBtn->height() + 4)));
        if (chosen == nullptr) return;
        if (chosen == import) {
            const QString clip = QApplication::clipboard()->text().trimmed();
            QString fatal, warnings;
            bool wasOld = false;
            int newEndpoints = 0;
            auto profile = Configs::RouteProfile::FromShareInput(clip, &fatal, &warnings, &wasOld, false, &newEndpoints);
            if (!profile) {
                QMessageBox::warning(this, tr("Import"), tr("The clipboard does not hold a routing profile.") + (fatal.isEmpty() ? QString() : "\n" + fatal));
                return;
            }
            if (QMessageBox::question(this, tr("Import"), tr("Import routing profile \"%1\"?").arg(profile->name)) != QMessageBox::Yes) return;
            if (newEndpoints > 0) profile = Configs::RouteProfile::FromShareInput(clip, &fatal, &warnings, &wasOld);
            if (profile == nullptr) return;
            if (const auto error = Engine::RouteService::Add(profile)) MW_show_log(error->message);
            rebuildRoutingPage();
            return;
        }
        openNewRouteProfileEditor(chosen == raw ? 1 : chosen == remote ? 2 : 0);
    });
    top->addWidget(newBtn, 0, Qt::AlignTop);
    routingBody->addLayout(top);
    routingBody->addSpacing(6);

    // Profiles.
    routingBody->addWidget(SettingsPage::heading(tr("Profiles"), body));
    auto *card = SettingsPage::newCard(body);
    auto *cl = static_cast<QVBoxLayout *>(card->layout());
    const auto profiles = repo->GetAllRouteProfiles();
    bool first = true;
    for (const auto &route : profiles) {
        if (!first) {
            SettingsPage::addCardSeparator(cl, 50);
        }
        first = false;
        QStringList bits;
        bits << (route->isRaw ? tr("Raw JSON") : tr("%n rule(s)", nullptr, int(route->Rules.size())));
        if (route->isRemote) bits << tr("Remote");
        const int id = route->id;
        const bool active = id == activeId;
        const auto sc = ShellColors::from(qApp->palette());
        auto *row = new ListRow(Lucide::pixmap(active ? QStringLiteral("circle-check") : QStringLiteral("circle"), active ? sc.accent : sc.muted, 20),
                                route->name, bits.join(QStringLiteral("  ·  ")), 54, false, active ? tr("Active") : QString(), card);
        row->onClick = [this, id] {
            connection()->chooseRoute(id);
            updateConnectCard();
            rebuildRoutingPage();
        };
        auto *edit = row->addButton(QStringLiteral("pencil"), tr("Edit rules"));
        connect(edit, &QToolButton::clicked, this, [this, id] { openRouteProfileEditor(id); });
        auto *more = row->addButton(QStringLiteral("ellipsis"), tr("More"));
        connect(more, &QToolButton::clicked, this, [this, more, id, route] {
            QMenu menu(this);
            const QColor fg = palette().color(QPalette::WindowText);
            auto *dup = menu.addAction(Lucide::icon(QStringLiteral("copy"), fg, fg, 16), tr("Duplicate"));
            auto *share = menu.addAction(Lucide::icon(QStringLiteral("link"), fg, fg, 16), tr("Copy share link"));
            menu.addSeparator();
            auto *del = menu.addAction(Lucide::icon(QStringLiteral("trash-2"), fg, fg, 16), tr("Delete"));
            auto *chosen = menu.exec(more->mapToGlobal(QPoint(more->width() - menu.sizeHint().width(), more->height() + 2)));
            if (chosen == nullptr) return;
            if (chosen == dup) {
                auto copy = std::make_shared<Configs::RouteProfile>(*route);
                copy->name += tr(" copy");
                copy->id = -1;
                copy->source_gid = -1;
                if (const auto error = Engine::RouteService::Commit({copy}, {})) MW_show_log(error->message);
            } else if (chosen == share) {
                QString warnings;
                QApplication::clipboard()->setText(route->ToShareLink(&warnings));
            } else if (chosen == del) {
                if (Configs::dataManager->routesRepo->GetAllRouteProfileIds().size() <= 1) {
                    QMessageBox::warning(this, tr("Routing"), tr("There must be at least one routing profile."));
                    return;
                }
                if (QMessageBox::question(this, tr("Delete"), tr("Delete routing profile \"%1\"?").arg(route->name)) != QMessageBox::Yes) return;
                if (const auto error = Engine::RouteService::Delete(id)) MW_show_log(error->message);
            }
            updateConnectCard();
            rebuildRoutingPage();
        });
        cl->addWidget(row);
    }
    routingBody->addWidget(card);

    // Presets: the downloadable country profiles live in the old routing menu.
    QList<QAction *> presets;
    for (QAction *a : ui->menuRouting_Menu->actions()) {
        if (a->menu() != nullptr && a->menu()->title() == tr("Download routing profile")) presets = a->menu()->actions();
    }
    if (!presets.isEmpty()) {
        routingBody->addSpacing(8);
        routingBody->addWidget(SettingsPage::heading(tr("Download a ready-made profile"), body));
        routingBody->addWidget(SettingsPage::cardOf(presets, body));
    }

    // Options and the advanced window.
    auto *advanced = new QAction(tr("DNS, WARP and IP lists"), body);
    advanced->setObjectName(QStringLiteral("menu_routing_settings"));
    connect(advanced, &QAction::triggered, this, [this] { on_menu_routing_settings_triggered(); });
    routingBody->addSpacing(8);
    routingBody->addWidget(SettingsPage::heading(tr("Options"), body));
    routingBody->addWidget(SettingsPage::cardOf({ui->actionAdblock, ui->actionRule_Tester, ui->actionUpdate_Rule_Sets, advanced}, body));
    routingBody->addStretch(1);
}
