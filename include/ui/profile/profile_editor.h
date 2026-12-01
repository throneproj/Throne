#pragma once

#include <QPushButton>

#include "include/database/entities/Profile.h"
#include "include/ui/utils/GuiUtils.hpp"

namespace Validation { class Form; }

class ProfileEditor {
public:
    virtual void onStart(std::shared_ptr<Configs::Profile> ent) = 0;

    virtual bool onEnd() = 0;

    // Called after onStart(); register fields and cross rules with owner = the editor widget.
    virtual void bindValidation(Validation::Form &form) {}

    std::function<QWidget *()> get_edit_dialog;
    std::function<QString()> get_edit_text_name;
    std::function<QString()> get_edit_text_serverAddress;
    std::function<QString()> get_edit_text_serverPort;
    std::function<QString()> get_edit_text_sni;
    std::function<void(const QString &)> set_edit_title;
    std::function<void(const QString &)> set_edit_text_serverAddress;
    std::function<void(const QString &)> set_edit_text_serverPort;
    std::function<void(const QString &)> set_edit_text_sni;

    std::function<void()> editor_cache_updated;
    // Fire when the editor's own layout or one of the constraints below may have changed.
    std::function<void()> editor_state_changed;
    // A deep copy holding the dialog's validated input; nullptr when the form is invalid, which then shows its errors.
    std::function<std::shared_ptr<Configs::Profile>()> get_draft_profile;
    // The profile dials its own address from now on; written on save, so a cancelled dialog changes nothing.
    std::function<void()> use_own_endpoint;

    // Points onEnd() at another profile without reloading the UI; false when the editor cannot.
    virtual bool retarget(const std::shared_ptr<Configs::Profile> &profile) { return false; }

    virtual QList<QPair<QPushButton *, QString>> get_editor_cached() { return {}; };

    // Constraints the editor's live input places on the outer dialog.
    virtual bool locksServerAddress() { return false; }

    // Non-empty: shown greyed in place of the address, which the profile then doesn't dial; the outer Port stays editable.
    virtual QString lockedAddressText() { return {}; }

    // Placed under Port in the dialog's Common box; the editor still owns and deletes it.
    virtual QWidget *commonRowWidget() { return nullptr; }

    virtual bool blocksMultiplex() { return false; }

    virtual bool usesQuic() { return false; }

    // The outer Port / Address may be left empty because the editor's own input supplies them (port ranges, realm, server lists).
    virtual bool serverPortOptional() { return false; }

    virtual bool serverAddressOptional() { return false; }
};
