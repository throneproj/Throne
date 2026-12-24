#pragma once

#include <QPointer>
#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_sstp.h"
#include "include/configs/common/Pem.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class EditSSTP;
}
QT_END_NAMESPACE

class EditSSTP : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditSSTP(QWidget *parent = nullptr);

    ~EditSSTP() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

    QList<QPair<QPushButton *, QString>> get_editor_cached() override;

private:
    void editPem(QPushButton *button, const QString &title, Configs::Pem::Kind kind, QStringList &target);

    // Writes this page's input: into the live profile on save, into a copy when checking.
    void saveInto(Configs::sstp &outbound) const;

    std::shared_ptr<Configs::sstp> withInput() const;

    void revalidateInput();

    Ui::EditSSTP *ui;
    std::shared_ptr<Configs::Profile> ent;
    QPointer<Validation::Form> form;
    QList<QWidget *> checkedWidgets;

    struct {
        QStringList clientCertificate;
        QStringList clientKey;
    } CACHE;
};
