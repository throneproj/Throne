#include "include/ui/profile/edit_defguard.h"
#include "include/ui/profile/defguard_widgets.h"
#include "include/configs/DefguardDevice.h"
#include "include/database/DatabaseManager.h"
#include "include/database/DefguardDevicesRepo.h"
#include "include/database/OtpProfilesRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/Profile.h"
#include "include/global/RunningProfiles.hpp"
#include "include/global/Configs.hpp"
#include <QApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QProgressDialog>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <memory>

namespace {
    using Defguard::networkID;
    using Defguard::policyError;
    using Defguard::selectedLocation;
    using Defguard::validKey;
    using DefguardAuth::Reply;

    Reply call(QWidget *parent, const QString &operation, const QString &proxy = {}, const QJsonObject &body = {},
               const QString &cookie = {}, QProgressDialog *pending = nullptr) {
        QProgressDialog progress(QObject::tr("Contacting Defguard…"), QObject::tr("Cancel"), 0, 0, parent);
        progress.setWindowModality(Qt::ApplicationModal);
        QProgressDialog *dialog = pending ? pending : &progress;
        DefguardAuth::CallUi ui;
        ui.cancelSource = dialog;
        ui.wasCanceled = [dialog] { return dialog->wasCanceled(); };
        if (!pending) {
            ui.show = [&progress] { progress.show(); };
            ui.hide = [&progress] { progress.hide(); };
        }
        return DefguardAuth::call(operation, proxy, body, cookie, ui);
    }

    QString enrollmentError(const Reply &reply) {
        if (reply.reason == "invalid_session")
            return QObject::tr("The token or session is no longer valid. Request a new enrollment token.");
        if (reply.reason == "disabled")
            return QObject::tr("The account is disabled. Contact your administrator.");
        if (reply.reason == "already_enrolled")
            return QObject::tr("Defguard says the account is already active. Continue with a Client Activation token. Do not change your password.");
        if (reply.reason == "password_required")
            return QObject::tr("Defguard requires a local password for this account. Check the account settings with your administrator.");
        if (reply.reason == "unsupported_method")
            return QObject::tr("This server does not support the selected MFA method.");
        if (reply.reason == "device_not_found")
            return QObject::tr("The server could not find the saved device. Check its registration in Defguard.");
        if (reply.status >= 300)
            return QObject::tr("The server rejected the request (HTTP %1).").arg(reply.status);
        return reply.error;
    }

    Reply networkInfo(QWidget *parent, const QString &proxy, const QString &cookie, const QJsonObject &device) {
        const auto pubkey = device.value("device").toObject().value("pubkey");
        return call(parent, "enrollment_network_info", proxy, {{"pubkey", pubkey}}, cookie);
    }

    using DeviceUpdate = Configs::DefguardDevicesRepo::Update;

    DeviceUpdate clientDeviceUpdate(const QJsonObject &start) {
        if (start.value("user").toObject().value("enrolled").toBool()) return DeviceUpdate::Activated;
        // Device configuration alone does not confirm account enrollment. If
        // MFA is required, only a live MFA exchange may authorize a connection.
        return start.value("settings").toObject().value("mfa_required").toBool(true)
                   ? DeviceUpdate::RequireMfa : DeviceUpdate::Refresh;
    }

