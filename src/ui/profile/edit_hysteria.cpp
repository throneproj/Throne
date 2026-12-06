#include "include/ui/profile/edit_hysteria.h"

#include <limits>
#include <optional>

#include "include/global/Utils.hpp"
#include "include/ui/profile/edit_hysteria_realm.h"
#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/ValidationForm.h"

namespace {
    // Text the field's own rule rejects yields nothing, so cross rules stay quiet about it.
    std::optional<qint64> editHysteriaNumber(const QLineEdit *edit, qint64 max) {
        const QString text = edit->text().trimmed();
        if (text.isEmpty()) return 0;
        const auto value = Validation::ToInt(text);
        if (!value || *value < 0 || *value > max) return std::nullopt;
        return value;
    }
}

EditHysteria::EditHysteria(QWidget *parent)
    : QWidget(parent),
      ui(new Ui::EditHysteria) {
    ui->setupUi(this);

    const auto updateLayout = [this] {
        editHysteriaLayout(ui->protocol_version->currentText(), obfsType());
        if (editor_state_changed) editor_state_changed();
    };
    connect(ui->protocol_version, &QComboBox::currentTextChanged, this, updateLayout);
    connect(ui->obfuscation_type, &QComboBox::currentTextChanged, this, updateLayout);
    connect(ui->realm_enabled, &QCheckBox::toggled, this, updateLayout);
    // Port ranges make the outer Port optional.
    connect(ui->server_ports, &QLineEdit::editingFinished, this, [this] {
        if (editor_state_changed) editor_state_changed();
    });

    connect(ui->realm_options, &QPushButton::clicked, this, [this] {
        if (ent == nullptr) return;
        auto realm = new EditHysteriaRealm(this, ent);
        realm->exec();
        realm->deleteLater();
        if (form) form->revalidate(ui->realm_enabled);
    });

    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, [this] {
        if (editor_state_changed) editor_state_changed();
    });
}

EditHysteria::~EditHysteria() {
    delete ui;
}

void EditHysteria::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = _ent->Hysteria();

    ui->protocol_version->setCurrentText(outbound->protocol_version);
    ui->server_ports->setText(outbound->server_ports.join(","));
    ui->hop_interval->setText(outbound->hop_interval);
    ui->hop_interval_max->setText(outbound->hop_interval_max);
    ui->up_mbps->setText(Int2String(outbound->up_mbps));
    ui->down_mbps->setText(Int2String(outbound->down_mbps));
    ui->obfs->setText(outbound->obfs);
    ui->auth_type->setCurrentText(outbound->auth_type);
    ui->auth->setText(outbound->auth);
    ui->password->setText(outbound->password);
    ui->min_packet_size->setText(Int2String(outbound->min_packet_size));
    ui->max_packet_size->setText(Int2String(outbound->max_packet_size));
    // Without a password no obfs reaches the core, so that opens as None too.
    const auto storedType = outbound->obfs_type.trimmed();
    ui->obfuscation_type->setCurrentIndex(outbound->obfs.isEmpty() || storedType.isEmpty()
                                              ? 0 : qMax(1, ui->obfuscation_type->findText(storedType, Qt::MatchFixedString)));
    ui->bbr_profile->setCurrentText(outbound->bbr_profile);
    ui->disable_chrome_parrot->setChecked(outbound->disable_chrome_parrot);
    ui->realm_enabled->setChecked(outbound->realm_enabled);
    editHysteriaLayout(outbound->protocol_version, obfsType());

    // Only rows this version and obfuscation show count.
    const auto shownSet = [](const QWidget *field, bool set) { return set && !field->isHidden(); };
    ui->advanced_toggle->setChecked(shownSet(ui->hop_interval, !outbound->hop_interval.isEmpty()) ||
                                    shownSet(ui->hop_interval_max, !outbound->hop_interval_max.isEmpty()) ||
                                    shownSet(ui->bbr_profile, ui->bbr_profile->currentIndex() > 0) ||
                                    shownSet(ui->min_packet_size, outbound->min_packet_size != 0) ||
                                    shownSet(ui->max_packet_size, outbound->max_packet_size != 0));
}

