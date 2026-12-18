#include "include/ui/profile/edit_sstp_advanced.h"

#include <QInputDialog>
#include <QSet>

#include "include/configs/common/utils.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/profile/editor_table_utils.h"
#include "include/ui/utils/ValidationForm.h"

EditSSTPAdvanced::EditSSTPAdvanced(QWidget *parent, const std::shared_ptr<Configs::Profile> &_ent,
                                   std::function<void(Configs::sstp &)> pageInput)
    : QDialog(parent)
    , ui(new Ui::EditSSTPAdvanced)
    , pageInput(std::move(pageInput))
{
    ui->setupUi(this);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);
    ent = _ent;
    auto outbound = ent->SSTP();

    ui->mtu->setText(EditorNumText(outbound->mtu));
    ui->mppe->setChecked(outbound->mppe);
    for (const auto &[box, method]: methodBoxes()) box->setChecked(outbound->auth_methods.contains(method));
    ui->eap_server_name->setText(outbound->eap_server_name);
    ui->eap_insecure->setChecked(outbound->eap_insecure);
    eapCertificate = outbound->eap_certificate;
    ui->eap_certificate->setText(eapCertificate.isEmpty() ? tr("Not set") : tr("Already set"));

    connect(ui->eap_certificate, &QPushButton::clicked, this, [this] {
        bool ok;
        const auto txt = QInputDialog::getMultiLineText(this, tr("CA Certificate"), "", eapCertificate.join("\n"), &ok);
        if (!ok) return;
        eapCertificate = txt.split("\n", Qt::SkipEmptyParts);
        ui->eap_certificate->setText(eapCertificate.isEmpty() ? tr("Not set") : tr("Already set"));
        form->revalidate(ui->eap_certificate);
    });
    connect(ui->buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    bindValidation();

    ADD_ASTERISK(this)

    form->markAll();
}

EditSSTPAdvanced::~EditSSTPAdvanced()
{
    delete ui;
}

// In kSSTPAuthMethods order, so a new selection is offered strongest first.
QList<QPair<QCheckBox *, QString>> EditSSTPAdvanced::methodBoxes() const {
    return {{ui->auth_eap_tls, "eap-tls"}, {ui->auth_mschapv2, "mschapv2"}, {ui->auth_eap_mschapv2, "eap-mschapv2"},
            {ui->auth_peap, "peap"}, {ui->auth_eap_md5, "eap-md5"}, {ui->auth_mschap, "mschap"},
            {ui->auth_chap, "chap"}, {ui->auth_pap, "pap"}};
}

void EditSSTPAdvanced::accept() {
    if (!form->validateAll()) return;
    saveInto(*ent->SSTP());
    QDialog::accept();
}

void EditSSTPAdvanced::saveInto(Configs::sstp &outbound) const {
    outbound.mtu = ui->mtu->text().trimmed().toInt();
    outbound.mppe = ui->mppe->isChecked();
    QStringList methods;
    for (const auto &[box, method]: methodBoxes()) {
        if (box->isChecked()) methods << method;
    }
    // The client offers the methods in list order, so an unchanged selection keeps an imported order.
    if (QSet<QString>(methods.cbegin(), methods.cend()) != QSet<QString>(outbound.auth_methods.cbegin(), outbound.auth_methods.cend())) {
        outbound.auth_methods = methods;
    }
    outbound.eap_server_name = ui->eap_server_name->text().trimmed();
    outbound.eap_certificate = eapCertificate;
    outbound.eap_insecure = ui->eap_insecure->isChecked();
}

std::shared_ptr<Configs::sstp> EditSSTPAdvanced::withInput() const {
    auto outbound = ent->SSTP()->DetachedCopy();
    if (pageInput) pageInput(*outbound);
    saveInto(*outbound);
    return outbound;
}

void EditSSTPAdvanced::bindValidation() {
    using namespace Configs::Checks;
    form->bind(ui->mtu, SSTPMtu);
    form->bind(ui->eap_server_name, ServerName);
    form->addRule({ui->eap_certificate}, [this] { return PemCertificates(eapCertificate); }, this);
    QList<QWidget *> boxes;
    for (const auto &entry: methodBoxes()) boxes << entry.first;
    form->addRule(boxes, [this] { return SSTPAuthMethods(*withInput()); }, this);
}
