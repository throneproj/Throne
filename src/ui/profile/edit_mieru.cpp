#include "include/ui/profile/edit_mieru.h"

#include <QMenu>

#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/ValidationForm.h"

EditMieru::EditMieru(QWidget *parent) : QWidget(parent), ui(new Ui::EditMieru) {
    ui->setupUi(this);
    ui->transport->addItems(Configs::mieruTransports);
    ui->multiplexing->addItems(Configs::mieruMultiplexing);
    ui->handshake_mode->addItems(Configs::mieruHandshakeModes);
    ui->mtu->setValidator(QRegExpValidator_Number);
    // Server Ports decide whether the outer Port is required.
    connect(ui->server_ports, &QLineEdit::editingFinished, this, [this] {
        if (editor_state_changed) editor_state_changed();
    });
    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, [this] {
        if (editor_state_changed) editor_state_changed();
    });

    auto *presets = new QMenu(this);
    presets->setToolTipsVisible(true);
    // Presets set only their own fields, so they combine with each other and with a pasted pattern.
    const auto addPreset = [this, presets](const QString &text, const QString &tip, const QString &pattern) {
        auto *action = presets->addAction(text);
        action->setToolTip(tip);
        connect(action, &QAction::triggered, this, [this, pattern] {
            ui->traffic_pattern->setText(Configs::MieruMergeTrafficPattern(ui->traffic_pattern->text(), pattern));
        });
    };
    addPreset(tr("Fixed Nonce (Mobile DPI)"), tr("For DPI that drops new sessions, as on Russian mobile networks."), Configs::mieruHttpNoncePattern);
    addPreset(tr("Fragment First Packet"), tr("Splits each connection's first packet, for DPI that inspects it."), Configs::mieruFirstPacketFragmentPattern);
    ui->traffic_pattern_preset->setMenu(presets);
    ui->traffic_pattern_preset->setPopupMode(QToolButton::InstantPopup);
}

EditMieru::~EditMieru() {
    delete ui;
}

void EditMieru::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->Mieru();

    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
    ui->transport->setCurrentText(outbound->transport.isEmpty() ? "TCP" : outbound->transport);
    ui->multiplexing->setCurrentText(outbound->multiplexing);
    ui->handshake_mode->setCurrentText(outbound->handshake_mode);
    ui->mtu->setText(outbound->mtu != 0 ? QString::number(outbound->mtu) : QString());
    ui->traffic_pattern->setText(outbound->traffic_pattern);
    const auto ports = Validation::Items(outbound->server_ports, Validation::Split::Comma) + Validation::Items(outbound->port_bindings, Validation::Split::Comma);
    ui->server_ports->setText(ports.join(","));
    ui->advanced_toggle->setChecked(!outbound->multiplexing.isEmpty() || !outbound->handshake_mode.isEmpty() || outbound->mtu != 0 ||
                                    !outbound->traffic_pattern.isEmpty());
}

bool EditMieru::onEnd() {
    auto outbound = this->ent->Mieru();

    outbound->username = ui->username->text().trimmed();
    outbound->password = ui->password->text();
    outbound->transport = ui->transport->currentText().trimmed();
    outbound->multiplexing = ui->multiplexing->currentText().trimmed();
    outbound->handshake_mode = ui->handshake_mode->currentText().trimmed();
    outbound->mtu = ui->mtu->text().trimmed().toInt();
    outbound->traffic_pattern = ui->traffic_pattern->text().trimmed();
    // Plain ranges stay in server_ports; single ports and anything with its own protocol become port bindings.
    QStringList ranges, bindings;
    for (const auto &item : Validation::Items(ui->server_ports->text(), Validation::Split::Comma)) {
        const auto [port, protocol] = Configs::MieruSplitBinding(item);
        if (protocol.isEmpty() && port.contains(u'-')) ranges << port;
        else bindings << (protocol.isEmpty() ? port : port + u'/' + protocol);
    }
    outbound->server_ports = ranges.join(",");
    outbound->port_bindings = bindings.join(",");

    return true;
}

void EditMieru::bindValidation(Validation::Form &form) {
    const Validation::Rule mtu = [](const QString &text) { return Configs::Checks::MieruMtu(text); };
    const Validation::Rule pattern = [](const QString &text) { return Configs::Checks::MieruTrafficPattern(text); };
    form.bind(ui->username, Validation::Rules::Required(), this);
    form.bind(ui->password, Validation::Rules::Required(), this).raw();
    form.bind(ui->server_ports, [](const QString &text) { return Configs::Checks::MieruPortBindings(text); }, this);
    form.bind(ui->mtu, mtu, this);
    form.bind(ui->traffic_pattern, pattern, this);
    Disclosure::CheckCollapsed(form, ui->advanced_toggle, ui->advanced_box,
                               {Disclosure::FieldCheck(ui->mtu, mtu), Disclosure::FieldCheck(ui->traffic_pattern, pattern)}, this);
}

bool EditMieru::serverPortOptional() {
    return !Validation::Items(ui->server_ports->text(), Validation::Split::Comma).isEmpty();
}
