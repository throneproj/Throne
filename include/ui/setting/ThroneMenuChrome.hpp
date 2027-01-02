#pragma once

#include "include/ui/setting/ThroneLook.hpp"

#include <QHash>
#include <QList>
#include <QMargins>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <Qt>

class QEvent;
class QMenu;
class QObject;
class QPainter;
class QStyleOptionToolButton;
class QToolButton;
class QWidget;

// Manages Throne's rounded translucent menu chrome, toolbar/submenu joins, and
// popup placement for all QMenus through ThroneStyle::polish/unpolish.
class ThroneMenuChrome {
public:
    static constexpr int kItemInset = 5;
    static constexpr int kSubmenuInset = 2;

    explicit ThroneMenuChrome(QObject *owner);

    void polish(QWidget *widget);
    void unpolish(QWidget *widget);
    bool filterEvent(QObject *watched, QEvent *event);

    void trackToolButton(const QStyleOptionToolButton *option, const QWidget *widget);

    bool isStyledMenu(const QWidget *widget) const;
    bool isSubmenu(const QWidget *widget) const;
    Qt::Edges joinedEdges(const QMenu *menu) const;
    Qt::Edges buttonJoin(const QToolButton *button) const;
    void drawPanel(const QMenu *menu, QPainter *p, const ThroneLook &look) const;

private:
    struct MenuState {
        Qt::WindowFlags origFlags;
        QMargins origMargins;
        bool origTranslucent = false;
        bool origNoSystemBg = false;
        bool submenuMargins = false;
        bool positioned = false;
        bool adjusting = false;
        QPoint targetPos;
        QPointer<QToolButton> anchor;
        QPointer<QMenu> openChild;
        QMetaObject::Connection aboutToShowConn;
        QMetaObject::Connection destroyedConn;
    };

    void syncMargins(QMenu *menu, MenuState &state);
    void positionMenu(QMenu *menu, MenuState &state);
    void repositionOnShow(QMenu *menu, MenuState &state);
    void updateOpener(const QMenu *menu, const MenuState &state) const;
    QMenu *activeParentMenu(const QMenu *menu) const;
    QMenu *parentMenuOf(const QMenu *menu) const;
    QToolButton *sunkenToolButtonFor(const QMenu *menu) const;

    QObject *m_owner = nullptr;
    bool m_composited = true;
    QHash<const QMenu *, MenuState> m_menus;
    QList<QPointer<QToolButton>> m_sunkenButtons;
};
