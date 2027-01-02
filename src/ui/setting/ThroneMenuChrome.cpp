#include "include/ui/setting/ThroneMenuChrome.hpp"

#include <QGuiApplication>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScopedValueRollback>
#include <QScreen>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QWindow>

#ifdef Q_OS_LINUX
#include <xcb/xcb.h>
#include <cstdlib>
#endif

#include <algorithm>
#include <cmath>

namespace {
    constexpr int kCorner = 12;
    constexpr int kContextCorner = 8;
    constexpr qreal kBorderAlpha = 0.18;

    bool detectCompositedPopups() {
#ifdef Q_OS_LINUX
        if (QGuiApplication::platformName() == QLatin1String("xcb")) {
            auto *x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
            xcb_connection_t *conn = x11 ? x11->connection() : nullptr;
            if (!conn) return false;
            constexpr char atomName[] = "_NET_WM_CM_S0";
            const auto atomCookie = xcb_intern_atom(conn, 1, sizeof(atomName) - 1, atomName);
            auto *atomReply = xcb_intern_atom_reply(conn, atomCookie, nullptr);
            if (!atomReply) return false;
            const xcb_atom_t atom = atomReply->atom;
            std::free(atomReply);
            if (atom == XCB_ATOM_NONE) return false;
            const auto ownerCookie = xcb_get_selection_owner(conn, atom);
            auto *ownerReply = xcb_get_selection_owner_reply(conn, ownerCookie, nullptr);
            if (!ownerReply) return false;
            const bool composited = ownerReply->owner != XCB_WINDOW_NONE;
            std::free(ownerReply);
            return composited;
        }
#endif
        return true;
    }

    const QScreen *screenFor(const QPoint &globalPos, const QWidget *fallback) {
        if (const QScreen *screen = QGuiApplication::screenAt(globalPos)) return screen;
        if (fallback) {
            if (const QScreen *screen = fallback->screen()) return screen;
        }
        return QGuiApplication::primaryScreen();
    }

    // Trace the outside of both panels once. Two separately stroked rounded
    // rectangles would leave a line and a notch between the two windows.
    QPainterPath panelOutline(const QRectF &panel, const QRectF &child, qreal anchor, int corner, int childCorner, qreal half, const QLineF &divider) {
        const auto same = [](qreal u, qreal v) { return std::abs(u - v) < 0.01; };
        const auto samePoint = [&](const QPointF &u, const QPointF &v) { return same(u.x(), v.x()) && same(u.y(), v.y()); };
        const QRectF a = panel.adjusted(half, half, -half, -half);
        const QRectF b = child.adjusted(half, half, -half, -half);
        const bool right = child.isValid() && child.center().x() > panel.center().x();
        const bool left = child.isValid() && !right;
        const QPointF shoulder(anchor - half, a.top());
        // Extend the joined edge past y = 0 by more than the corner radius so both
        // vertical edges enter y = 0 straight and no closing stroke crosses the seam.
        const qreal capTop = left ? std::min<qreal>(-2.0 * corner, b.top() - 2.0 * childCorner) : -2.0 * corner;

        struct Vertex {
            QPointF pt;
            int corner;
        };
        QList<Vertex> points;
        if (anchor > 0) {
            points << Vertex{QPointF(a.left(), capTop), corner}
                   << Vertex{QPointF(shoulder.x(), capTop), corner}
                   << Vertex{shoulder, corner};
        } else if (!left || !same(a.top(), b.top())) {
            points << Vertex{a.topLeft(), corner};
        }
        if (right) {
            if (!same(a.top(), b.top())) points << Vertex{a.topRight(), corner} << Vertex{QPointF(a.right(), b.top()), childCorner};
            points << Vertex{b.topRight(), childCorner} << Vertex{b.bottomRight(), childCorner};
            if (!same(a.bottom(), b.bottom())) points << Vertex{QPointF(a.right(), b.bottom()), childCorner} << Vertex{a.bottomRight(), corner};
        } else {
            points << Vertex{a.topRight(), corner} << Vertex{a.bottomRight(), corner};
        }
        if (left) {
            if (!same(a.bottom(), b.bottom())) points << Vertex{a.bottomLeft(), corner} << Vertex{QPointF(a.left(), b.bottom()), childCorner};
            points << Vertex{b.bottomLeft(), childCorner} << Vertex{b.topLeft(), childCorner};
            if (!same(a.top(), b.top()) || anchor > 0) points << Vertex{QPointF(a.left(), b.top()), childCorner};
        } else {
            points << Vertex{a.bottomLeft(), corner};
        }

        // Round outer corners; inner joins meet squarely at the shared window edge.
        QPainterPath path;
        for (qsizetype i = 0, n = points.size(); i < n; ++i) {
            const QPointF at = points[i].pt;
            const QPointF in = at - points[(i + n - 1) % n].pt, out = points[(i + 1) % n].pt - at;
            const bool outer = in.x() * out.y() > in.y() * out.x();
            const qreal before = in.manhattanLength(), after = out.manhattanLength();
            if (before < 0.01 || after < 0.01) continue;
            const bool joint = !outer || (!divider.isNull() && samePoint(at, divider.p2()));
            const qreal radius = joint ? 0 : std::min({points[i].corner - half, before / 2, after / 2});
            const QPointF start = at - in * (radius / before);
            const QPointF end = at + out * (radius / after);
            if (path.isEmpty()) path.moveTo(start);
            else path.lineTo(start);
            if (joint) continue;
            constexpr qreal tangent = 0.55228475; // cubic approximation of a quarter circle
            path.cubicTo(start + (at - start) * tangent, end + (at - end) * tangent, end);
        }
        path.closeSubpath();
        return path;
    }