    // Poll before enterprise starts. Other instances use an explicit new enrollment token
    // to retrieve the existing public key's configuration, never to create a second device.
    QString refreshDevice(QWidget *parent, const QString &id, QJsonObject &device) {
        if (Defguard::activationPending(device)) return policyError(device, {});
        const auto proxy = device.value("proxy_url").toString();
        const auto pubkey = device.value("device").toObject().value("pubkey").toString();
        if (!validKey(pubkey)) return QObject::tr("Invalid WireGuard credentials");
        QJsonObject configuration;
        auto update = DeviceUpdate::Refresh;
        if (device.value("instance").toObject().value("enterprise_enabled").toBool()) {
            const auto token = device.value("token").toString();
            if (token.isEmpty()) return QObject::tr("Defguard polling token is missing");
            const auto reply = call(parent, "poll", proxy, {{"token", token}});
            if (!reply.error.isEmpty()) return reply.error;
            configuration = reply.body.value("device_config").toObject();
        } else {
            bool ok = false;
            const auto token = QInputDialog::getText(parent, QObject::tr("Refresh Defguard locations"),
                QObject::tr("Enter a new configuration token for %1").arg(QUrl(proxy).host()),
                QLineEdit::Password, {}, &ok).trimmed();
            if (!ok || token.isEmpty()) return QObject::tr("Defguard request cancelled");
            const auto start = call(parent, "enrollment_start", proxy, {{"token", token}});
            if (!start.error.isEmpty()) return start.error;
            if (!Defguard::sameAccount(device, start.body))
                return QObject::tr("Defguard returned a different account or device.");
            if (Defguard::enrollmentAction(start.body.value("user").toObject(), false) != Defguard::EnrollmentAction::DeviceOnly)
                return QObject::tr("Defguard did not confirm an active account.");
            update = clientDeviceUpdate(start.body);
            const auto reply = networkInfo(parent, proxy, start.cookie, device);
            if (!reply.error.isEmpty()) return reply.error;
            configuration = reply.body;
        }
        return Configs::dataManager->defguardDevicesRepo->Apply(id, device, configuration, update);
    }

    // Choosing an OTP entry is explicit for each TOTP step. No reference to it is saved.
    QString promptCode(QWidget *parent, const QString &method, const QString &location, const QString &proxy) {
        QDialog dialog(parent);
        dialog.setWindowTitle(QObject::tr("Defguard MFA"));
        auto *form = new QFormLayout(&dialog);
        auto *label = new QLabel(QObject::tr("Enter the %1 code for %2 on %3").arg(method, location, QUrl(proxy).host()));
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        form->addRow(label);
        auto *source = new QComboBox(&dialog);
        source->addItem(QObject::tr("Enter manually"), -1);
        if (method == "TOTP" && Configs::dataManager && Configs::dataManager->otpProfilesRepo) {
            for (const auto &entry : Configs::dataManager->otpProfilesRepo->GetAllOtpProfiles()) {
                if (entry->type == OTP::Type::TOTP && entry->Validate().isEmpty())
                    source->addItem(entry->DisplayName(), entry->id);
            }
        }
        if (source->count() > 1) form->addRow(QObject::tr("OTP Manager"), source);
        else source->hide();
        auto *code = new QLineEdit(&dialog);
        code->setEchoMode(QLineEdit::Password);
        form->addRow(QObject::tr("Code"), code);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        const auto update = [=] {
            const bool manual = source->currentData().toInt() < 0;
            code->setEnabled(manual);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(!manual || !code->text().trimmed().isEmpty());
        };
        QObject::connect(source, &QComboBox::currentIndexChanged, &dialog, update);
        QObject::connect(code, &QLineEdit::textChanged, &dialog, update);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        update();
        code->setFocus();
        if (dialog.exec() != QDialog::Accepted) return {};
        const int id = source->currentData().toInt();
        if (id < 0) return code->text().trimmed();
        const auto entry = Configs::dataManager->otpProfilesRepo->GetOtpProfile(id);
        if (!entry || entry->type != OTP::Type::TOTP || !entry->Validate().isEmpty()) return {};
        return entry->CurrentCode();
    }

} // namespace

namespace {
    DefguardAuth::Options interactiveOptions(QWidget *parent) {
        DefguardAuth::Options options;
        options.interactive = true;
        options.transport = [parent](const QString &operation, const QString &proxy, const QJsonObject &body,
                                     const QString &cookie) {
            return call(parent, operation, proxy, body, cookie);
        };
        options.chooseMethod = [parent](const QStringList &choices) {
            bool ok = false;
            const auto selected = QInputDialog::getItem(parent, QObject::tr("Defguard MFA"),
                                                        QObject::tr("Choose authentication method"), choices, 0, false, &ok);
            return ok ? selected : QString();
        };
        options.promptCode = [parent](const QString &method, const QString &location, const QString &proxy) {
            return promptCode(parent, method, location, proxy);
        };
        options.openUrl = [](const QUrl &url) { return QDesktopServices::openUrl(url); };
        const auto cancelled = std::make_shared<bool>(false);
        options.wait = [parent, cancelled](int milliseconds) {
            QProgressDialog wait(QObject::tr("Waiting for Defguard SSO approval…"), QObject::tr("Cancel"), 0, 0, parent);
            wait.setWindowModality(Qt::ApplicationModal);
            QEventLoop pause;
            QObject::connect(&wait, &QProgressDialog::canceled, &pause, &QEventLoop::quit);
            QObject::connect(&wait, &QProgressDialog::canceled, [cancelled] { *cancelled = true; });
            QTimer::singleShot(milliseconds, &pause, &QEventLoop::quit);
            wait.show();
            pause.exec();
            wait.close();
        };
        options.cancelled = [cancelled] { return *cancelled; };
        return options;
    }
} // namespace

