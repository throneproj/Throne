#include "include/ui/utils/Accessibility.hpp"

#include <QAbstractButton>
#include <QAccessible>
#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QWidget>

namespace Accessibility {
    namespace {
        QMenu *menuOf(QAbstractButton *button) {
            if (auto *tb = qobject_cast<QToolButton *>(button)) return tb->menu();
            if (auto *pb = qobject_cast<QPushButton *>(button)) return pb->menu();
            return nullptr;
        }

        void showButtonMenu(QAbstractButton *button) {
            if (auto *tb = qobject_cast<QToolButton *>(button)) {
                tb->showMenu();
            } else if (auto *pb = qobject_cast<QPushButton *>(button)) {
                pb->showMenu();
            }
        }

        void focusFirstEnabledAction(QMenu *menu, bool reannounce) {
            if (!menu) return;
            QAction *current = menu->activeAction();
            if (current && current->isVisible() && current->isEnabled() && !current->isSeparator()) {
                if (reannounce) {
                    // Toggling through nullptr ensures AT-SPI emits a fresh MenuItem focus event after the popup shows.
                    menu->setActiveAction(nullptr);
                    menu->setActiveAction(current);
                }
                return;
            }
            for (QAction *action : menu->actions()) {
                if (action->isVisible() && action->isEnabled() && !action->isSeparator()) {
                    menu->setActiveAction(action);
                    break;
                }
            }
        }

        void scheduleKeyboardPopupFocus(QMenu *menu, Qt::FocusReason reason) {
            if (!menu) return;
            QPointer<QMenu> guard(menu);
            QTimer::singleShot(0, menu, [guard, reason] {
                if (guard && guard->isVisible()) {
                    guard->setFocus(reason);
                    focusFirstEnabledAction(guard, true);
                }
            });
        }

        void openMenuWithKeyboardFocus(QAbstractButton *button) {
            QMenu *menu = menuOf(button);
            if (!button || !button->isEnabled() || !menu || menu->isVisible()) return;
            scheduleKeyboardPopupFocus(menu, Qt::PopupFocusReason);
            showButtonMenu(button);
        }

        bool isMenuOpenKey(const QKeyEvent *key) {
            if (!key) return false;
            const auto k = key->key();
            if (key->modifiers() == Qt::AltModifier && k == Qt::Key_Down) return true;
            if (key->modifiers() != Qt::NoModifier && key->modifiers() != Qt::KeypadModifier) return false;
            return k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space || k == Qt::Key_Down;
        }

        class MenuButtonAccessibilityFilter final : public QObject {
        public:
            explicit MenuButtonAccessibilityFilter(QAbstractButton *button)
                : QObject(button), m_button(button) {}

        protected:
            bool eventFilter(QObject *watched, QEvent *event) override {
                if (watched != m_button || !m_button || !menuOf(m_button)) return false;
                if (event->type() == QEvent::ShortcutOverride) {
                    if (isMenuOpenKey(static_cast<QKeyEvent *>(event))) {
                        event->accept();
                        return true;
                    }
                } else if (event->type() == QEvent::KeyPress) {
                    if (isMenuOpenKey(static_cast<QKeyEvent *>(event))) {
                        openMenuWithKeyboardFocus(m_button);
                        return true;
                    }
                }
                return false;
            }

        private:
            QPointer<QAbstractButton> m_button;
        };

        class MenuBarAccessibilityFilter final : public QObject {
        public:
            explicit MenuBarAccessibilityFilter(QMenuBar *menuBar)
                : QObject(menuBar), m_menuBar(menuBar) {}

        protected:
            bool eventFilter(QObject *watched, QEvent *event) override {
                if (watched != m_menuBar || !m_menuBar || event->type() != QEvent::KeyPress) {
                    return false;
                }
                const auto *key = static_cast<QKeyEvent *>(event);
                QAction *activeAct = m_menuBar->activeAction();
                QMenu *activeSub = activeAct ? activeAct->menu() : nullptr;
                if (!activeSub) return false;

                const Qt::KeyboardModifiers mods = key->modifiers() & ~Qt::KeypadModifier;
                if (mods != Qt::NoModifier) return false;

                if (activeSub->isVisible()) {
                    if (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) {
                        activeSub->setFocus(Qt::MenuBarFocusReason);
                        QCoreApplication::sendEvent(activeSub, event);
                        return true;
                    }
                } else if (key->key() == Qt::Key_Up) {
                    // QMenuBar ignores Up when no dropdown is open; map to Down so either arrow enters the active menu.
                    QKeyEvent downEvent(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                    QCoreApplication::sendEvent(m_menuBar, &downEvent);
                    return true;
                }
                return false;
            }

        private:
            QPointer<QMenuBar> m_menuBar;
        };

        void installMenuButtonCommon(QAbstractButton *button, const QString &name, const QString &description) {
            if (!button) return;
            if (button->focusPolicy() == Qt::NoFocus) {
                button->setFocusPolicy(Qt::StrongFocus);
            }
            const QString resolvedName = !name.isEmpty() ? name : button->text();
            SetWidgetInfo(button, resolvedName, description);
            if (!button->property("_throneMenuA11yInstalled").toBool()) {
                button->setProperty("_throneMenuA11yInstalled", true);
                button->installEventFilter(new MenuButtonAccessibilityFilter(button));
            }
        }
    } // namespace

    void SetWidgetInfo(QWidget *widget, const QString &name, const QString &description) {
        if (!widget) return;
        if (!name.isEmpty()) widget->setAccessibleName(name);
        if (!description.isEmpty()) widget->setAccessibleDescription(description);
    }

