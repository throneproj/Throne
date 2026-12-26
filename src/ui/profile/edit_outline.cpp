#include "include/ui/profile/edit_outline.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

#include "include/configs/outbounds/outline.h"
#include "include/ui/utils/ValidationForm.h"

EditOutline::EditOutline(QWidget *parent) : QWidget(parent),
                                            ui(new Ui::EditOutline) {
    ui->setupUi(this);
    ui->method->addItems(Configs::outlineMethods);
    for (const auto &network : Configs::outlineNetworks) {
        ui->network->addItem(network.isEmpty() ? QString() : network.toUpper(), network);
    }
    ui->transport_config->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    summaryTimer_ = new QTimer(this);
    summaryTimer_->setSingleShot(true);
    summaryTimer_->setInterval(150);
    connect(summaryTimer_, &QTimer::timeout, this, &EditOutline::notifySummaryIfChanged);
    connect(ui->transport_config, &QPlainTextEdit::textChanged, this, [this] {
        if (isTransportMode()) summaryTimer_->start();
    });

    auto *prefix_menu = new QMenu(ui->prefix_presets);
    ui->prefix_presets->setMenu(prefix_menu);
    connect(prefix_menu->addAction(QStringLiteral("HTTP POST")), &QAction::triggered, this, [this] {
        ui->prefix->setText(QStringLiteral("POST "));
    });
    connect(prefix_menu->addAction(QStringLiteral("HTTP GET")), &QAction::triggered, this, [this] {
        ui->prefix->setText(QStringLiteral("GET / "));
    });
    connect(prefix_menu->addAction(QStringLiteral("TLS ClientHello")), &QAction::triggered, this, [this] {
        ui->prefix->setText(QStringLiteral("\\x16\\x03\\x01\\x00\\xa8\\x01\\x01"));
    });
    connect(prefix_menu->addAction(QStringLiteral("DNS Query")), &QAction::triggered, this, [this] {
        ui->prefix->setText(QStringLiteral("\\x05\\xdc\\x5f\\xe0\\x01\\x20"));
    });
    connect(prefix_menu->addAction(tr("None")), &QAction::triggered, this, [this] {
        ui->prefix->clear();
    });

    auto *example_menu = new QMenu(ui->insert_example);
    ui->insert_example->setMenu(example_menu);
    connect(example_menu->addAction(tr("Shadowsocks over WebSocket (WSS)")), &QAction::triggered, this, [this] {
        ui->transport_config->setPlainText(R"YAML(transport:
  $type: tcpudp
  tcp:
    $type: shadowsocks
    cipher: chacha20-ietf-poly1305
    secret: SECRET
    endpoint:
      $type: websocket
      url: wss://example.com/tcp
  udp:
    $type: shadowsocks
    cipher: chacha20-ietf-poly1305
    secret: SECRET
    endpoint:
      $type: websocket
      url: wss://example.com/udp
)YAML");
        summaryTimer_->stop();
        notifySummaryIfChanged();
    });
    connect(example_menu->addAction(tr("TCP/UDP Custom Prefix YAML")), &QAction::triggered, this, [this] {
        ui->transport_config->setPlainText(R"YAML(transport:
  $type: tcpudp
  tcp: &shared
    $type: shadowsocks
    endpoint: example.com:8388
    cipher: chacha20-ietf-poly1305
    secret: SECRET
    prefix: "POST "
  udp: *shared
)YAML");
        summaryTimer_->stop();
        notifySummaryIfChanged();
    });
    connect(example_menu->addAction(tr("TLS Fragment + Split Pipeline")), &QAction::triggered, this, [this] {
        ui->transport_config->setPlainText(QStringLiteral("ss://chacha20-ietf-poly1305:SECRET@example.com:8388|split:2|tlsfrag:1"));
        summaryTimer_->stop();
        notifySummaryIfChanged();
    });

    connect(ui->mode, &QComboBox::currentIndexChanged, this, [this] {
        summaryTimer_->stop();
        updateMode();
        lastLockedAddress_ = lockedAddressText();
        if (editor_state_changed) editor_state_changed();
    });
    updateMode();
}

EditOutline::~EditOutline() {
    delete ui;
}

bool EditOutline::isTransportMode() const {
    return ui->mode->currentIndex() == 1;
}

