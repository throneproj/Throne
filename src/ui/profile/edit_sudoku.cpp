#include "include/ui/profile/edit_sudoku.h"

#include <QComboBox>
#include <QLocale>

#include "include/configs/common/utils.h"
#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/ValidationForm.h"

EditSudoku::EditSudoku(QWidget *parent) : QWidget(parent), ui(new Ui::EditSudoku) {
    ui->setupUi(this);
    ui->table_type->addItems(Configs::sudokuTableTypes);
    ui->connections->setValidator(QRegExpValidator_Number);
    const auto changed = [this] {
        if (editor_state_changed) editor_state_changed();
    };
    connect(ui->udp_mode, &QComboBox::currentIndexChanged, this, changed);
    connect(ui->http_mask, &QCheckBox::toggled, this, [this, changed](bool on) {
        ui->http_mask_host_l->setEnabled(on);
        ui->http_mask_host->setEnabled(on);
        changed();
    });
    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, changed);
}

EditSudoku::~EditSudoku() {
    delete ui;
}

void EditSudoku::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->Sudoku();

    ui->private_key->setText(outbound->private_key);
    ui->server_public_key->setText(outbound->server_public_key);
    ui->udp_mode->setCurrentIndex(qMax<qsizetype>(0, Configs::sudokuUdpModes.indexOf(outbound->udp_mode)));
    ui->http_mask->setChecked(outbound->http_mask);
    ui->http_mask_host->setText(outbound->http_mask_host);
    ui->http_mask_host_l->setEnabled(outbound->http_mask);
    ui->http_mask_host->setEnabled(outbound->http_mask);
    ui->connections->setText(QString::number(outbound->connections));
    ui->padding_rate->setText(QString::number(outbound->padding_rate, 'g', QLocale::FloatingPointShortest));
    ui->table_type->setCurrentText(outbound->table_type);
    ui->advanced_toggle->setChecked(outbound->connections != 2 || outbound->padding_rate != 0 || ui->table_type->currentIndex() != 0);
}

bool EditSudoku::onEnd() {
    auto outbound = this->ent->Sudoku();

    outbound->private_key = ui->private_key->text().trimmed();
    outbound->server_public_key = ui->server_public_key->text().trimmed();
    outbound->udp_mode = udpMode();
    outbound->http_mask = ui->http_mask->isChecked();
    outbound->http_mask_host = ui->http_mask_host->text().trimmed();
    const auto connections = ui->connections->text().trimmed();
    outbound->connections = connections.isEmpty() ? 2 : connections.toInt();
    outbound->padding_rate = ui->padding_rate->text().trimmed().toDouble();
    outbound->table_type = ui->table_type->currentText();

    return true;
}

QString EditSudoku::udpMode() const {
    return Configs::sudokuUdpModes.value(ui->udp_mode->currentIndex(), Configs::kSudokuUdpOn);
}

bool EditSudoku::usesQuic() {
    return udpMode() == Configs::kSudokuUdpForce;
}

bool EditSudoku::usesTls() {
    return ui->http_mask->isChecked();
}

void EditSudoku::bindValidation(Validation::Form &form) {
    form.bind(ui->private_key, Validation::Rules::Base64Key(32, true, false), this);
    form.bind(ui->server_public_key, Validation::Rules::Base64Key(32, true, false), this);
    form.bind(ui->http_mask_host, [](const QString &text) { return Configs::Checks::HostHeader(text, false); }, this);
    form.bind(ui->connections, Validation::Rules::Int(1, Configs::kSudokuMaxConnections), this);
    form.bind(ui->padding_rate, Configs::Checks::SudokuPaddingRate, this);
    // The outer dialog's TLS combo is saved only after this editor.
    auto *dialog = get_edit_dialog ? get_edit_dialog() : nullptr;
    auto *security = dialog != nullptr ? dialog->findChild<QComboBox *>("security") : nullptr;
    QList<QWidget *> participants = {ui->udp_mode, ui->http_mask};
    if (security != nullptr) participants << security;
    form.addRule(participants, [this, security] {
        const bool tls = security != nullptr ? security->currentText() == "tls" : ent->Sudoku()->tls->enabled;
        return Configs::Checks::SudokuForceTls(udpMode(), ui->http_mask->isChecked(), tls);
    }, this);
    form.addSection(ui->advanced_toggle, ui->advanced_box);
}
