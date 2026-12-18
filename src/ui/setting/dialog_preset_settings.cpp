#include "include/ui/setting/dialog_preset_settings.h"

#include "include/ui/utils/GuiUtils.hpp"
#include "include/global/Configs.hpp"
#include "include/global/Validation.hpp"
#include "include/configs/common/Outbound.h"
#include "include/configs/common/QUICFields.h"
#include "include/engine/services/SettingsService.h"
#include "include/ui/utils/ValidationForm.h"

#include <QRegularExpression>
#include <QScreen>
#include <QScrollBar>
#include <QValidator>

namespace {
    // 0 means "keep the core default" and is omitted from the config, so show it as blank.
    void LoadOptionalInt(QLineEdit *edit, const int value, QObject *parent) {
        edit->setText(value > 0 ? Int2String(value) : "");
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression("^[0-9]+$"), parent));
    }
}

DialogPresetSettings::DialogPresetSettings(QWidget *parent) : QDialog(parent), ui(new Ui::DialogPresetSettings) {
    snapshot_ = *Configs::dataManager->settingsRepo;
    ui->setupUi(this);
    ADD_ASTERISK(this);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);

    ui->mux_singbox->setSettings(Configs::MuxSettings::Preset());
    S_LOAD_BOOL(mux_default_on)
    ui->mux_xray->setSettings(Configs::XrayMuxSettings::Preset());
    ui->xray_default_mux->setChecked(snapshot_.xray_mux_default_on);

    ui->fragment_implementation->addItems({"built-in", "custom"});
    S_LOAD_COMBO_STRING(fragment_implementation)
    S_LOAD_STRING(fragment_size)
    S_LOAD_STRING(fragment_sleep)
    AddTlsFragmentItems(ui->fragment_default_method);
    ui->fragment_default_method->setCurrentIndex(qMax(0, ui->fragment_default_method->findData(snapshot_.fragment_default_method)));
    S_LOAD_BOOL(tls_tricks_default_on)
    ui->fragment_size->setValidator(new QRegularExpressionValidator(QRegularExpression("^[0-9]+(-[0-9]+)?$"), this));
    ui->fragment_sleep->setValidator(new QRegularExpressionValidator(QRegularExpression("^[0-9]+(-[0-9]+)?$"), this));
    auto syncFragParams = [this](const QString &impl) {
        bool custom = impl == "custom";
        ui->fragment_size->setEnabled(custom);
        ui->fragment_sleep->setEnabled(custom);
        ui->fragment_size_l->setEnabled(custom);
        ui->fragment_sleep_l->setEnabled(custom);
    };
    connect(ui->fragment_implementation, &QComboBox::currentTextChanged, this, syncFragParams);
    syncFragParams(ui->fragment_implementation->currentText());
    ui->utlsFingerprint->addItems(Configs::tlsFingerprints);
    ui->utlsFingerprint->setCurrentText(snapshot_.utlsFingerprint);
    // a non-editable combo drops setCurrentText while it holds no items
    ui->tls_spoof_method->addItems(Configs::tlsSpoofMethods);
    S_LOAD_STRING(tls_spoof)
    S_LOAD_COMBO_STRING(tls_spoof_method)
    S_LOAD_BOOL(tls_spoof_default_on)
    auto syncSpoofFields = [this](const QString &sni) {
        ui->tls_spoof_method->setEnabled(!sni.isEmpty());
        ui->tls_spoof_method_l->setEnabled(!sni.isEmpty());
        ui->tls_spoof_default_on->setEnabled(!sni.isEmpty());
    };
    connect(ui->tls_spoof, &QLineEdit::textChanged, this, syncSpoofFields);
    syncSpoofFields(ui->tls_spoof->text());

    S_LOAD_STRING(h2_idle_timeout)
    S_LOAD_STRING(h2_keep_alive_period)
    S_LOAD_STRING(h2_stream_receive_window)
    S_LOAD_STRING(h2_connection_receive_window)
    LoadOptionalInt(ui->h2_max_concurrent_streams, snapshot_.h2_max_concurrent_streams, this);
    LoadOptionalInt(ui->quic_initial_packet_size, snapshot_.quic_initial_packet_size, this);
    S_LOAD_BOOL(quic_disable_path_mtu_discovery)

    using namespace Validation;
    const auto boxLabel = [](const QGroupBox *box, const QLabel *label) { return QStringLiteral("%1 %2").arg(box->title(), label->text()); };
    ui->mux_singbox->bindValidation(form, ui->mux_singbox_box->title());
    ui->mux_xray->bindValidation(form, ui->mux_xray_box->title());
    const QString fragmentSizeLabel = boxLabel(ui->tls_fragment_box, ui->fragment_size_l);
    form->bind(ui->fragment_size, Configs::Checks::TlsFragmentSize).label(fragmentSizeLabel);
    form->bind(ui->fragment_size, Configs::Checks::TlsFragmentSizeLarge).label(fragmentSizeLabel).warning();
    form->bind(ui->fragment_sleep, Configs::Checks::TlsFragmentSleep).label(boxLabel(ui->tls_fragment_box, ui->fragment_sleep_l));
    form->bind(ui->utlsFingerprint, Rules::OneOf(Configs::tlsFingerprints)).label(ui->utlsFingerprint_l->text());
    form->bind(ui->tls_spoof, Rules::Host(Empty::Allowed)).label(ui->tls_spoof_l->text()).warning();
    form->bind(ui->h2_idle_timeout, Rules::Duration());
    form->bind(ui->h2_keep_alive_period, Rules::Duration());
    form->bind(ui->h2_stream_receive_window, Rules::MemoryBytes(true));
    form->bind(ui->h2_connection_receive_window, Rules::MemoryBytes(true));
    form->bind(ui->quic_initial_packet_size, Configs::Checks::QuicInitialPacketSize);
    form->markAll();

    ensurePolished();
    int contentsHeight = 0;
    for (QScrollArea *scroll : {ui->mux_scroll, ui->tls_scroll, ui->h2_quic_scroll}) {
        QWidget *contents = scroll->widget();
        scroll->setFocusPolicy(Qt::NoFocus);
        // The tab pane shows through, as it did before the pages scrolled.
        scroll->viewport()->setAutoFillBackground(false);
        contents->setAutoFillBackground(false);
        // Nested layouts keep stale size hints until activated.
        for (auto *nested : contents->findChildren<QLayout *>()) nested->activate();
        const int frame = 2 * scroll->frameWidth();
        scroll->setMinimumWidth(contents->minimumSizeHint().width() + scroll->verticalScrollBar()->sizeHint().width() + frame);
        contentsHeight = qMax(contentsHeight, contents->sizeHint().height() + frame);
    }
    // QScrollArea::sizeHint() caps the height at 24 font heights, so add what the tallest tab still lacks.
    int pagesHeight = 0;
    for (int i = 0; i < ui->tabWidget->count(); ++i) pagesHeight = qMax(pagesHeight, ui->tabWidget->widget(i)->sizeHint().height());

    QSize want = sizeHint() + QSize(0, qMax(0, contentsHeight - pagesHeight));
    if (const QScreen *scr = parent ? parent->screen() : screen()) {
        const QRect avail = scr->availableGeometry();
        want = want.boundedTo(QSize(avail.width() - 24, avail.height() - 72));
    }
    resize(want);
}

