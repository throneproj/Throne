#include "include/ui/profile/edit_netbird.h"

#include "include/global/Utils.hpp"
#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/ValidationForm.h"

EditNetBird::EditNetBird(QWidget *parent) : QWidget(parent), ui(new Ui::EditNetBird) {
    ui->setupUi(this);

    ui->tunnel_dns->addItem(tr("None"), QString(Configs::kTunnelDnsNone));
    ui->tunnel_dns->addItem(tr("Prefer"), QString(Configs::kTunnelDnsPrefer));
    ui->tunnel_dns->addItem(tr("Strict"), QString(Configs::kTunnelDnsStrict));

    ui->post_quantum->addItem(tr("Off"), QString());
    ui->post_quantum->addItem(tr("Preferred"), QStringLiteral("preferred"));
    ui->post_quantum->addItem(tr("Required"), QStringLiteral("required"));

    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, [this] {
        if (editor_state_changed) editor_state_changed();
    });
}

EditNetBird::~EditNetBird() {
    delete ui;
}

void EditNetBird::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->NetBird();

    ui->management_url->setText(outbound->management_url);
    ui->setup_key->setText(outbound->setup_key);
    ui->hostname->setText(outbound->hostname);
    ui->exit_node->setText(outbound->exit_node);
    auto index = ui->tunnel_dns->findData(outbound->tunnel_dns);
    if (index < 0) index = ui->tunnel_dns->findData(QString(Configs::kTunnelDnsPrefer));
    ui->tunnel_dns->setCurrentIndex(index);
    ui->pre_shared_key->setText(outbound->pre_shared_key);
    ui->post_quantum->setCurrentIndex(qMax(0, ui->post_quantum->findData(outbound->post_quantum)));
    ui->extra_dns_labels->setText(outbound->extra_dns_labels.join(","));
    ui->advanced_toggle->setChecked(!outbound->pre_shared_key.isEmpty() || !outbound->post_quantum.isEmpty() || !outbound->extra_dns_labels.isEmpty());
}

bool EditNetBird::onEnd() {
    auto outbound = this->ent->NetBird();

    const auto managementUrl = ui->management_url->text().trimmed();
    outbound->management_url = managementUrl.isEmpty() ? Configs::netbird().management_url : managementUrl;
    outbound->setup_key = ui->setup_key->text().trimmed();
    outbound->hostname = ui->hostname->text().trimmed();
    outbound->exit_node = ui->exit_node->text().trimmed();
    outbound->tunnel_dns = ui->tunnel_dns->currentData().toString();
    outbound->pre_shared_key = ui->pre_shared_key->text().trimmed();
    outbound->post_quantum = ui->post_quantum->currentData().toString();
    outbound->extra_dns_labels = SplitAndTrim(ui->extra_dns_labels->text(), ",", false);

    return true;
}

void EditNetBird::bindValidation(Validation::Form &form) {
    form.bind(ui->management_url, Configs::Checks::NetBirdManagementUrl, this);
    form.bind(ui->setup_key, Configs::Checks::NetBirdSetupKey, this);
    form.bind(ui->pre_shared_key, Configs::Checks::NetBirdPresharedKey, this);
    form.addSection(ui->advanced_toggle, ui->advanced_box);
}
