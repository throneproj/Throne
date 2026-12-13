#pragma once

#include <QDialog>
#include <functional>
#include "ui_edit_ikev2_advanced.h"
#include "include/database/entities/Profile.h"

namespace Ui {
class EditIKEv2Advanced;
}

namespace Validation { class Form; }

class EditIKEv2Advanced : public QDialog
{
    Q_OBJECT

public:
    // pageInput writes the profile page's unsaved input into a copy, so the checks see the whole profile.
    EditIKEv2Advanced(QWidget *parent, const std::shared_ptr<Configs::Profile> &_ent,
                      std::function<void(Configs::ikev2 &)> pageInput = {});

    ~EditIKEv2Advanced() override;

public slots:
    void accept() override;

private:
    void updateControls();

    void bindValidation();

    void saveInto(Configs::ikev2 &outbound) const;

    std::shared_ptr<Configs::ikev2> withInput() const;

    Ui::EditIKEv2Advanced *ui;
    std::shared_ptr<Configs::Profile> ent;
    std::function<void(Configs::ikev2 &)> pageInput;
    Validation::Form *form = nullptr;
};
