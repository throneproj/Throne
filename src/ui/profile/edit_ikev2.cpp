#include "include/ui/profile/edit_ikev2.h"

#include <QCoreApplication>

#include "include/ui/profile/edit_ikev2_advanced.h"
#include "include/configs/common/utils.h"
#include "include/ui/utils/PemDialog.h"
#include "include/ui/utils/ValidationForm.h"

EditIKEv2::EditIKEv2(QWidget *parent) : QWidget(parent), ui(new Ui::EditIKEv2) {
    ui->setupUi(this);

    ui->transport->addItem(tr("UDP"), QStringLiteral("udp"));
    ui->transport->addItem(tr("UDP encapsulation"), QStringLiteral("udp_encapsulation"));
    ui->transport->addItem(tr("TCP"), QStringLiteral("tcp"));
    ui->auth->addItem(tr("Pre-shared key"), QString(Configs::kIKEv2AuthPsk));
    ui->auth->addItem(tr("Username and password (EAP-MSCHAPv2)"), QString(Configs::kIKEv2AuthEapMschapv2));
    ui->auth->addItem(tr("Certificate"), QString(Configs::kIKEv2AuthCertificate));
    ui->auth->addItem(tr("EAP-TLS"), QString(Configs::kIKEv2AuthEapTls));
    ui->tunnel_dns->addItem(tr("None"), QString(Configs::kTunnelDnsNone));
    ui->tunnel_dns->addItem(tr("Prefer"), QString(Configs::kTunnelDnsPrefer));
    ui->tunnel_dns->addItem(tr("Strict"), QString(Configs::kTunnelDnsStrict));

    connect(ui->certificate, &QPushButton::clicked, this,
            [=, this] { editPem(ui->certificate, tr("CA Certificate"), Configs::Pem::Kind::Certificate, CACHE.certificate); });
    connect(ui->client_certificate, &QPushButton::clicked, this,
            [=, this] { editPem(ui->client_certificate, tr("Client Certificate"), Configs::Pem::Kind::Certificate, CACHE.clientCertificate); });
    connect(ui->client_key, &QPushButton::clicked, this,
            [=, this] { editPem(ui->client_key, tr("Client Key"), Configs::Pem::Kind::PrivateKey, CACHE.clientKey); });
    connect(ui->eap_certificate, &QPushButton::clicked, this,
            [=, this] { editPem(ui->eap_certificate, tr("EAP CA Certificate"), Configs::Pem::Kind::Certificate, CACHE.eapCertificate); });

    connect(ui->auth, &QComboBox::currentIndexChanged, this, [this] {
        updateControls();
        if (form) form->refresh();
        if (editor_state_changed) editor_state_changed();
    });
    // The outer Port follows the transport while it still holds the previous transport's default.
    connect(ui->transport, &QComboBox::currentIndexChanged, this, [this] {
        const auto previous = QString::number(Configs::ikev2::DefaultPort(lastTransport));
        if (get_edit_text_serverPort && set_edit_text_serverPort && get_edit_text_serverPort().trimmed() == previous) {
            set_edit_text_serverPort(QString::number(Configs::ikev2::DefaultPort(transport())));
        }
        lastTransport = transport();
        revalidateInput();
    });

    connect(ui->advanced_button, &QPushButton::clicked, this, [=, this] {
        if (ent == nullptr) return;
        auto advanced = new EditIKEv2Advanced(this, ent, [this](Configs::ikev2 &outbound) { saveInto(outbound); });
        advanced->setAttribute(Qt::WA_DeleteOnClose);
        connect(advanced, &QDialog::accepted, this, [this] {
            revalidateInput();
            if (editor_state_changed) editor_state_changed();
        });
        advanced->show();
    });
}

EditIKEv2::~EditIKEv2() {
    delete ui;
}

void EditIKEv2::editPem(QPushButton *button, const QString &title, Configs::Pem::Kind kind, QStringList &target) {
    if (!EditPemText(this, title, kind, target)) return;
    if (editor_cache_updated) editor_cache_updated();
    else button->setText(target.isEmpty() ? tr("Not set") : tr("Already set"));
    revalidateInput();
}

QList<QPair<QPushButton *, QString>> EditIKEv2::get_editor_cached() {
    return {
        {ui->certificate, CACHE.certificate.join("\n")},
        {ui->client_certificate, CACHE.clientCertificate.join("\n")},
        {ui->client_key, CACHE.clientKey.join("\n")},
        {ui->eap_certificate, CACHE.eapCertificate.join("\n")},
    };
}

QString EditIKEv2::transport() const {
    return ui->transport->currentData().toString();
}

QString EditIKEv2::auth() const {
    return ui->auth->currentData().toString();
}

void EditIKEv2::updateControls() {
    const auto method = auth();
    const bool certificate = method == Configs::kIKEv2AuthCertificate || method == Configs::kIKEv2AuthEapTls;
    const bool eapTls = method == Configs::kIKEv2AuthEapTls;
    const auto setRowVisible = [this](QWidget *field, bool visible) {
        field->setVisible(visible);
        if (auto *label = ui->auth_form->labelForField(field)) label->setVisible(visible);
    };
    setRowVisible(ui->pre_shared_key, method == Configs::kIKEv2AuthPsk);
    setRowVisible(ui->username, method == Configs::kIKEv2AuthEapMschapv2);
    setRowVisible(ui->password, method == Configs::kIKEv2AuthEapMschapv2);
    setRowVisible(ui->eap_identity, eapTls);
    setRowVisible(ui->eap_server_name, eapTls);
    setRowVisible(ui->client_certificate, certificate);
    setRowVisible(ui->client_key, certificate);
    setRowVisible(ui->eap_certificate, eapTls);
}

