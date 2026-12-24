#pragma once

#include <QPointer>
#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_ikev2.h"
#include "include/configs/common/Pem.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class EditIKEv2;
}
QT_END_NAMESPACE

class EditIKEv2 : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditIKEv2(QWidget *parent = nullptr);

    ~EditIKEv2() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

    QList<QPair<QPushButton *, QString>> get_editor_cached() override;

    bool serverPortOptional() override;

private:
    void editPem(QPushButton *button, const QString &title, Configs::Pem::Kind kind, QStringList &target);

    QString transport() const;

    QString auth() const;

    void updateControls();

    // Writes this page's input: into the live profile on save, into a copy when checking.
    void saveInto(Configs::ikev2 &outbound) const;

    std::shared_ptr<Configs::ikev2> withInput() const;

    void revalidateInput();

    Ui::EditIKEv2 *ui;
    std::shared_ptr<Configs::Profile> ent;
    QPointer<Validation::Form> form;
    QList<QWidget *> checkedWidgets;
    QString lastTransport;

    struct {
        QStringList certificate;
        QStringList clientCertificate;
        QStringList clientKey;
        QStringList eapCertificate;
    } CACHE;
};
