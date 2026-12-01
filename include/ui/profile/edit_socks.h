#pragma once

#include <QCheckBox>
#include <QPointer>
#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_socks.h"

namespace Ui {
    class EditSocks;
}

class EditSocks : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditSocks(QWidget *parent = nullptr);

    ~EditSocks() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

    QString lockedAddressText() override;

    QWidget *commonRowWidget() override;

private:
    Ui::EditSocks *ui;
    // Lives in the dialog's Common box, so it can be destroyed before this editor.
    QPointer<QCheckBox> useGateway;
    std::shared_ptr<Configs::Profile> ent;
};
