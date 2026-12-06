#pragma once

#include <QAction>
#include <QEvent>
#include <QMenu>
#include <QMouseEvent>

// Installed on a QMenu: clicking a checkable action toggles it without closing the menu.
class MenuStayOpenFilter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() != QEvent::MouseButtonRelease) return false;
        auto *menu = qobject_cast<QMenu *>(watched);
        if (menu == nullptr) return false;
        QAction *action = menu->actionAt(static_cast<QMouseEvent *>(event)->position().toPoint());
        if (action == nullptr || !action->isCheckable() || !action->isEnabled()) return false;
        action->trigger();
        return true;
    }
};
