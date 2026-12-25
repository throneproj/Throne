#pragma once

#include <QLayout>
#include <QToolButton>

#include <functional>
#include <utility>

// A section folded under a flat arrow button, the route rule editor's disclosure look.
namespace Disclosure {
    // Starts collapsed; changed() runs after every toggle, e.g. so the dialog refits.
    inline void Setup(QToolButton *toggle, QWidget *body, std::function<void()> changed = {}) {
        toggle->setCheckable(true);
        toggle->setChecked(false);
        toggle->setAutoRaise(true);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setArrowType(Qt::RightArrow);
        if (auto *layout = body->layout()) {
            auto margins = layout->contentsMargins();
            margins.setLeft(toggle->iconSize().width());
            layout->setContentsMargins(margins);
        }
        body->hide();
        QObject::connect(toggle, &QToolButton::toggled, body, [toggle, body, changed = std::move(changed)](bool open) {
            toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            body->setVisible(open);
            if (changed) changed();
        });
    }
}