namespace DefguardUI {
    Configs::BuildResult authorize(const Configs::defguard &profile, QWidget *parent) {
        const auto result = DefguardAuth::authorize(profile, interactiveOptions(parent));
        return {result.endpoint, result.error};
    }

    Configs::BuildResult authorizeProfile(int profileId, QWidget *parent) {
        const auto result = DefguardAuth::authorizeProfile(profileId, interactiveOptions(parent));
        return {result.endpoint, result.error};
    }
} // namespace DefguardUI

EditDefguard::EditDefguard(QWidget *parent) : QWidget(parent) {
    auto form = new QFormLayout(this);
    instances = new QComboBox(this);
    locations = new QComboBox(this);
    instances->setPlaceholderText(tr("Select a device"));
    locations->setPlaceholderText(tr("Select a location"));
    auto *enrollButton = new QPushButton(tr("Enroll Defguard device…"), this);
    refreshButton = new QPushButton(tr("Refresh locations"), this);
    forgetButton = new QPushButton(tr("Forget device…"), this);
    auto *actions = new QHBoxLayout;
    actions->addWidget(refreshButton);
    actions->addWidget(forgetButton);
    form->addRow(tr("Device"), instances);
    form->addRow(tr("VPN location"), locations);
    form->addRow(actions);
    form->addRow(enrollButton);
    details = new DefguardUI::LocationDetails(this);
    form->addRow(details);
    connect(locations, &QComboBox::currentIndexChanged, this, &EditDefguard::showLocation);
    connect(instances, &QComboBox::currentIndexChanged, this, [this] { reloadLocations(); });
    connect(enrollButton, &QPushButton::clicked, this, [this] { enroll(); });
    connect(refreshButton, &QPushButton::clicked, this, &EditDefguard::refresh);
    connect(forgetButton, &QPushButton::clicked, this, &EditDefguard::forget);
}

void EditDefguard::onStart(std::shared_ptr<Configs::Profile> profile) {
    ent = std::move(profile);
    if (const auto *dg = dynamic_cast<Configs::defguard *>(ent->outbound.get()))
        reloadInstances(dg->credentialID, dg->locationID);
}

void EditDefguard::reloadInstances(const QString &chosen, const QString &location) {
    const QSignalBlocker blocker(instances);
    instances->clear();
    const auto &store = *Configs::dataManager->defguardDevicesRepo;
    for (const auto &id : store.Ids()) {
        const auto device = store.Load(id);
        if (device.isEmpty()) continue;
        const auto instance = device.value("instance").toObject();
        const auto name = device.value("device").toObject().value("name").toString();
        auto label = QStringList{instance.value("name").toString(), instance.value("username").toString(), name}.join(" / ");
        if (Defguard::activationPending(device)) label += tr(" (activation pending)");
        instances->addItem(label, id);
    }
    // Opening an old profile must never silently bind it to another device.
    instances->setCurrentIndex(chosen.isEmpty() ? 0 : instances->findData(chosen));
    instances->setEnabled(instances->count() > 0);
    refreshButton->setVisible(instances->count() > 0);
    forgetButton->setVisible(instances->count() > 0);
    reloadLocations(location);
}

