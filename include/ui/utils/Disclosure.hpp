#pragma once

#include "include/ui/widget/DisclosureButton.hpp"

#include <functional>
#include <utility>

namespace Disclosure {
    // Starts collapsed; changed() runs after every toggle, e.g. so the dialog refits.
    inline void Setup(DisclosureButton *toggle, QWidget *body, std::function<void()> changed = {}) {
        body->hide();
        QObject::connect(toggle, &DisclosureButton::toggled, body, [body, changed = std::move(changed)](bool open) {
            body->setVisible(open);
            if (changed) changed();
        });
    }
}
