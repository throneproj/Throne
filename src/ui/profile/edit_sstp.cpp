#include "include/ui/profile/edit_sstp.h"

#include <QCoreApplication>
#include <QInputDialog>

#include "include/ui/profile/edit_sstp_advanced.h"
#include "include/configs/common/utils.h"
#include "include/ui/utils/ValidationForm.h"

EditSSTP::EditSSTP(QWidget *parent) : QWidget(parent), ui(new Ui::EditSSTP) {
    ui->setupUi(this);

    ui->tunnel_dns->addItem(tr("None"), QString(Configs::kTunnelDnsNone));
    ui->tunnel_dns->addItem(tr("Prefer"), QString(Configs::kTunnelDnsPrefer));
    ui->tunnel_dns->addItem(tr("Strict"), QString(Configs::kTunnelDnsStrict));

    connect(ui->client_certificate, &QPushButton::clicked, this,
            [=, this] { editPem(ui->client_certificate, tr("Client Certificate"), CACHE.clientCertificate); });
    connect(ui->client_key, &QPushButton::clicked, this,
            [=, this] { editPem(ui->client_key, tr("Client Key"), CACHE.clientKey); });
    // The sign-in methods chosen in Advanced depend on which credentials are filled in.
    for (auto *edit: {ui->username, ui->password}) {
        connect(edit, &QLineEdit::textChanged, this, [this] {
            if (form) form->revalidate(ui->advanced_button);
        });
    }

    connect(ui->advanced_button, &QPushButton::clicked, this, [=, this] {
        if (ent == nullptr) return;
        auto advanced = new EditSSTPAdvanced(this, ent, [this](Configs::sstp &outbound) { saveInto(outbound); });
        advanced->setAttribute(Qt::WA_DeleteOnClose);
        connect(advanced, &QDialog::accepted, this, [this] {
            revalidateInput();
            if (editor_state_changed) editor_state_changed();
        });
        advanced->show();
    });
}

EditSSTP::~EditSSTP() {
    delete ui;
}

void EditSSTP::editPem(QPushButton *button, const QString &title, QStringList &target) {
    bool ok;
    auto txt = QInputDialog::getMultiLineText(this, title, "", target.join("\n"), &ok);
    if (!ok) return;
    target = txt.split("\n", Qt::SkipEmptyParts);
    if (editor_cache_updated) editor_cache_updated();
    else button->setText(target.isEmpty() ? tr("Not set") : tr("Already set"));
    revalidateInput();
}

QList<QPair<QPushButton *, QString>> EditSSTP::get_editor_cached() {
    return {
        {ui->client_certificate, CACHE.clientCertificate.join("\n")},
        {ui->client_key, CACHE.clientKey.join("\n")},
    };
}

void EditSSTP::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->SSTP();

    auto index = ui->tunnel_dns->findData(outbound->tunnel_dns);
    if (index < 0) index = ui->tunnel_dns->findData(QString(Configs::kTunnelDnsPrefer));
    ui->tunnel_dns->setCurrentIndex(index);

    ui->host->setText(outbound->host);
    ui->only_advertised_routes->setChecked(outbound->only_advertised_routes);
    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
    ui->identity->setText(outbound->identity);

    CACHE.clientCertificate = outbound->client_certificate;
    CACHE.clientKey = outbound->client_key;
}

bool EditSSTP::onEnd() {
    saveInto(*ent->SSTP());
    return true;
}

void EditSSTP::saveInto(Configs::sstp &outbound) const {
    outbound.host = ui->host->text().trimmed();
    outbound.only_advertised_routes = ui->only_advertised_routes->isChecked();
    outbound.tunnel_dns = ui->tunnel_dns->currentData().toString();
    outbound.username = ui->username->text().trimmed();
    outbound.password = ui->password->text();
    outbound.identity = ui->identity->text().trimmed();
    outbound.client_certificate = CACHE.clientCertificate;
    outbound.client_key = CACHE.clientKey;
}

std::shared_ptr<Configs::sstp> EditSSTP::withInput() const {
    auto outbound = ent->SSTP()->DetachedCopy();
    saveInto(*outbound);
    return outbound;
}

void EditSSTP::revalidateInput() {
    if (!form) return;
    for (auto *widget: std::as_const(checkedWidgets)) form->revalidate(widget);
}

void EditSSTP::bindValidation(Validation::Form &form) {
    using namespace Validation;
    using namespace Configs::Checks;
    using Check = std::function<QString(const Configs::sstp &)>;
    this->form = &form;
    form.bind(ui->host, [](const QString &text) { return HostHeader(text, false); }, this);

    const auto rule = [this, &form](const QList<QWidget *> &participants, const Check &check) {
        form.addRule(participants, [this, check] { return check(*withInput()); }, this);
        for (auto *widget: participants) {
            if (!checkedWidgets.contains(widget)) checkedWidgets << widget;
        }
    };
    // A client certificate alone signs in through EAP-TLS.
    rule({ui->username}, [](const Configs::sstp &o) {
        return o.client_certificate.isEmpty() && o.username.isEmpty() ? QCoreApplication::translate("Validation", "Enter the username.") : QString();
    });
    rule({ui->password}, [](const Configs::sstp &o) {
        return o.client_certificate.isEmpty() && o.password.isEmpty() ? QCoreApplication::translate("Validation", "Enter the password.") : QString();
    });
    rule({ui->client_certificate}, [](const Configs::sstp &o) { return PemCertificates(o.client_certificate); });
    rule({ui->client_key}, [](const Configs::sstp &o) {
        if (auto message = PemPrivateKey(o.client_key); !message.isEmpty()) return message;
        return ClientCertificatePair(!o.client_certificate.isEmpty(), !o.client_key.isEmpty());
    });
    // The Advanced dialog's values are already applied to the profile, so an imported conflict surfaces here.
    form.addRule({ui->advanced_button}, [this] {
        static const QStringList advanced = {"mtu", "auth_methods", "eap_tls.server_name", "eap_tls.certificate"};
        Issues issues;
        withInput()->Validate(issues);
        for (const auto &issue: std::as_const(issues)) {
            if (issue.severity == Severity::Error && advanced.contains(issue.field)) return tr("Advanced: %1").arg(issue.message);
        }
        return QString();
    }, this);
    checkedWidgets << ui->advanced_button;
}
