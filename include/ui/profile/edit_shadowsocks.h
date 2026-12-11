#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_shadowsocks.h"

namespace Ui {
    class EditShadowSocks;
}

class EditShadowSocks : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditShadowSocks(QWidget *parent = nullptr);

    ~EditShadowSocks() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    // The core builds no multiplex client while UDP over TCP is on.
    bool blocksMultiplex() override;

    void bindValidation(Validation::Form &form) override;

private:
    Ui::EditShadowSocks *ui;
    std::shared_ptr<Configs::Profile> ent;
};