    constexpr Qt::WindowFlags kFrameDecorationHints = Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowMinMaxButtonsHint
                                                      | Qt::WindowCloseButtonHint | Qt::WindowFullscreenButtonHint;
}

ThroneMenuChrome::ThroneMenuChrome(QObject *owner) : m_owner(owner), m_composited(detectCompositedPopups()) {}

void ThroneMenuChrome::polish(QWidget *widget) {
    if (!m_composited) return;
    auto *menu = qobject_cast<QMenu *>(widget);
    if (!menu || menu->windowType() != Qt::Popup || menu->autoFillBackground()) return;
    if (m_menus.contains(menu)) {
        syncMargins(menu, m_menus[menu]);
        return;
    }

    MenuState state;
    state.origFlags = menu->windowFlags();
    state.origMargins = menu->contentsMargins();
    state.origTranslucent = menu->testAttribute(Qt::WA_TranslucentBackground);
    state.origNoSystemBg = menu->testAttribute(Qt::WA_NoSystemBackground);

    // The alpha buffer is chosen when Qt creates the native window. A menu
    // previously opened under an opaque theme needs a fresh surface.
    if (auto *handle = menu->windowHandle(); handle && !state.origTranslucent) {
        if (menu->isVisible()) menu->hide();
        handle->destroy();
    }
    const Qt::WindowFlags flags = (state.origFlags & ~kFrameDecorationHints) | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint;
    if (menu->windowFlags() != flags) menu->setWindowFlags(flags);
    menu->setAttribute(Qt::WA_TranslucentBackground, true);
    menu->setAttribute(Qt::WA_NoSystemBackground, true);

    state.submenuMargins = parentMenuOf(menu) != nullptr;
    // Wayland anchors submenu popup windows directly to the action rectangle.
    // Start the first row at that height and let the two panels share the inset.
    if (state.submenuMargins) menu->setContentsMargins(kItemInset, 0, kItemInset, 0);
    else menu->setContentsMargins(0, 0, 0, 0);

    state.destroyedConn = QObject::connect(menu, &QObject::destroyed, m_owner, [this](const QObject *gone) {
        m_menus.remove(static_cast<const QMenu *>(gone));
    });
    state.aboutToShowConn = QObject::connect(menu, &QMenu::aboutToShow, m_owner, [this, guard = QPointer<QMenu>(menu)] {
        if (!guard) return;
        const auto it = m_menus.find(guard.data());
        if (it != m_menus.end()) syncMargins(guard.data(), *it);
    });
    m_menus.insert(menu, state);
}

