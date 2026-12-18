#pragma once

#include <QDialog>
#include <functional>
#include "ui_edit_sstp_advanced.h"
#include "include/database/entities/Profile.h"

namespace Ui {
class EditSSTPAdvanced;
}

namespace Validation { class Form; }

class EditSSTPAdvanced : public QDialog
{
    Q_OBJECT

public:
    // pageInput writes the profile page's unsaved input into a copy, so the checks see the whole profile.
    EditSSTPAdvanced(QWidget *parent, const std::shared_ptr<Configs::Profile> &_ent,
                     std::function<void(Configs::sstp &)> pageInput = {});

    ~EditSSTPAdvanced() override;

public slots:
    void accept() override;

private:
    QList<QPair<QCheckBox *, QString>> methodBoxes() const;

    void bindValidation();

    void saveInto(Configs::sstp &outbound) const;

    std::shared_ptr<Configs::sstp> withInput() const;

    Ui::EditSSTPAdvanced *ui;
    std::shared_ptr<Configs::Profile> ent;
    std::function<void(Configs::sstp &)> pageInput;
    Validation::Form *form = nullptr;
    QStringList eapCertificate;
};