void EditDefguard::reloadLocations(const QString &chosen) {
    const QSignalBlocker blocker(locations);
    locations->clear();
    const auto device = Configs::dataManager->defguardDevicesRepo->Load(instances->currentData().toString());
    const bool pending = Defguard::activationPending(device);
    instances->setToolTip(instances->currentText().toHtmlEscaped());
    refreshButton->setText(pending ? tr("Continue enrollment…") : tr("Refresh locations"));
    refreshButton->setEnabled(!device.isEmpty());
    forgetButton->setEnabled(!device.isEmpty());
    for (const auto &v : device.value("configs").toArray()) {
        const auto loc = v.toObject();
        if (loc.isEmpty() || !policyError(device, loc).isEmpty()) continue;
        locations->addItem(loc.value("network_name").toString(), networkID(loc));
    }
    locations->setCurrentIndex(chosen.isEmpty() ? 0 : locations->findData(chosen));
    locations->setEnabled(locations->count() > 0);
    showLocation();
}

void EditDefguard::showLocation() {
    const auto device = Configs::dataManager->defguardDevicesRepo->Load(instances->currentData().toString());
    const auto loc = selectedLocation(device, locations->currentData().toString());
    if (device.isEmpty()) {
        details->setPlainText(tr("Select a local device or enroll a new one."));
    } else if (const auto error = policyError(device, loc); !error.isEmpty()) {
        details->setPlainText(error);
    } else if (loc.isEmpty()) {
        details->setPlainText(locations->count() ? tr("The saved location is unavailable. Select another location.")
                                                 : tr("No supported locations are available for this device."));
    } else {
        details->setLocation(loc);
    }
    if (isVisible() && editor_state_changed) editor_state_changed();
}

void EditDefguard::refresh() {
    const auto id = instances->currentData().toString();
    auto location = locations->currentData().toString();
    const auto *dg = ent ? dynamic_cast<const Configs::defguard *>(ent->outbound.get()) : nullptr;
    if (location.isEmpty() && dg && dg->credentialID == id) location = dg->locationID;
    auto device = Configs::dataManager->defguardDevicesRepo->Load(id);
    if (Defguard::activationPending(device)) {
        enroll(id);
        return;
    }
    if (const auto error = refreshDevice(this, id, device); !error.isEmpty()) {
        QMessageBox::warning(this, tr("Refresh locations"), error);
        return;
    }
    reloadInstances(id, location);
}

void EditDefguard::forget() {
    const auto id = instances->currentData().toString();
    const auto &profiles = Configs::dataManager->profilesRepo;
    int count = 0;
    for (const auto pid : profiles->GetProfileIdsByType("defguard")) {
        const auto profile = profiles->GetProfile(pid);
        const auto *dg = profile ? dynamic_cast<Configs::defguard *>(profile->outbound.get()) : nullptr;
        if (!dg || dg->credentialID != id) continue;
        if (Configs::RunningUsesProfile(pid)) {
            QMessageBox::warning(this, tr("Defguard"), tr("Disconnect this device before removing its credentials."));
            return;
        }
        ++count;
    }

    QMessageBox confirm(QMessageBox::Warning, tr("Forget Defguard device"),
                        tr("Delete the local keys for %1?").arg(instances->currentText()),
                        QMessageBox::Yes | QMessageBox::Cancel, this);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setInformativeText(tr("Profiles using this device: %1. They will need a new device selection.\n"
                                  "The device stays registered on the server. Existing backups retain its keys.").arg(count));
    confirm.setDefaultButton(QMessageBox::Cancel);
    if (confirm.exec() != QMessageBox::Yes) return;
    if (!Configs::dataManager->defguardDevicesRepo->Forget(id)) {
        QMessageBox::warning(this, tr("Defguard"), tr("Could not delete local device credentials."));
        return;
    }
    reloadInstances(id);
}

bool EditDefguard::onEnd() {
    const auto id = instances->currentData().toString();
    const auto device = Configs::dataManager->defguardDevicesRepo->Load(id);
    if (Defguard::activationPending(device)) {
        QMessageBox::warning(this, tr("Defguard"), policyError(device, {}));
        return false;
    }
    if (!ent || instances->currentIndex() < 0 || locations->currentIndex() < 0) {
        QMessageBox::warning(this, tr("Defguard"), tr("Enroll a device and select a supported location first."));
        return false;
    }
    auto dg = dynamic_cast<Configs::defguard *>(ent->outbound.get());
    if (!dg)
        return false;
    const auto loc = selectedLocation(device, locations->currentData().toString());
    if (loc.isEmpty() || !policyError(device, loc).isEmpty()) {
        QMessageBox::warning(this, tr("Defguard"), tr("The device or location is no longer available."));
        reloadInstances(id, locations->currentData().toString());
        return false;
    }
    dg->credentialID = id;
    dg->locationID = locations->currentData().toString();
    dg->locationName = loc.value("network_name").toString();
    return true;
}