void ThroneMenuChrome::unpolish(QWidget *widget) {
    if (const auto *tool = qobject_cast<const QToolButton *>(widget)) {
        m_sunkenButtons.removeIf([tool](const QPointer<QToolButton> &entry) { return !entry || entry == tool; });
        return;
    }
    auto *menu = qobject_cast<QMenu *>(widget);
    if (!menu) return;
    const auto it = m_menus.find(menu);
    if (it == m_menus.end()) return;
    const MenuState saved = it.value();
    m_menus.erase(it);

    QObject::disconnect(saved.aboutToShowConn);
    QObject::disconnect(saved.destroyedConn);

    if (auto *handle = menu->windowHandle(); handle && !saved.origTranslucent) {
        if (menu->isVisible()) menu->hide();
        handle->destroy();
    }
    menu->setContentsMargins(saved.origMargins);
    menu->setAttribute(Qt::WA_TranslucentBackground, saved.origTranslucent);
    menu->setAttribute(Qt::WA_NoSystemBackground, saved.origNoSystemBg);
    if (menu->windowFlags() != saved.origFlags) menu->setWindowFlags(saved.origFlags);
}

void ThroneMenuChrome::trackToolButton(const QStyleOptionToolButton *option, const QWidget *widget) {
    if (!option) return;
    auto *button = qobject_cast<QToolButton *>(const_cast<QWidget *>(widget));
    if (!button) return;
    m_sunkenButtons.removeIf([](const QPointer<QToolButton> &entry) { return !entry; });
    const bool sunken = option->state & QStyle::State_Sunken;
    const bool tracked = std::any_of(m_sunkenButtons.cbegin(), m_sunkenButtons.cend(), [button](const auto &entry) { return entry == button; });
    if (sunken && !tracked) m_sunkenButtons.append(button);
    else if (!sunken && tracked) m_sunkenButtons.removeIf([button](const auto &entry) { return entry == button; });
}

void ThroneMenuChrome::syncMargins(QMenu *menu, MenuState &state) {
    const bool sub = parentMenuOf(menu) != nullptr;
    if (sub == state.submenuMargins) return;
    state.submenuMargins = sub;
    if (sub) menu->setContentsMargins(kItemInset, 0, kItemInset, 0);
    else menu->setContentsMargins(0, 0, 0, 0);
}

bool ThroneMenuChrome::isStyledMenu(const QWidget *widget) const {
    const auto *menu = qobject_cast<const QMenu *>(widget);
    return menu != nullptr && m_menus.contains(menu);
}

bool ThroneMenuChrome::isSubmenu(const QWidget *widget) const {
    const auto *menu = qobject_cast<const QMenu *>(widget);
    if (!menu) return false;
    const auto it = m_menus.constFind(menu);
    return it != m_menus.cend() && it->submenuMargins;
}

QMenu *ThroneMenuChrome::activeParentMenu(const QMenu *menu) const {
    if (!menu) return nullptr;
    if (const QAction *act = menu->menuAction()) {
        const auto owners = act->associatedObjects();
        for (QObject *owner : owners) {
            if (auto *parent = qobject_cast<QMenu *>(owner); parent && parent != menu && parent->isVisible()) return parent;
        }
    }
    if (auto *parent = qobject_cast<QMenu *>(menu->parentWidget()); parent && parent->isVisible()) return parent;
    return nullptr;
}

QMenu *ThroneMenuChrome::parentMenuOf(const QMenu *menu) const {
    if (!menu) return nullptr;
    if (auto *active = activeParentMenu(menu)) return active;
    // Ignore hidden QMenus in associatedObjects(): QMenuBar places top-level menus
    // into an internal overflow/extension QMenu under platform themes like qtengine.
    return qobject_cast<QMenu *>(menu->parentWidget());
}

QToolButton *ThroneMenuChrome::sunkenToolButtonFor(const QMenu *menu) const {
    if (!menu) return nullptr;
    const QAction *act = menu->menuAction();
    if (!act) return nullptr;
    const auto owners = act->associatedObjects();
    for (QObject *owner : owners) {
        auto *tool = qobject_cast<QToolButton *>(owner);
        if (!tool || tool->menu() != menu || !tool->isVisible()) continue;
        if (tool->toolButtonStyle() != Qt::ToolButtonTextUnderIcon) continue;
        const bool sunken = tool->isDown()
                            || std::any_of(m_sunkenButtons.cbegin(), m_sunkenButtons.cend(), [tool](const auto &entry) { return entry == tool; });
        if (sunken) return tool;
    }
    return nullptr;
}