bool EditHysteria::onEnd() {
    auto outbound = ent->Hysteria();

    outbound->protocol_version = ui->protocol_version->currentText().trimmed();
    outbound->server_ports = SplitAndTrim(ui->server_ports->text(), ",", false);
    outbound->hop_interval = ui->hop_interval->text().trimmed();
    outbound->hop_interval_max = ui->hop_interval_max->text().trimmed();
    outbound->up_mbps = ui->up_mbps->text().trimmed().toInt();
    outbound->down_mbps = ui->down_mbps->text().trimmed().toInt();
    outbound->obfs = ui->obfs->text();
    outbound->auth_type = ui->auth_type->currentText().trimmed();
    outbound->auth = ui->auth->text();
    outbound->password = ui->password->text();
    outbound->min_packet_size = ui->min_packet_size->text().trimmed().toInt();
    outbound->max_packet_size = ui->max_packet_size->text().trimmed().toInt();
    outbound->obfs_type = obfsType();
    outbound->bbr_profile = ui->bbr_profile->currentText().trimmed();
    outbound->disable_chrome_parrot = ui->disable_chrome_parrot->isChecked();
    outbound->realm_enabled = ui->realm_enabled->isChecked();
    if (outbound->RealmActive()) {
        // The parent dialog copies its address/port over ours next, and the core refuses a realm outbound with a server.
        outbound->server_ports.clear();
        if (set_edit_text_serverAddress) set_edit_text_serverAddress("");
        if (set_edit_text_serverPort) set_edit_text_serverPort("");
    }
    return true;
}

void EditHysteria::bindValidation(Validation::Form &form) {
    using namespace Validation;
    this->form = &form;
    constexpr qint64 kIntMax = std::numeric_limits<int>::max();

    form.bind(ui->server_ports, Rules::List(Split::Comma, Configs::Checks::HysteriaPortItem), this);
    form.bind(ui->server_ports, Rules::List(Split::Comma, Configs::Checks::HysteriaPortItemOrder), this).warning();
    const auto hopInterval = Rules::AllOf({Configs::Checks::HysteriaHopInterval, [this](const QString &text) {
        return Configs::Checks::HysteriaHopMinimum(hopping(), text);
    }});
    const auto hopMaximum = [this] {
        if (!isV2()) return QString();
        return Configs::Checks::HysteriaHopMaximum(hopping(), ui->hop_interval->text(), ui->hop_interval_max->text());
    };
    form.bind(ui->hop_interval, hopInterval, this);
    form.bind(ui->hop_interval_max, Configs::Checks::HysteriaHopInterval, this);
    form.addRule({ui->hop_interval_max, ui->hop_interval}, hopMaximum, this);
    form.addRule({ui->hop_interval_max, ui->hop_interval}, [this] {
        if (!isV2()) return QString();
        return Configs::Checks::HysteriaHopMaximumIgnored(hopping(), ui->hop_interval->text(), ui->hop_interval_max->text());
    }, this, Severity::Warning);

    form.bind(ui->up_mbps, Rules::Int(0, kIntMax), this);
    form.bind(ui->down_mbps, Rules::Int(0, kIntMax), this);
    form.addRule({ui->up_mbps, ui->down_mbps}, [this, kIntMax] {
        const auto up = editHysteriaNumber(ui->up_mbps, kIntMax), down = editHysteriaNumber(ui->down_mbps, kIntMax);
        if (isV2() || !up || !down) return QString();
        return Configs::Checks::HysteriaV1Speed(*up, *down);
    }, this, Severity::Warning);

    form.addRule({ui->auth, ui->auth_type}, [this] {
        return Configs::Checks::HysteriaAuth(ui->auth_type->currentText().trimmed(), ui->auth->text());
    }, this);
    form.addRule({ui->auth, ui->auth_type}, [this] {
        return Configs::Checks::HysteriaAuthType(ui->auth_type->currentText().trimmed(), ui->auth->text());
    }, this, Severity::Warning);

    form.bind(ui->obfs, [this](const QString &text) {
        if (!isV2() || obfsType().isEmpty() || !text.isEmpty()) return QString();
        return tr("Obfuscation needs a password; without one, it is off.");
    }, this).raw().warning();
    const auto packetSize = Rules::Int(0, 2048);
    const auto geckoSizes = [this] {
        // Without a password Build() emits no obfs, so the sizes go unused.
        if (!isV2() || obfsType() != "gecko" || ui->obfs->text().isEmpty()) return QString();
        const auto minSize = editHysteriaNumber(ui->min_packet_size, 2048), maxSize = editHysteriaNumber(ui->max_packet_size, 2048);
        if (!minSize || !maxSize) return QString();
        return Configs::Checks::HysteriaGeckoSizes(*minSize, *maxSize);
    };
    form.bind(ui->min_packet_size, packetSize, this);
    form.bind(ui->max_packet_size, packetSize, this);
    form.addRule({ui->min_packet_size, ui->max_packet_size}, geckoSizes, this);

    Disclosure::CheckCollapsed(form, ui->advanced_toggle, ui->advanced_box, {
        Disclosure::FieldCheck(ui->hop_interval, hopInterval),
        Disclosure::FieldCheck(ui->hop_interval_max, Configs::Checks::HysteriaHopInterval),
        {ui->hop_interval_max, hopMaximum},
        Disclosure::FieldCheck(ui->min_packet_size, packetSize),
        Disclosure::FieldCheck(ui->max_packet_size, packetSize),
        {ui->min_packet_size, geckoSizes},
    }, this);

    // EditHysteriaRealm writes its fields into the profile directly, so this reads them from there.
    form.addRule({ui->realm_enabled}, [this] {
        if (!realmOn() || ent == nullptr) return QString();
        const auto outbound = ent->Hysteria();
        return Configs::Checks::HysteriaRealm(outbound->realm_server_url, outbound->realm_id, outbound->realm_stun_servers,
                                              outbound->realm_port_mapping, outbound->realm_ip_version,
                                              outbound->realm_port_mapping_timeout, outbound->realm_port_mapping_lifetime);
    }, this);
}