QString EditDefguard::accountPassword(bool rejected) {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Create account password"));
    auto *form = new QFormLayout(&dialog);
    if (rejected) {
        auto *notice = new QLabel(tr("Defguard rejected this password. Choose a different one to continue."), &dialog);
        notice->setWordWrap(true);
        form->addRow(notice);
    }
    auto *password = new QLineEdit(&dialog);
    auto *confirmation = new QLineEdit(&dialog);
    for (auto *field : {password, confirmation}) field->setEchoMode(QLineEdit::Password);
    form->addRow(tr("New password"), password);
    form->addRow(tr("Confirm password"), confirmation);
    auto *hint = new QLabel(&dialog);
    hint->setWordWrap(true);
    hint->setMinimumWidth(44 * hint->fontMetrics().averageCharWidth());
    form->addRow(hint);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    auto *next = buttons->button(QDialogButtonBox::Ok);
    next->setText(tr("Continue"));
    const auto validate = [=] {
        const bool valid = Defguard::validEnrollmentPassword(password->text());
        const bool match = password->text() == confirmation->text();
        next->setEnabled(valid && match);
        hint->setText(valid && !match && !confirmation->text().isEmpty()
                         ? tr("Passwords do not match.")
                         : tr("Use 8–128 UTF-8 bytes with uppercase and lowercase Latin letters, a digit and a special character."));
    };
    connect(password, &QLineEdit::textChanged, &dialog, validate);
    connect(confirmation, &QLineEdit::textChanged, &dialog, validate);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    validate();
    return dialog.exec() == QDialog::Accepted ? password->text() : QString();
}