void ThroneMenuChrome::updateOpener(const QMenu *menu, const MenuState &state) const {
    if (state.anchor) state.anchor->update();
    if (auto *parent = parentMenuOf(menu)) parent->update();
}

void ThroneMenuChrome::positionMenu(QMenu *menu, MenuState &state) {
    if (state.adjusting) return;

    if (auto *parent = activeParentMenu(menu)) {
        syncMargins(menu, state);
        if (const auto pit = m_menus.find(parent); pit != m_menus.end()) pit->openChild = menu;

        const QRect row = parent->actionGeometry(menu->menuAction());
        const QRect target(parent->mapToGlobal(row.topLeft()), row.size());
        const QScreen *scr = screenFor(target.center(), parent);
        if (row.isValid() && scr) {
            const QRect screen = scr->availableGeometry();
            const int right = target.right() + 1, left = target.left() - menu->width();
            const bool rightFits = right + menu->width() <= screen.right() + 1;
            const bool leftFits = left >= screen.left();
            // Keep Qt's placement when neither side has room for a flush join.
            if (rightFits || leftFits) {
                const int x = leftFits && (menu->isRightToLeft() || !rightFits) ? left : right;
                int y = menu->y();
                bool placedY = false;
                if (target.top() + menu->height() <= screen.bottom() + 1 && target.top() >= screen.top()) {
                    y = target.top();
                    placedY = true;
                } else if (target.bottom() - menu->height() + 1 >= screen.top() && target.bottom() + 1 <= screen.bottom() + 1) {
                    y = target.bottom() - menu->height() + 1;
                    placedY = true;
                }
                if (placedY) {
                    state.targetPos = QPoint(x, y);
                    if (menu->pos() != state.targetPos) {
                        const QScopedValueRollback guard(state.adjusting, true);
                        menu->move(state.targetPos);
                    }
                }
            }
        }
        state.positioned = true;
        updateOpener(menu, state);
        return;
    }

    syncMargins(menu, state);

    // Toolbar tile menu: join cleanly when both vertical and horizontal alignment fit.
    if (QToolButton *button = sunkenToolButtonFor(menu)) {
        const QRect tile(button->mapToGlobal(QPoint()), button->size());
        const QScreen *scr = screenFor(tile.center(), button);
        if (scr) {
            const QRect screen = scr->availableGeometry();
            const int belowY = tile.bottom() + 1;
            const int aboveY = tile.top() - menu->height();
            const bool belowFits = belowY >= screen.top() && belowY + menu->height() <= screen.bottom() + 1;
            const bool aboveFits = aboveY >= screen.top() && aboveY + menu->height() <= screen.bottom() + 1;
            const bool canJoinWidth = menu->width() >= tile.width() + kCorner;

            const int leftX = tile.left();
            const int rightX = tile.right() + 1 - menu->width();
            const bool leftFits = leftX >= screen.left() && leftX + menu->width() <= screen.right() + 1;
            const bool rightFits = rightX >= screen.left() && rightX + menu->width() <= screen.right() + 1;

            if (canJoinWidth && (belowFits || aboveFits) && (leftFits || rightFits)) {
                const bool useRight = menu->isRightToLeft() ? rightFits : !leftFits;
                const int x = useRight ? rightX : leftX;
                const int y = belowFits ? belowY : aboveY;
                state.anchor = button;
                state.targetPos = QPoint(x, y);
                state.positioned = true;
                if (menu->pos() != state.targetPos) {
                    const QScopedValueRollback guard(state.adjusting, true);
                    menu->move(state.targetPos);
                }
                button->update();
                return;
            }
        }
        state.anchor.clear();
        state.positioned = true;
        return;
    }

    state.anchor.clear();
    state.positioned = true;
}

void ThroneMenuChrome::repositionOnShow(QMenu *menu, MenuState &state) {
    if (state.adjusting) return;

    // On Wayland, setParentControlGeometry can override pre-show Move on initial map.
    // Reconcile without fighting a compositor flip.
    if (activeParentMenu(menu)) {
        if (!joinedEdges(menu) && !state.targetPos.isNull() && menu->pos() != state.targetPos) {
            const QScopedValueRollback guard(state.adjusting, true);
            menu->move(state.targetPos);
        }
        return;
    }

    if (!state.anchor || joinedEdges(menu)) return;
    const QRect tile(state.anchor->mapToGlobal(QPoint()), state.anchor->size());
    const bool above = qAbs(menu->geometry().bottom() + 1 - tile.top()) <= 1;
    const bool below = qAbs(menu->y() - tile.bottom() - 1) <= 1;
    if (!above && !below) return;

    const int y = above ? tile.top() - menu->height() : tile.bottom() + 1;
    const int x = state.targetPos.x();
    state.targetPos = QPoint(x, y);
    if (menu->pos() != state.targetPos) {
        const QScopedValueRollback guard(state.adjusting, true);
        menu->move(state.targetPos);
    }
}