bool EditHysteria::locksServerAddress() {
    return realmOn();
}

bool EditHysteria::serverPortOptional() {
    return realmOn() || hopping();
}

bool EditHysteria::serverAddressOptional() {
    return realmOn();
}

bool EditHysteria::isV2() const {
    return ui->protocol_version->currentText() == "2";
}

bool EditHysteria::realmOn() const {
    return isV2() && ui->realm_enabled->isChecked();
}

bool EditHysteria::hopping() const {
    return !realmOn() && !Validation::Items(ui->server_ports->text(), Validation::Split::Comma).isEmpty();
}

// Index 0 is the translated "None"; the others are notr type names.
QString EditHysteria::obfsType() const {
    return ui->obfuscation_type->currentIndex() <= 0 ? QString() : ui->obfuscation_type->currentText().trimmed();
}

void EditHysteria::editHysteriaLayout(const QString& version, const QString& obfs_type) {
    if (version == "1")
    {
        ui->auth_type->setVisible(true);
        ui->auth_type_l->setVisible(true);
        ui->auth->setVisible(true);
        ui->auth_l->setVisible(true);
        ui->obfs->setVisible(true);
        ui->label_5->setVisible(true);
        ui->password->setVisible(false);
        ui->password_l->setVisible(false);
        ui->min_packet_size->setVisible(false);
        ui->min_packet_size_l->setVisible(false);
        ui->max_packet_size->setVisible(false);
        ui->max_packet_size_l->setVisible(false);
        ui->obfuscation_type->setVisible(false);
        ui->obfuscation_type_l->setVisible(false);
        ui->hop_interval_max->setVisible(false);
        ui->hop_interval_max_l->setVisible(false);
        ui->bbr_profile->setVisible(false);
        ui->bbr_profile_l->setVisible(false);
    } else
    {
        ui->auth_type->setVisible(false);
        ui->auth_type_l->setVisible(false);
        ui->auth->setVisible(false);
        ui->auth_l->setVisible(false);
        ui->password->setVisible(true);
        ui->password_l->setVisible(true);
        ui->obfuscation_type->setVisible(true);
        ui->obfuscation_type_l->setVisible(true);
        ui->hop_interval_max->setVisible(true);
        ui->hop_interval_max_l->setVisible(true);
        ui->bbr_profile->setVisible(true);
        ui->bbr_profile_l->setVisible(true);
        const bool obfsOn = !obfs_type.isEmpty();
        ui->obfs->setVisible(obfsOn);
        ui->label_5->setVisible(obfsOn);
        const bool gecko = obfs_type == "gecko";
        ui->min_packet_size->setVisible(gecko);
        ui->min_packet_size_l->setVisible(gecko);
        ui->max_packet_size->setVisible(gecko);
        ui->max_packet_size_l->setVisible(gecko);
    }

    const auto realm = version == "2" && ui->realm_enabled->isChecked();
    ui->disable_chrome_parrot->setVisible(version == "2");
    ui->realm_enabled->setVisible(version == "2");
    // Not gated on `realm`: the realm settings stay editable whether or not realm is switched on.
    ui->realm_options->setVisible(version == "2");

    // realm carries the endpoint itself; port hopping needs a server port range it forbids.
    ui->server_ports->setEnabled(!realm);
    ui->label->setEnabled(!realm);
    ui->hop_interval->setEnabled(!realm);
    ui->label_2->setEnabled(!realm);
    ui->hop_interval_max->setEnabled(!realm);
    ui->hop_interval_max_l->setEnabled(!realm);
}
