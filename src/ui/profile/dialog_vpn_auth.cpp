#include "include/ui/profile/dialog_vpn_auth.h"

#include "include/engine/vpn/VpnAuthController.h"
#include "include/engine/vpn/VpnEndpoints.h"

#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMap>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTimer>
#include <QUrl>

#include <algorithm>

#include "include/global/Utils.hpp"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/NoWheelComboBox.h"

namespace {
    const QColor kVpnAuthErrorColor(0xE0, 0x5A, 0x5A);

    QString vpnAuthRemainingText(qint64 seconds) {
        if (seconds < 0) seconds = 0;
        const qint64 m = seconds / 60;
        const qint64 s = seconds % 60;
        if (m > 0) return QStringLiteral("%1m %2s").arg(m).arg(s);
        return QStringLiteral("%1s").arg(s);
    }

    void vpnAuthSetLabel(QLabel *label, const QString &text) {
        label->setText(text);
        label->setVisible(!text.isEmpty());
    }
}

DialogVpnAuth::DialogVpnAuth(QWidget *parent, Engine::VpnAuthController *_auth, const VpnAuthChallenge &_challenge, bool _localOnly)
    : QDialog(parent)
    , ui(new Ui::DialogVpnAuth)
{
    ui->setupUi(this);
    auth = _auth;
    challenge = _challenge;
    localOnly = _localOnly;

    ui->label_endpoint->setText(tr("Endpoint: %1").arg(Stats::VpnEndpointDisplayName(challenge.endpointTag)));

    auto errorPalette = ui->label_error->palette();
    errorPalette.setColor(QPalette::WindowText, kVpnAuthErrorColor);
    ui->label_error->setPalette(errorPalette);

    vpnAuthSetLabel(ui->label_error, challenge.error);
    vpnAuthSetLabel(ui->label_banner, challenge.banner);
    vpnAuthSetLabel(ui->label_message, challenge.message);
    vpnAuthSetLabel(ui->label_url, {});
    vpnAuthSetLabel(ui->label_deadline, {});
    vpnAuthSetLabel(ui->label_status, {});

    const auto addStandard = [this](QDialogButtonBox::StandardButtons buttons) {
        ui->buttonBox->setStandardButtons(buttons);
    };

    if (challenge.kind == "credentials" || challenge.kind == "secret" || challenge.kind == "form") {
        if (challenge.kind == "credentials") buildCredentialFields();
        else if (challenge.kind == "secret") buildSecretField();
        else buildFormFields();
        addStandard(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        submitButton = ui->buttonBox->button(QDialogButtonBox::Ok);
        cancelButton = ui->buttonBox->button(QDialogButtonBox::Cancel);
        submitButton->setText(localOnly ? tr("Reconnect") : tr("Submit"));
        closeAction = localOnly ? CloseAction::None : CloseAction::Cancel;
    } else if (challenge.kind == "message") {
        if (challenge.message.isEmpty() && challenge.banner.isEmpty()) {
            vpnAuthSetLabel(ui->label_message, tr("The VPN server sent a message."));
        }
        addStandard(QDialogButtonBox::Ok);
        dismissButton = ui->buttonBox->button(QDialogButtonBox::Ok);
        closeAction = CloseAction::Acknowledge;
    } else if (challenge.kind == "open-url") {
        vpnAuthSetLabel(ui->label_url, challenge.url);
        vpnAuthSetLabel(ui->label_message,
                        challenge.message.isEmpty()
                            ? tr("Finish signing in at the address shown below, then close this window. "
                                 "The connection continues on its own once the server accepts it.")
                            : challenge.message);
        addStandard(QDialogButtonBox::Close | QDialogButtonBox::Cancel);
        dismissButton = ui->buttonBox->button(QDialogButtonBox::Close);
        cancelButton = ui->buttonBox->button(QDialogButtonBox::Cancel);
        if (!challenge.url.isEmpty()) {
            openUrlButton = ui->buttonBox->addButton(tr("Open in browser"), QDialogButtonBox::ActionRole);
        }
        // The server resolves this one out of band, so dismissing must not cancel it.
        closeAction = CloseAction::None;
    } else if (challenge.kind == "login") {
        addStandard(QDialogButtonBox::Close);
        dismissButton = ui->buttonBox->button(QDialogButtonBox::Close);
        openUrlButton = ui->buttonBox->addButton(tr("Open in browser"), QDialogButtonBox::ActionRole);
        renewButton = ui->buttonBox->addButton(tr("Get a new code"), QDialogButtonBox::ActionRole);
        closeAction = CloseAction::None;
        refreshLogin();
        connect(auth, &Engine::VpnAuthController::pendingChallengesPolled, this, [this] { followLogin(); });
    } else if (challenge.kind == "browser") {
        vpnAuthSetLabel(ui->label_url, challenge.url);
        vpnAuthSetLabel(ui->label_message,
                        tr("This server requires single sign-on in a browser, which Throne does not "
                           "support yet. Cancel here and use a profile with direct credentials, or "
                           "supply an authentication cookie in the profile's advanced settings."));
        addStandard(QDialogButtonBox::Cancel);
        cancelButton = ui->buttonBox->button(QDialogButtonBox::Cancel);
        closeAction = CloseAction::Cancel;
    } else {
        vpnAuthSetLabel(ui->label_url, challenge.url);
        vpnAuthSetLabel(ui->label_message, tr("Unsupported authentication request: %1").arg(challenge.kind));
        addStandard(QDialogButtonBox::Cancel);
        cancelButton = ui->buttonBox->button(QDialogButtonBox::Cancel);
        closeAction = CloseAction::Cancel;
    }

    connect(ui->buttonBox, &QDialogButtonBox::clicked, this, [this](QAbstractButton *button) {
        if (button == openUrlButton) {
            QDesktopServices::openUrl(QUrl(challenge.url));
            return;
        }
        if (button == submitButton || button == renewButton) {
            submit();
            return;
        }
        if (button == cancelButton) {
            closeAction = CloseAction::Cancel;
            reject();
            return;
        }
        if (button == dismissButton) reject();
    });

    if (challenge.deadline > 0 || challenge.kind == "login") {
        deadlineTimer = new QTimer(this);
        deadlineTimer->setInterval(1000);
        connect(deadlineTimer, &QTimer::timeout, this, [this] { refreshDeadline(); });
        deadlineTimer->start();
        refreshDeadline();
    }

    fitToContent();
}

// One sign-in keeps its id while its address and code change under it: a refused attempt gets a new pair, an expired code none.
void DialogVpnAuth::followLogin() {
    if (finishing || auth == nullptr) return;
    const auto pending = auth->pendingChallenges();
    const auto live = std::find_if(pending.cbegin(), pending.cend(), [this](const VpnAuthChallenge &other) {
        return other.endpointTag == challenge.endpointTag && other.id == challenge.id;
    });
    if (live == pending.cend()) {
        reject();
        return;
    }
    if (live->url == challenge.url && live->userCode == challenge.userCode && live->error == challenge.error &&
        live->deadline == challenge.deadline) return;
    challenge = *live;
    refreshLogin();
    refreshDeadline();
    fitToContent();
}

void DialogVpnAuth::refreshLogin() {
    const bool open = !challenge.url.isEmpty();
    vpnAuthSetLabel(ui->label_error, challenge.error);
    vpnAuthSetLabel(ui->label_message, open ? tr("Sign in at the address below. This window closes once the server accepts it.")
                                            : tr("The sign-in code expired."));
    vpnAuthSetLabel(ui->label_url, challenge.userCode.isEmpty() ? challenge.url
                                                                : challenge.url + QStringLiteral("\n\n") + tr("Code: %1").arg(challenge.userCode));
    vpnAuthSetLabel(ui->label_status, {});
    // The address is the control server's word: anything but a web page would open some other program.
    const auto scheme = QUrl(challenge.url).scheme();
    openUrlButton->setVisible(scheme == "https" || scheme == "http");
    renewButton->setVisible(!open);
}

void DialogVpnAuth::fitToContent() {
    const auto *scr = screen() != nullptr ? screen() : QGuiApplication::primaryScreen();
    const auto available = scr != nullptr ? scr->availableGeometry().size() : QSize(1024, 768);

    auto *content = ui->scroll_content;
    if (auto *contentLayout = content->layout(); contentLayout != nullptr) contentLayout->activate();

    const auto metrics = fontMetrics();
    const auto preferred = qMax(content->sizeHint().width(), metrics.averageCharWidth() * 56);
    const auto width = qMin(preferred, available.width() * 3 / 5);
    const auto natural = content->hasHeightForWidth() ? content->heightForWidth(width)
                                                      : content->sizeHint().height();
    const auto height = qMin(natural, available.height() * 3 / 5);

    // The reserved bar lane stops an appearing scrollbar re-wrapping the text taller.
    ui->scroll->setMinimumSize(width + ui->scroll->verticalScrollBar()->sizeHint().width(), height);
    // QScrollArea::sizeHint() clamps to 36x24 cells and follows its widget's narrow hint.
    ui->scroll->setMaximumHeight(height);
    resize(sizeHint().boundedTo(available));
    // The labels outside the scroll area only report a one-line hint, so re-ask at the real width.
    if (auto *dialogLayout = layout(); dialogLayout != nullptr && dialogLayout->hasHeightForWidth()) {
        const auto needed = dialogLayout->totalHeightForWidth(this->width());
        if (needed > this->height()) resize(this->width(), qMin(needed, available.height()));
    }
    ui->scroll->setMaximumHeight(QWIDGETSIZE_MAX);
    ui->scroll->setMinimumSize(0, qMin(height, metrics.height() * 6));
}

DialogVpnAuth::~DialogVpnAuth()
{
    delete ui;
}

void DialogVpnAuth::addRow(const QString &label, QWidget *field) {
    // The server names most fields, so nothing in the text may act as markup or as a shortcut mark.
    auto *name = new QLabel(ui->form_container);
    name->setTextFormat(Qt::PlainText);
    name->setText(EscapeMnemonic(label));
    name->setBuddy(field);
    ui->form_layout->addRow(name, field);
}

void DialogVpnAuth::buildCredentialFields() {
    usernameEdit = new QLineEdit(ui->form_container);
    usernameEdit->setText(challenge.username);
    addRow(tr("Username"), usernameEdit);

    passwordEdit = new QLineEdit(ui->form_container);
    passwordEdit->setEchoMode(QLineEdit::Password);
    addRow(tr("Password"), passwordEdit);

    // Only a static challenge has a message: the label of the answer the core packs into SCRV1 next to the password.
    if (!localOnly && !challenge.message.isEmpty()) {
        secretEdit = new QLineEdit(ui->form_container);
        if (!challenge.echo) secretEdit->setEchoMode(QLineEdit::Password);
        addRow(challenge.message, secretEdit);
        vpnAuthSetLabel(ui->label_message, {});
    }

    if (challenge.username.isEmpty()) usernameEdit->setFocus();
    else passwordEdit->setFocus();
}

void DialogVpnAuth::buildSecretField() {
    secretEdit = new QLineEdit(ui->form_container);
    if (!challenge.echo) secretEdit->setEchoMode(QLineEdit::Password);
    addRow(tr("Answer"), secretEdit);
    secretEdit->setFocus();
}

void DialogVpnAuth::buildFormFields() {
    QWidget *first = nullptr;
    for (const auto &field : challenge.fields) {
        const auto label = field.label.isEmpty() ? field.submissionKey : field.label;
        QWidget *widget = nullptr;
        if (field.kind == "select") {
            auto *combo = new NoWheelComboBox(ui->form_container);
            for (const auto &option : field.options) {
                combo->addItem(option.second.isEmpty() ? option.first : option.second, option.first);
            }
            const auto preselect = combo->findData(field.value);
            if (preselect >= 0) combo->setCurrentIndex(preselect);
            widget = combo;
        } else {
            auto *edit = new QLineEdit(ui->form_container);
            if (field.kind == "password") edit->setEchoMode(QLineEdit::Password);
            edit->setText(field.value);
            widget = edit;
        }
        addRow(label, widget);
        formWidgets.append({field, widget});
        if (first == nullptr) first = widget;
    }
    if (first != nullptr) first->setFocus();
}

void DialogVpnAuth::setFieldsEnabled(bool enabled) {
    ui->form_container->setEnabled(enabled);
    if (submitButton != nullptr) submitButton->setEnabled(enabled);
    if (renewButton != nullptr) renewButton->setEnabled(enabled);
}

void DialogVpnAuth::refreshDeadline() {
    if (challenge.kind == "login" && challenge.deadline <= 0) {
        vpnAuthSetLabel(ui->label_deadline, {});
        return;
    }
    const auto remaining = challenge.deadline - QDateTime::currentSecsSinceEpoch();
    // The poll soon reports a login code's end, and the sign-in itself goes on.
    if (remaining <= 0 && challenge.kind != "login") {
        if (deadlineTimer != nullptr) deadlineTimer->stop();
        // The core drops an expired challenge itself, so cancelling it would only error.
        closeAction = CloseAction::None;
        vpnAuthSetLabel(ui->label_status, tr("This request expired."));
        reject();
        return;
    }
    vpnAuthSetLabel(ui->label_deadline, tr("Expires in %1").arg(vpnAuthRemainingText(remaining)));
}

QString DialogVpnAuth::enteredUsername() const {
    return usernameEdit != nullptr ? usernameEdit->text() : QString();
}

QString DialogVpnAuth::enteredPassword() const {
    return passwordEdit != nullptr ? passwordEdit->text() : QString();
}

void DialogVpnAuth::submit() {
    if (submitting) return;
    if (localOnly) {
        finishing = true;
        done(QDialog::Accepted);
        return;
    }
    if (auth == nullptr) return;
    submitting = true;
    setFieldsEnabled(false);
    vpnAuthSetLabel(ui->label_status, tr("Submitting..."));

    QString username, password, secret;
    QMap<QString, QString> formValues;
    if (usernameEdit != nullptr) username = usernameEdit->text();
    if (passwordEdit != nullptr) password = passwordEdit->text();
    if (secretEdit != nullptr) secret = secretEdit->text();
    for (const auto &[field, widget] : formWidgets) {
        if (auto *combo = qobject_cast<QComboBox *>(widget); combo != nullptr) {
            formValues.insert(field.submissionKey, combo->currentData().toString());
        } else if (auto *edit = qobject_cast<QLineEdit *>(widget); edit != nullptr) {
            formValues.insert(field.submissionKey, edit->text());
        }
    }

    QPointer<DialogVpnAuth> self(this);
    auth->answer(challenge.endpointTag, challenge.id, {username, password, secret, formValues}, [self](const QString &error) {
        if (self == nullptr) return;
        self->submitting = false;
        if (error.isEmpty() && self->renewButton != nullptr) {
            // The next poll brings the new code.
            self->setFieldsEnabled(true);
            return;
        }
        if (error.isEmpty()) {
            self->finishing = true;
            self->done(QDialog::Accepted);
            return;
        }
        self->setFieldsEnabled(true);
        vpnAuthSetLabel(self->ui->label_status, error);
    });
}

void DialogVpnAuth::reject() {
    if (finishing) {
        QDialog::reject();
        return;
    }
    finishing = true;
    if (closeAction != CloseAction::None && auth != nullptr) {
        const auto tag = challenge.endpointTag;
        const auto id = challenge.id;
        const auto acknowledge = closeAction == CloseAction::Acknowledge;
        if (acknowledge) auth->answer(tag, id, {});
        else auth->cancel(tag, id);
    }
    QDialog::reject();
}
