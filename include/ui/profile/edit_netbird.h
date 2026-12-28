#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_netbird.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class EditNetBird;
}
QT_END_NAMESPACE

class EditNetBird : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditNetBird(QWidget *parent = nullptr);

    ~EditNetBird() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

private:
    Ui::EditNetBird *ui;
    std::shared_ptr<Configs::Profile> ent;
};
