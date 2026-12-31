#include "include/ui/profile/edit_ikev2_advanced.h"

#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/profile/editor_table_utils.h"
#include "include/ui/utils/ValidationForm.h"

EditIKEv2Advanced::EditIKEv2Advanced(QWidget *parent, const std::shared_ptr<Configs::Profile> &_ent,
                                     std::function<void(Configs::ikev2 &)> pageInput)
    : QDialog(parent)
    , ui(new Ui::EditIKEv2Advanced)
    , pageInput(std::move(pageInput))
{
    ui->setupUi(this);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);
    ent = _ent;
    auto outbound = ent->IKEv2();

    ui->post_quantum->addItem(tr("Off"), QString());
    ui->post_quantum->addItem(tr("Preferred"), QStringLiteral("preferred"));
    ui->post_quantum->addItem(tr("Required"), QStringLiteral("required"));
    ui->ike_proposals->setVisibleLines(3);
    ui->esp_proposals->setVisibleLines(3);

    ui->nat_traversal_port->setText(EditorNumText(outbound->nat_traversal_port));
    ui->tcp_fallback->setChecked(outbound->tcp_fallback);
    ui->tcp_fallback_port->setText(EditorNumText(outbound->tcp_fallback_port));
    ui->mtu->setText(EditorNumText(outbound->mtu));
    ui->dpd_interval->setText(outbound->dpd_interval);
    ui->ike_proposals->setPlainText(outbound->ike_proposals.join('\n'));
    ui->esp_proposals->setPlainText(outbound->esp_proposals.join('\n'));
    ui->post_quantum->setCurrentIndex(std::max(0, ui->post_quantum->findData(outbound->post_quantum)));
    ui->ike_lifetime->setText(outbound->ike_lifetime);
    ui->child_lifetime->setText(outbound->child_lifetime);

    connect(ui->tcp_fallback, &QCheckBox::toggled, this, [this] {
        updateControls();
        form->refresh();
    });
    connect(ui->buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updateControls();
    bindValidation();

    MarkToolTips(this);

    form->markAll();
}

EditIKEv2Advanced::~EditIKEv2Advanced()
{
    delete ui;
}

// The transport is picked on the profile page; what it rules out stays visible but greyed.
void EditIKEv2Advanced::updateControls() {
    const auto transport = withInput()->transport;
    const bool udp = transport.isEmpty() || transport == "udp";
    ui->nat_traversal_port->setEnabled(udp);
    ui->nat_traversal_port_l->setEnabled(udp);
    ui->tcp_fallback->setEnabled(transport != "tcp");
    const bool fallback = transport != "tcp" && ui->tcp_fallback->isChecked();
    ui->tcp_fallback_port->setEnabled(fallback);
    ui->tcp_fallback_port_l->setEnabled(fallback);
}

void EditIKEv2Advanced::accept() {
    if (!form->validateAll()) return;
    saveInto(*ent->IKEv2());
    QDialog::accept();
}

void EditIKEv2Advanced::saveInto(Configs::ikev2 &outbound) const {
    using Validation::Items;
    using Validation::Split;
    outbound.nat_traversal_port = ui->nat_traversal_port->text().trimmed().toInt();
    outbound.tcp_fallback = ui->tcp_fallback->isChecked();
    outbound.tcp_fallback_port = ui->tcp_fallback_port->text().trimmed().toInt();
    outbound.mtu = ui->mtu->text().trimmed().toInt();
    outbound.dpd_interval = ui->dpd_interval->text().trimmed();
    outbound.ike_proposals = Items(ui->ike_proposals->toPlainText(), Split::Newline);
    outbound.esp_proposals = Items(ui->esp_proposals->toPlainText(), Split::Newline);
    outbound.post_quantum = ui->post_quantum->currentData().toString();
    outbound.ike_lifetime = ui->ike_lifetime->text().trimmed();
    outbound.child_lifetime = ui->child_lifetime->text().trimmed();
}

std::shared_ptr<Configs::ikev2> EditIKEv2Advanced::withInput() const {
    auto outbound = ent->IKEv2()->DetachedCopy();
    if (pageInput) pageInput(*outbound);
    saveInto(*outbound);
    return outbound;
}

void EditIKEv2Advanced::bindValidation() {
    using namespace Validation;
    using namespace Configs::Checks;
    const auto optionalPort = [](const QString &port) { return port == "0" ? QString() : Validation::Port(port, Empty::Allowed); };

    form->bind(ui->nat_traversal_port, optionalPort);
    form->bind(ui->tcp_fallback_port, optionalPort);
    form->bind(ui->mtu, Rules::Int(0, 65535));
    form->bind(ui->dpd_interval, Rules::Duration());
    form->bind(ui->ike_lifetime, Rules::Duration());
    form->bind(ui->child_lifetime, Rules::Duration());
    form->bindLines(ui->ike_proposals, [](const QString &proposal) { return IKEv2Proposal(proposal, true); });
    form->bindLines(ui->ike_proposals, IKEv2LegacyProposal).warning();
    form->bindLines(ui->esp_proposals, [](const QString &proposal) { return IKEv2Proposal(proposal, false); });
    form->bindLines(ui->esp_proposals, IKEv2LegacyProposal).warning();
    form->addRule({ui->ike_proposals, ui->post_quantum}, [this] { return IKEv2PostQuantum(*withInput()); }, this);
}