    void FocusFirstEnabledAction(QMenu *menu) {
        focusFirstEnabledAction(menu, false);
    }

    void SyncMirroredMenu(QMenu *source, QMenu *mirror) {
        if (!source || !mirror || mirror->property("_throneSyncing").toBool()) return;
        mirror->setProperty("_throneSyncing", true);
        emit source->aboutToShow();
        mirror->clear();

        auto *filterTarget = mirror->property("_throneEventFilterTarget").value<QObject *>();
        for (QAction *action : source->actions()) {
            if (action->isSeparator()) {
                QAction *sep = mirror->addSeparator();
                sep->setVisible(action->isVisible());
                continue;
            }
            if (QMenu *subSource = action->menu()) {
                QMenu *subMirror = CreateMirroredMenu(subSource, mirror);
                if (subSource->property("_throneRoutingMenu").toBool()) {
                    subMirror->setProperty("_throneRoutingMenu", true);
                }
                if (filterTarget) {
                    subMirror->setProperty("_throneEventFilterTarget", QVariant::fromValue(filterTarget));
                    subMirror->installEventFilter(filterTarget);
                }
                subMirror->menuAction()->setVisible(action->isVisible());
                subMirror->menuAction()->setEnabled(action->isEnabled());
                if (!action->icon().isNull()) subMirror->setIcon(action->icon());
                mirror->addMenu(subMirror);
                continue;
            }
            mirror->addAction(action);
        }
        mirror->setProperty("_throneSyncing", false);
    }

    QMenu *CreateMirroredMenu(QMenu *source, QWidget *parent) {
        if (!source) return nullptr;
        auto *mirror = new QMenu(source->title(), parent);
        QString accName = source->accessibleName();
        if (accName.isEmpty()) {
            accName = source->title();
            accName.remove(QLatin1Char('&'));
        }
        SetWidgetInfo(mirror, accName, source->accessibleDescription());
        if (source->property("_throneRoutingMenu").toBool()) {
            mirror->setProperty("_throneRoutingMenu", true);
        }

        QPointer<QMenu> srcGuard(source);
        QPointer<QMenu> mirrorGuard(mirror);
        QObject::connect(mirror, &QMenu::aboutToShow, mirror, [srcGuard, mirrorGuard] {
            if (!srcGuard || !mirrorGuard) return;
            SyncMirroredMenu(srcGuard, mirrorGuard);
            if (QGuiApplication::mouseButtons() == Qt::NoButton) {
                scheduleKeyboardPopupFocus(mirrorGuard, Qt::PopupFocusReason);
            }
        });
        QObject::connect(mirror, &QMenu::aboutToHide, mirror, [srcGuard] {
            if (srcGuard) emit srcGuard->aboutToHide();
        });
        return mirror;
    }

    void MakeMenuBarAccessible(QMenuBar *menuBar) {
        if (!menuBar) return;
#ifndef Q_OS_MACOS
        menuBar->setNativeMenuBar(false);
#endif
        if (!menuBar->property("_throneMenuBarA11yInstalled").toBool()) {
            menuBar->setProperty("_throneMenuBarA11yInstalled", true);
            menuBar->installEventFilter(new MenuBarAccessibilityFilter(menuBar));
        }
        for (QAction *action : menuBar->actions()) {
            QMenu *sub = action ? action->menu() : nullptr;
            if (!sub || sub->property("_throneMenuBarSubWired").toBool()) continue;
            sub->setProperty("_throneMenuBarSubWired", true);
            QObject::connect(sub, &QMenu::aboutToShow, sub, [sub] {
                if (QGuiApplication::mouseButtons() == Qt::NoButton) {
                    scheduleKeyboardPopupFocus(sub, Qt::MenuBarFocusReason);
                }
            });
        }
    }

    QAction *ExecAccessibleMenu(QMenu *menu, const QPoint &globalPos) {
        if (!menu) return nullptr;
        scheduleKeyboardPopupFocus(menu, Qt::PopupFocusReason);
        return menu->exec(globalPos);
    }

    void MakeMenuButtonAccessible(QToolButton *button, const QString &name, const QString &description) {
        if (!button) return;
        installMenuButtonCommon(button, name, description);
        // AT-SPI2 "Press" invokes animateClick() -> clicked(), which does not trigger QToolButton::InstantPopup menus in Qt6.
        if (!button->property("_throneMenuClickWired").toBool()) {
            button->setProperty("_throneMenuClickWired", true);
            QObject::connect(button, &QAbstractButton::clicked, button, [button] {
                if (button->popupMode() == QToolButton::InstantPopup && button->menu()) {
                    openMenuWithKeyboardFocus(button);
                }
            });
        }
    }

    void MakeMenuButtonAccessible(QPushButton *button, const QString &name, const QString &description) {
        if (!button) return;
        installMenuButtonCommon(button, name, description);
        if (QMenu *menu = button->menu(); menu && !menu->property("_thronePushMenuFocusWired").toBool()) {
            menu->setProperty("_thronePushMenuFocusWired", true);
            QObject::connect(menu, &QMenu::aboutToShow, menu, [menu] {
                scheduleKeyboardPopupFocus(menu, Qt::PopupFocusReason);
            });
        }
    }

    void AnnounceCurrentRow(QWidget *view, int row) {
        if (!view || row < 0 || !QAccessible::isActive()) return;
        QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(view);
        if (!iface || row >= iface->childCount()) return;
        if (QAccessibleInterface *child = iface->child(row)) {
            QAccessibleEvent focusEvent(child, QAccessible::Focus);
            QAccessible::updateAccessibility(&focusEvent);
        }
    }
} // namespace Accessibility