void EditIKEv2::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->IKEv2();

    const auto selectData = [](QComboBox *combo, const QString &value, const QString &fallback) {
        auto index = combo->findData(value);
        if (index < 0) index = combo->findData(fallback);
        combo->setCurrentIndex(index);
    };
    selectData(ui->transport, outbound->transport.isEmpty() ? QStringLiteral("udp") : outbound->transport, QStringLiteral("udp"));
    lastTransport = transport();
    selectData(ui->auth, outbound->auth, Configs::kIKEv2AuthEapMschapv2);
    selectData(ui->tunnel_dns, outbound->tunnel_dns, Configs::kTunnelDnsPrefer);

    ui->remote_id->setText(outbound->remote_id);
    ui->local_id->setText(outbound->local_id);
    ui->only_advertised_routes->setChecked(outbound->only_advertised_routes);
    ui->pre_shared_key->setText(outbound->pre_shared_key);
    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
    ui->eap_identity->setText(outbound->eap_identity);
    ui->eap_server_name->setText(outbound->eap_server_name);

    CACHE.certificate = outbound->certificate;
    CACHE.clientCertificate = outbound->client_certificate;
    CACHE.clientKey = outbound->client_key;
    CACHE.eapCertificate = outbound->eap_certificate;

    updateControls();
}

bool EditIKEv2::onEnd() {
    saveInto(*ent->IKEv2());
    return true;
}

void EditIKEv2::saveInto(Configs::ikev2 &outbound) const {
    const auto method = auth();
    const bool psk = method == Configs::kIKEv2AuthPsk;
    const bool mschapv2 = method == Configs::kIKEv2AuthEapMschapv2;
    const bool certificate = method == Configs::kIKEv2AuthCertificate || method == Configs::kIKEv2AuthEapTls;
    const bool eapTls = method == Configs::kIKEv2AuthEapTls;

    outbound.transport = transport() == "udp" ? QString() : transport();
    outbound.auth = method;
    outbound.remote_id = ui->remote_id->text().trimmed();
    outbound.local_id = ui->local_id->text().trimmed();
    outbound.certificate = CACHE.certificate;
    outbound.only_advertised_routes = ui->only_advertised_routes->isChecked();
    outbound.tunnel_dns = ui->tunnel_dns->currentData().toString();

    outbound.pre_shared_key = psk ? ui->pre_shared_key->text() : QString();
    outbound.username = mschapv2 ? ui->username->text().trimmed() : QString();
    outbound.password = mschapv2 ? ui->password->text() : QString();
    outbound.client_certificate = certificate ? CACHE.clientCertificate : QStringList();
    outbound.client_key = certificate ? CACHE.clientKey : QStringList();
    outbound.eap_identity = eapTls ? ui->eap_identity->text().trimmed() : QString();
    outbound.eap_server_name = eapTls ? ui->eap_server_name->text().trimmed() : QString();
    outbound.eap_certificate = eapTls ? CACHE.eapCertificate : QStringList();
}

std::shared_ptr<Configs::ikev2> EditIKEv2::withInput() const {
    auto outbound = ent->IKEv2()->DetachedCopy();
    saveInto(*outbound);
    return outbound;
}

void EditIKEv2::revalidateInput() {
    if (!form) return;
    for (auto *widget: std::as_const(checkedWidgets)) form->revalidate(widget);
}

void EditIKEv2::bindValidation(Validation::Form &form) {
    using namespace Validation;
    using namespace Configs::Checks;
    using Check = std::function<QString(const Configs::ikev2 &)>;
    this->form = &form;
    form.bind(ui->remote_id, IKEv2Identity, this);
    form.bind(ui->local_id, IKEv2Identity, this);
    form.bind(ui->pre_shared_key, Rules::Required(), this).raw();
    form.bind(ui->username, Rules::Required(), this);
    form.bind(ui->password, Rules::Required(), this).raw();
    form.bind(ui->eap_server_name, ServerName, this);

    const auto rule = [this, &form](const QList<QWidget *> &participants, const Check &check) {
        form.addRule(participants, [this, check] { return check(*withInput()); }, this);
        for (auto *widget: participants) {
            if (!checkedWidgets.contains(widget)) checkedWidgets << widget;
        }
    };
    rule({ui->certificate}, [](const Configs::ikev2 &o) { return PemCertificates(o.certificate); });
    rule({ui->client_certificate}, [](const Configs::ikev2 &o) {
        return o.client_certificate.isEmpty() ? QCoreApplication::translate("Validation", "Add the client certificate.") : PemCertificates(o.client_certificate);
    });
    rule({ui->client_key}, [](const Configs::ikev2 &o) {
        return o.client_key.isEmpty() ? QCoreApplication::translate("Validation", "Add the client key.") : PemPrivateKey(o.client_key);
    });
    rule({ui->eap_certificate}, [](const Configs::ikev2 &o) { return PemCertificates(o.eap_certificate); });
    // The Advanced dialog's values are already applied to the profile, so an imported conflict surfaces here.
    form.addRule({ui->advanced_button}, [this] {
        static const QStringList advanced = {"nat_traversal_port", "tcp_fallback_port", "ike_proposals", "esp_proposals",
                                             "post_quantum", "mtu", "dpd_interval", "ike_lifetime", "child_lifetime"};
        Issues issues;
        withInput()->Validate(issues);
        for (const auto &issue: std::as_const(issues)) {
            if (issue.severity == Severity::Error && advanced.contains(issue.field)) return tr("Advanced: %1").arg(issue.message);
        }
        return QString();
    }, this);
    checkedWidgets << ui->advanced_button;
}

bool EditIKEv2::serverPortOptional() {
    return true;
}
