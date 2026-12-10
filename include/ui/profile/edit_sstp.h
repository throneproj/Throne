#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_sstp.h"

namespace Ui {
    class EditSstp;
}

class EditSstp : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditSstp(QWidget *parent = nullptr);

    ~EditSstp() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    // The core dials 443 when the port is 0.
    bool serverPortOptional() override { return true; }

private:
    Ui::EditSstp *ui;
    std::shared_ptr<Configs::Profile> ent;
};