QString EditDefguard::setupEnrollmentMfa(const QString &proxy, const QString &cookie, const QJsonObject &start,
                                         QStringList &codes) {
    bool ok = false;
    auto method = Defguard::EnrollmentFactor::Totp;
    if (start.value("settings").toObject().value("smtp_configured").toBool()) {
        const auto chosen = QInputDialog::getItem(this, tr("Defguard enrollment"), tr("Set up MFA"),
                                                  {"TOTP", "Email"}, 0, false, &ok);
        if (!ok) return tr("MFA setup cancelled.");
        if (chosen == "Email") method = Defguard::EnrollmentFactor::Email;
    }
    const auto configured = start.value("instance").toObject().value("mfa_user_state").toObject()
                                .value("configured_methods").toArray();
    if (method == Defguard::EnrollmentFactor::Totp && configured.contains(0) &&
        QMessageBox::question(this, tr("Set up TOTP"),
                              tr("TOTP is already configured. Setting it up again will replace the existing secret. Continue?"),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return tr("MFA setup cancelled.");

    const auto setup = call(this, "enrollment_register_mfa_start", proxy, Defguard::enrollmentMfaRequest(method), cookie);
    if (!setup.error.isEmpty()) return tr("Could not start MFA setup.") + " " + enrollmentError(setup);
    if (method == Defguard::EnrollmentFactor::Totp) {
        const auto secret = setup.body.value("totp_secret").toString();
        if (secret.isEmpty()) return tr("The server did not provide TOTP setup information.");
        QMessageBox setupBox(QMessageBox::Information, tr("Set up TOTP"),
                             tr("Add this secret to your authenticator:"), QMessageBox::Ok, this);
        setupBox.setInformativeText(secret);
        setupBox.setTextFormat(Qt::PlainText);
        setupBox.setTextInteractionFlags(Qt::TextSelectableByMouse);
        setupBox.exec();
    }
    QString prompt = tr("Enter the verification code");
    for (;;) {
        const auto code = QInputDialog::getText(this, tr("Defguard enrollment"), prompt,
                                                QLineEdit::Password, {}, &ok).trimmed();
        if (!ok || code.isEmpty()) return tr("MFA setup cancelled.");
        const auto confirmed = call(this, "enrollment_register_mfa_finish", proxy,
                                    Defguard::enrollmentMfaRequest(method, code), cookie);
        if (confirmed.status == 400 && confirmed.reason == "invalid_code") {
            prompt = tr("Defguard rejected the code. Enter a new verification code.");
            continue;
        }
        if (!confirmed.error.isEmpty()) return tr("Could not confirm the MFA code.") + " " + enrollmentError(confirmed);
        for (const auto &value : confirmed.body.value("recovery_codes").toArray())
            codes << value.toString();
        return {};
    }
}

QString EditDefguard::activateAccount(const QString &proxy, const QString &cookie, QJsonValue password) {
    for (;;) {
        const auto reply = call(this, "enrollment_activate_user", proxy,
                                {{"password", password}, {"phone_number", QJsonValue::Null}}, cookie);
        if (reply.error.isEmpty()) return {};
        if (reply.status != 400 || reply.reason != "weak_password" || !password.isString())
            return tr("Could not activate the account.") + " " + enrollmentError(reply);
        password = accountPassword(true);
        if (password.toString().isEmpty()) return tr("Account activation cancelled.");
    }
}

void EditDefguard::enroll(const QString &resumeId) {
    auto &store = *Configs::dataManager->defguardDevicesRepo;
    const auto saved = resumeId.isEmpty() ? QJsonObject{} : store.Load(resumeId);
    if (!resumeId.isEmpty() && !Defguard::activationPending(saved)) {
        reloadInstances(resumeId);
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Defguard enrollment"));
    auto *form = new QFormLayout(&dialog);
    auto *edge = new QLineEdit(&dialog);
    edge->setPlaceholderText("https://vpn.example.org");
    edge->setMinimumWidth(edge->fontMetrics().horizontalAdvance("https://vpn.example.org/edge"));
    auto *activation = new QLineEdit(&dialog);
    activation->setEchoMode(QLineEdit::Password);
    auto *purpose = new QComboBox(&dialog);
    purpose->addItem(tr("Add device (Client Activation)"));
    purpose->addItem(tr("Activate account by invitation"));
    auto *deviceName = new QLineEdit("Throne", &dialog);
    if (!resumeId.isEmpty()) {
        edge->setText(saved.value("proxy_url").toString());
        deviceName->setText(saved.value("device").toObject().value("name").toString());
        edge->setReadOnly(true);
        deviceName->setReadOnly(true);
    }
    form->addRow(tr("Token purpose"), purpose);
    auto *purposeHint = new QLabel(&dialog);
    purposeHint->setWordWrap(true);
    const auto explainPurpose = [=] {
        purposeHint->setText(purpose->currentIndex() == 0
            ? tr("Adding a device leaves account MFA unchanged. For initial MFA setup, use an account invitation.")
            : tr("If Defguard requires MFA, you will set it up after registering the device."));
    };
    connect(purpose, &QComboBox::currentIndexChanged, &dialog, explainPurpose);
    explainPurpose();
    form->addRow(purposeHint);
    form->addRow(tr("Defguard Edge HTTPS URL"), edge);
    form->addRow(tr("One-time token"), activation);
    form->addRow(tr("Device name"), deviceName);
    auto *notice = new QLabel(tr("Throne stores device keys and any refresh token without encryption in throne.db "
                                "and includes them in profile backups. The one-time token is not saved."), &dialog);
    notice->setWordWrap(true);
    form->addRow(notice);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *next = buttons->button(QDialogButtonBox::Ok);
    next->setText(tr("Continue"));
    form->addRow(buttons);
    const auto validate = [=] {
        next->setEnabled(Defguard::validProxy(edge->text().trimmed()) && !activation->text().trimmed().isEmpty() &&
                         !deviceName->text().trimmed().isEmpty());
    };
    for (auto *field : {edge, activation, deviceName}) connect(field, &QLineEdit::textChanged, &dialog, validate);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    validate();
    if (dialog.exec() != QDialog::Accepted) return;

    const auto proxy = edge->text().trimmed();
    auto name = deviceName->text().trimmed();
    const auto start = call(this, "enrollment_start", proxy, {{"token", activation->text().trimmed()}});
    activation->clear();
    if (!start.error.isEmpty()) {
        QMessageBox::warning(this, tr("Defguard enrollment"), enrollmentError(start));
        return;
    }
    const auto user = start.body.value("user").toObject();
    const auto settings = start.body.value("settings").toObject();
    const auto instance = start.body.value("instance").toObject();
    const auto username = instance.value("username").toString();
    if (user.isEmpty() || settings.isEmpty() || settings.value("admin_device_management").toBool() ||
        username.isEmpty() || instance.value("id").toString().isEmpty() || !policyError(start.body, {}).isEmpty()) {
        QMessageBox::warning(
            this, tr("Defguard enrollment"),
            tr("The server did not allow client-managed device enrollment; contact your administrator."));
        return;
    }
    const auto action = Defguard::enrollmentAction(user, purpose->currentIndex() == 1);
    if (action == Defguard::EnrollmentAction::Unknown) {
        QMessageBox::warning(this, tr("Defguard enrollment"),
                             tr("Defguard did not confirm the account status. Check the Core and Edge versions with your administrator. No device or account changes were requested."));
        return;
    }
    const bool needsActivation = action == Defguard::EnrollmentAction::ActivateAccount;
    const auto update = needsActivation ? DeviceUpdate::PendingActivation : clientDeviceUpdate(start.body);
    const bool needsPassword = needsActivation && !user.value("password_management_disabled").toBool();
    QJsonValue password = QJsonValue::Null;
    auto taken = user.value("device_names").toArray();
    auto id = resumeId;
    auto device = saved;
    if (!id.isEmpty() && !Defguard::matchesEnrollment(device, start.body, proxy, name)) {
        QMessageBox::warning(this, tr("Defguard enrollment"), tr("The token belongs to a different account."));
        return;
    }

    // A name is only a hint. Verify the saved public key with network_info
    // and pin the account and device ID in Apply before reusing a row.
    const auto savedId = [&](const QString &requested, QJsonObject *match = nullptr) -> QString {
        for (const auto &candidate : store.Ids()) {
            const auto local = store.Load(candidate);
            if (!Defguard::matchesEnrollment(local, start.body, proxy, requested)) continue;
            if (match) *match = local;
            return candidate;
        }
        return {};
    };
    for (;;) {
        const bool inUse = Defguard::availableDeviceName(name, taken) != name;
        if (id.isEmpty() && (inUse || !user.contains("device_names"))) id = savedId(name, &device);
        if (id.isEmpty() && inUse) {
            DefguardUI::DeviceNameDialog rename(name, taken, [&](const QString &candidate) {
                return !savedId(candidate).isEmpty();
            }, this);
            if (rename.exec() != QDialog::Accepted) return;
            name = rename.deviceName();
            continue;
        }

        const bool reuse = !id.isEmpty();
        if (!needsActivation && !user.value("enrolled").toBool() && Defguard::activationPending(device)) {
            QMessageBox::warning(this, tr("Defguard enrollment"),
                                 tr("Account activation for this device is still pending. Finish it in Defguard before using Client Activation."));
            return;
        }
        QMessageBox confirm(QMessageBox::Question, tr("Defguard enrollment"),
                            (reuse ? tr("Use the saved device %1 on %2?") : tr("Register device %1 on %2?"))
                                .arg(name, QUrl(proxy).host()),
                            QMessageBox::Yes | QMessageBox::Cancel, this);
        confirm.setTextFormat(Qt::PlainText);
        auto account = tr("Account: %1").arg(username);
        if (purpose->currentIndex() == 1 && user.value("enrolled").toBool())
            account += "\n\n" + tr("This account is already active. Adding the device will not change MFA.");
        if (!needsActivation && !user.value("enrolled").toBool()) {
            account += "\n\n" + tr("Defguard reports unfinished account setup. Continue only if you copied the token from My Profile → Devices → Client Activation. Throne will not change your password or MFA settings.");
        }
        confirm.setInformativeText(account);
        confirm.setDefaultButton(QMessageBox::Cancel);
        if (confirm.exec() != QMessageBox::Yes) return;
        if (needsPassword && password.isNull()) {
            password = accountPassword(false);
            if (password.toString().isEmpty()) return;
        }

        Reply reg;
        if (reuse) {
            reg = networkInfo(this, proxy, start.cookie, device);
            if (reg.status == 404) {
                QMessageBox::warning(this, tr("Defguard enrollment"),
                                     tr("The saved device was not found on this server. Check it in Defguard or register a different name."));
                return;
            }
        } else {
            const auto keys = call(this, "keygen");
            const auto pubkey = keys.body.value("public_key").toString();
            const auto privateKey = keys.body.value("private_key").toString();
            if (!keys.error.isEmpty() || !validKey(pubkey) || !validKey(privateKey)) {
                QMessageBox::warning(this, tr("Defguard enrollment"), tr("Could not generate WireGuard keys"));
                return;
            }
            reg = call(this, "enrollment_create_device", proxy, {{"name", name}, {"pubkey", pubkey}}, start.cookie);
            if (reg.reason == "name_taken") {
                taken.append(name);
                continue;
            }
            id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            device = {{"instance", instance}, {"device", QJsonObject{{"pubkey", pubkey}}},
                      {"proxy_url", proxy}, {"private_key", privateKey}};
        }
        if (!reg.error.isEmpty()) {
            const auto step = reuse ? tr("Could not verify the saved device.") : tr("Could not create the device.");
            QMessageBox::warning(this, tr("Defguard enrollment"), step + " " + enrollmentError(reg));
            return;
        }

        // Device creation is already committed on Edge. Keep the key through
        // cancelled MFA, a failed activation or a restart, without allowing use.
        if (const auto error = store.Apply(id, device, reg.body, update); !error.isEmpty()) {
            QMessageBox::warning(this, tr("Defguard enrollment"),
                                 reuse ? error : error + tr("\nCheck the newly created device in Defguard before trying again."));
            return;
        }
        break;
    }

    if (needsActivation) {
        QStringList codes;
        QString error;
        bool refreshFailed = false;
        if (settings.value("mfa_required").toBool()) {
            error = setupEnrollmentMfa(proxy, start.cookie, start.body, codes);
            if (error.isEmpty() && Defguard::needsEnrollmentRefresh(device)) {
                const auto info = networkInfo(this, proxy, start.cookie, device);
                if (info.error.isEmpty())
                    error = store.Apply(id, device, info.body, DeviceUpdate::PendingActivation);
                else if (!info.status || info.reason == "invalid_session")
                    error = enrollmentError(info);
                else
                    refreshFailed = true;
            }
        }
        if (error.isEmpty()) error = activateAccount(proxy, start.cookie, password);
        if (error.isEmpty()) error = store.Apply(id, device, device, DeviceUpdate::Activated);

        // Avoid spending the remaining session lifetime on copying the codes.
        // They are issued by MFA setup even if activation subsequently fails.
        if (!codes.isEmpty()) {
            QMessageBox recovery(QMessageBox::Information, tr("Recovery codes"),
                                 tr("Save these codes in a secure place. They will not be stored by Throne."),
                                 QMessageBox::Ok, this);
            recovery.setInformativeText(codes.join('\n'));
            recovery.setTextFormat(Qt::PlainText);
            recovery.setTextInteractionFlags(Qt::TextSelectableByMouse);
            recovery.exec();
        }
        if (!error.isEmpty()) {
            reloadInstances(id);
            if (Defguard::activationPending(store.Load(id)))
                error += tr("\nThe device key is saved. Select Continue enrollment to resume with a valid token.");
            QMessageBox::warning(this, tr("Defguard enrollment"), error);
            return;
        }
        if (refreshFailed)
            QMessageBox::warning(this, tr("Defguard enrollment"),
                                 tr("The account is active, but MFA settings could not be updated. Refresh locations before connecting."));
    }
    reloadInstances(id);
    if (locations->count() == 0)
        QMessageBox::warning(this, tr("Defguard enrollment"),
                             tr("Device enrolled, but no supported locations are available."));
}