DialogPresetSettings::~DialogPresetSettings() {
    delete ui;
}

void DialogPresetSettings::accept() {
    if (!form->validateAll()) return;
    Configs::SettingsValues proposed = snapshot_;
    ui->mux_singbox->settings().SaveAsPreset(proposed);
    S_SAVE_BOOL(mux_default_on)
    ui->mux_xray->settings().SaveAsPreset(proposed);
    proposed.xray_mux_default_on = ui->xray_default_mux->isChecked();

    S_SAVE_COMBO_STRING(fragment_implementation)
    proposed.fragment_size = ui->fragment_size->text().trimmed();
    proposed.fragment_sleep = ui->fragment_sleep->text().trimmed();
    proposed.fragment_default_method = ui->fragment_default_method->currentData().toString();
    S_SAVE_BOOL(tls_tricks_default_on)
    proposed.utlsFingerprint = ui->utlsFingerprint->currentText().trimmed();
    proposed.tls_spoof = ui->tls_spoof->text().trimmed();
    S_SAVE_COMBO_STRING(tls_spoof_method)
    S_SAVE_BOOL(tls_spoof_default_on)

    proposed.h2_idle_timeout = ui->h2_idle_timeout->text().trimmed();
    proposed.h2_keep_alive_period = ui->h2_keep_alive_period->text().trimmed();
    proposed.h2_stream_receive_window = ui->h2_stream_receive_window->text().trimmed();
    proposed.h2_connection_receive_window = ui->h2_connection_receive_window->text().trimmed();
    S_SAVE_INT(h2_max_concurrent_streams)
    S_SAVE_INT(quic_initial_packet_size)
    S_SAVE_BOOL(quic_disable_path_mtu_discovery)

    if (const auto error = Engine::SettingsService::ApplyEdit(snapshot_, proposed, {.interactive = true})) {
        MessageBoxWarning(windowTitle(), SettingsApplyErrorText(*error));
        return;
    }
    QDialog::accept();
}
