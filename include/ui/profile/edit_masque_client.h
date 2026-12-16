#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_masque_client.h"

namespace Ui {
    class EditMasqueClient;
}

class EditMasqueClient : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditMasqueClient(QWidget *parent = nullptr);

    ~EditMasqueClient() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

    bool usesQuic() override;

private:
    int version() const;

    Ui::EditMasqueClient *ui;
    std::shared_ptr<Configs::Profile> ent;
};