bool ThroneMenuChrome::filterEvent(QObject *watched, QEvent *event) {
    auto *menu = qobject_cast<QMenu *>(watched);
    if (!menu) return false;
    const auto it = m_menus.find(menu);
    if (it == m_menus.end()) return false;
    MenuState &state = *it;

    switch (event->type()) {
        case QEvent::Move:
            if (state.adjusting) return false;
            if (!menu->isVisible()) {
                if (!state.positioned) positionMenu(menu, state);
            } else {
                updateOpener(menu, state);
                menu->update();
            }
            return false;

        case QEvent::Show:
            if (!state.positioned) positionMenu(menu, state);
            else repositionOnShow(menu, state);
            updateOpener(menu, state);
            return false;

        case QEvent::Hide:
            if (auto *parent = parentMenuOf(menu)) {
                if (const auto pit = m_menus.find(parent); pit != m_menus.end() && pit->openChild == menu) pit->openChild.clear();
            }
            updateOpener(menu, state);
            state.anchor.clear();
            state.positioned = false;
            state.targetPos = {};
            return false;

        case QEvent::MouseButtonPress: {
            // Dismiss immediately when clicking inside a submenu's outer transparent margin.
            const auto *mouse = static_cast<const QMouseEvent *>(event);
            const QPoint pt = mouse->position().toPoint();
            if (menu->rect().contains(pt) && !menu->contentsRect().contains(pt)) {
                const QPoint globalPt = mouse->globalPosition().toPoint();
                for (QMenu *p = activeParentMenu(menu); p; p = activeParentMenu(p)) {
                    if (p->contentsRect().contains(p->mapFromGlobal(globalPt))) return false;
                }
                QList<QPointer<QMenu>> chain;
                for (QMenu *cur = menu; cur; cur = activeParentMenu(cur)) chain.append(cur);
                for (const auto &cur : chain) {
                    if (cur) cur->close();
                }
                return true;
            }
            return false;
        }

        default: return false;
    }
}

Qt::Edges ThroneMenuChrome::joinedEdges(const QMenu *menu) const {
    if (!menu || !menu->isVisible()) return {};
    const auto it = m_menus.constFind(menu);
    if (it == m_menus.cend()) return {};
    const MenuState &state = *it;

    // A compositor can slide or flip a popup. Join only edges that actually meet.
    if (const auto *parent = activeParentMenu(menu); parent && m_menus.contains(parent)) {
        const QRect action = parent->actionGeometry(menu->menuAction());
        if (!action.isValid()) return {};
        const QRect row(menu->mapFromGlobal(parent->mapToGlobal(action.topLeft())), action.size());
        Qt::Edges side;
        if (qAbs(row.right() + 1) <= 1) side = Qt::LeftEdge;
        else if (qAbs(row.left() - menu->width()) <= 1) side = Qt::RightEdge;
        else return {};
        if (qAbs(row.top()) <= 1) return side | Qt::TopEdge;
        if (qAbs(row.bottom() + 1 - menu->height()) <= 1) return side | Qt::BottomEdge;
        return {};
    }

    if (!state.anchor || !state.anchor->isVisible()) return {};
    const QRect tile(menu->mapFromGlobal(state.anchor->mapToGlobal(QPoint())), state.anchor->size());
    const QRect panel = menu->contentsRect();
    if (panel.width() < tile.width() + kCorner) return {};
    Qt::Edges edges;
    if (qAbs(panel.top() - tile.bottom() - 1) <= 1) edges = Qt::TopEdge;
    else if (qAbs(panel.bottom() + 1 - tile.top()) <= 1) edges = Qt::BottomEdge;
    else return {};
    if (qAbs(panel.left() - tile.left()) <= 1) return edges | Qt::LeftEdge;
    if (qAbs(panel.right() - tile.right()) <= 1) return edges | Qt::RightEdge;
    return {};
}