void EditOutline::updateMode() {
    const bool transport = isTransportMode();
    // Hide the outgoing widgets before showing the incoming ones, so the layout
    // never momentarily holds both the basic rows and the 270px transport page.
    if (transport) {
        ui->method_l->setVisible(false);
        ui->method->setVisible(false);
        ui->password_l->setVisible(false);
        ui->password->setVisible(false);
        ui->prefix_l->setVisible(false);
        ui->prefix_wrap->setVisible(false);
        ui->network_l->setVisible(false);
        ui->network->setVisible(false);
        ui->transport_page->setVisible(true);
    } else {
        ui->transport_page->setVisible(false);
        ui->method_l->setVisible(true);
        ui->method->setVisible(true);
        ui->password_l->setVisible(true);
        ui->password->setVisible(true);
        ui->prefix_l->setVisible(true);
        ui->prefix_wrap->setVisible(true);
        ui->network_l->setVisible(true);
        ui->network->setVisible(true);
    }
}

void EditOutline::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->Outline();

    ui->mode->setCurrentIndex(outbound->use_transport_config ? 1 : 0);
    ui->method->setCurrentText(outbound->method);
    ui->password->setText(outbound->password);
    ui->prefix->setText(Configs::FormatOutlinePrefixForEdit(outbound->prefix));
    const int networkIndex = ui->network->findData(outbound->network);
    ui->network->setCurrentIndex(networkIndex >= 0 ? networkIndex : 0);
    ui->transport_config->setPlainText(outbound->transport_config);
    summaryTimer_->stop();
    updateMode();
    lastLockedAddress_ = lockedAddressText();
}

bool EditOutline::onEnd() {
    auto outbound = this->ent->Outline();
    const bool transport = isTransportMode();

    // Validate before mutating, so a refused Save never leaves half-written fields behind.
    QString error;
    QByteArray parsedPrefix;
    if (transport) {
        if (auto message = Configs::Checks::OutlineTransportConfig(ui->transport_config->toPlainText()); !message.isEmpty()) {
            QMessageBox::warning(this, tr("Outline"), message);
            return false;
        }
    } else if (!Configs::ParseOutlinePrefixFromEdit(ui->prefix->text(), parsedPrefix, &error)) {
        QMessageBox::warning(this, tr("Outline"), error);
        return false;
    }

    // Basic fields and the transport editor keep their values while hidden, so writing every widget preserves the inactive mode.
    outbound->use_transport_config = transport;
    outbound->transport_config = ui->transport_config->toPlainText();
    outbound->method = ui->method->currentText().trimmed();
    outbound->password = ui->password->text();
    outbound->network = ui->network->currentData().toString();
    if (transport) {
        // The prefix field is hidden in transport mode: adopt it only when it parses, and never fail
        // the Save over it: an unparsable hidden value keeps the previous prefix untouched.
        QByteArray hiddenPrefix;
        QString hiddenError;
        if (Configs::ParseOutlinePrefixFromEdit(ui->prefix->text(), hiddenPrefix, &hiddenError))
            outbound->prefix = hiddenPrefix;
    } else {
        outbound->prefix = parsedPrefix;
    }

    return true;
}

bool EditOutline::locksServerAddress() {
    return isTransportMode();
}

QString EditOutline::lockedAddressText() {
    if (!isTransportMode()) return QString();
    const QString summary = Configs::ExtractOutlineTransportSummary(ui->transport_config->toPlainText());
    return summary.isEmpty() ? tr("Transport config") : summary;
}

void EditOutline::notifySummaryIfChanged() {
    const QString current = lockedAddressText();
    if (current == lastLockedAddress_) return;
    lastLockedAddress_ = current;
    if (editor_state_changed) editor_state_changed();
}

bool EditOutline::serverAddressOptional() {
    return isTransportMode();
}

bool EditOutline::serverPortOptional() {
    return isTransportMode();
}

void EditOutline::bindValidation(Validation::Form &form) {
    form.bind(ui->method, Validation::Rules::OneOf(Configs::outlineMethods, Validation::Empty::Required), this)
        .when([this] { return !isTransportMode(); });
    form.addRule({ui->password, ui->method}, [this] {
        if (isTransportMode()) return QString();
        return Configs::Checks::OutlinePassword(ui->password->text());
    }, this);
    form.addRule({ui->prefix, ui->method}, [this] {
        if (isTransportMode()) return QString();
        return Configs::Checks::OutlinePrefix(ui->method->currentText().trimmed(), ui->prefix->text());
    }, this);
    form.addRule({ui->transport_config}, [this] {
        if (!isTransportMode()) return QString();
        return Configs::Checks::OutlineTransportConfig(ui->transport_config->toPlainText());
    }, this);
}