Qt::Edges ThroneMenuChrome::buttonJoin(const QToolButton *button) const {
    if (!button) return {};
    const auto *menu = button->menu();
    if (!menu) return {};
    const auto it = m_menus.constFind(menu);
    if (it == m_menus.cend() || it->anchor != button) return {};
    return joinedEdges(menu);
}

void ThroneMenuChrome::drawPanel(const QMenu *menu, QPainter *p, const ThroneLook &look) const {
    const auto *parent = activeParentMenu(menu);
    const bool joinedToParent = parent && m_menus.contains(parent) && joinedEdges(menu);
    // Use the same coordinates on both sides of the join, even when the
    // compositor opened the submenu to the left or above its parent action.
    const QMenu *root = joinedToParent ? parent : menu;
    const auto rootIt = m_menus.constFind(root);
    if (rootIt == m_menus.cend()) return;
    const MenuState &rootState = *rootIt;
    const QMenu *child = rootState.openChild.data();

    const auto localPanel = [&](const QMenu *m) {
        const QRect rect = m->contentsRect();
        const QPoint pos = menu->mapFromGlobal(m->mapToGlobal(rect.topLeft()));
        return ThronePaint::snapped(p, QRectF(pos, rect.size()));
    };
    const QRectF panel = localPanel(root);
    const Qt::Edges edges = rootState.anchor ? joinedEdges(root) : Qt::Edges();
    const qreal sx = edges & Qt::RightEdge ? -1 : 1, sy = edges & Qt::BottomEdge ? -1 : 1;
    const QTransform transform(sx, 0, 0, sy, sx < 0 ? panel.right() : panel.left(), sy < 0 ? panel.bottom() : panel.top());
    const Qt::Edges join = child ? joinedEdges(child) : Qt::Edges();
    QRectF side = join ? transform.inverted().mapRect(localPanel(child)) : QRectF();
    const QRectF body(QPointF(), panel.size());
    // Absorb a 1px compositor/DPI rounding tolerance so the shared edge meets cleanly.
    if (side.isValid()) {
        if (side.center().x() > body.center().x()) side.moveLeft(body.right());
        else side.moveRight(body.left());
    }

    const int span = edges ? rootState.anchor->width() : 0;
    const qreal half = ThronePaint::thinLine(p) / 2;
    // Leave the opening row clear and meet the border of the shorter panel.
    // In the reflected coordinates the row can be at either end of the overlap.
    QLineF divider;
    if (side.isValid()) {
        const qreal top = std::max(body.top(), side.top());
        const qreal bottom = std::min(body.bottom(), side.bottom());
        const qreal inset = root->actionGeometry(child->menuAction()).height() + kItemInset;
        if (bottom - top > inset + half) {
            const qreal x = side.center().x() > body.center().x() ? body.right() - half : body.left() + half;
            const bool rowAtTop = join.testFlag(Qt::TopEdge) == (sy > 0);
            divider = rowAtTop ? QLineF(x, top + inset, x, bottom - half) : QLineF(x, bottom - inset, x, top + half);
        }
    }
    // Toolbar-anchored menus keep the 12px tile corner radius; standalone context
    // menus and cascading submenus use 8px (matching the 2px inset + 6px row radius).
    const int corner = edges ? kCorner : kContextCorner;
    QPainterPath shape = panelOutline(body, side, span, corner, kContextCorner, half, divider);

    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setWorldTransform(transform, true);
    if (menu != root && side.isValid()) {
        // Clip out the parent panel area inside the submenu window so the 5px shared
        // margin never double-strokes the parent's border or divider.
        QPainterPath clip;
        const QRectF bounds = transform.inverted().mapRect(QRectF(menu->rect())).adjusted(-2, -2, 2, 2);
        clip.addRect(bounds);
        clip.addRect(body);
        clip.setFillRule(Qt::OddEvenFill);
        p->setClipPath(clip, Qt::IntersectClip);
    }

    p->fillPath(shape, look.popup);
    if (!divider.isNull()) {
        shape.moveTo(divider.p1());
        shape.lineTo(divider.p2());
    }
    p->strokePath(shape, QPen(look.wash(kBorderAlpha), 2 * half, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
    p->restore();
}
