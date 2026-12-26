#include "include/ui/profile/defguard_enrollment.h"
#include "include/ui/profile/defguard_widgets.h"

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

namespace DefguardUI {
    using DeviceUpdate = Configs::DefguardDevicesRepo::Update;

    DeviceUpdate clientDeviceUpdate(const QJsonObject &start) {
        if (start.value("user").toObject().value("enrolled").toBool()) return DeviceUpdate::Activated;
        // Device configuration alone does not confirm account enrollment. If
        // MFA is required, only a live MFA exchange may authorize a connection.
        return start.value("settings").toObject().value("mfa_required").toBool(true)
                   ? DeviceUpdate::RequireMfa : DeviceUpdate::Refresh;
    }

    namespace {
        using DefguardAuth::Reply;

        QLabel *message(const QString &text, QWidget *parent) {
            auto *label = new QLabel(parent);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setText(text);
            return label;
        }

        QFormLayout *newForm(QWidget *page) {
            auto *form = new QFormLayout(page);
            form->setContentsMargins(0, 0, 0, 0);
            form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            form->setRowWrapPolicy(QFormLayout::WrapLongRows);
            return form;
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
    } // namespace

    Enrollment::Enrollment(Configs::DefguardDevicesRepo &store, Transport transport, QWidget *parent)
        : QWidget(parent), store(store), request(std::move(transport)), layout(new QVBoxLayout(this)), notice(message({}, this)) {
        layout->setContentsMargins(0, 0, 0, 0);
        notice->setObjectName("dgError");
        layout->addWidget(notice);
        notice->hide();
    }

    void Enrollment::setPage(Step next, QWidget *widget) {
        // Only the outer buttons change pages. Drop the previous fields, including
        // passwords, setup keys and recovery codes, as soon as the page is left.
        delete page;
        page = widget;
        step = next;
        notice->hide();
        if (page) {
            layout->insertWidget(0, page);
            page->show();
            if (page->focusProxy()) page->setFocus();
        }
        emit changed();
    }

    void Enrollment::showError(const QString &error) {
        notice->setText(error);
        notice->setVisible(!error.isEmpty());
        emit changed();
    }

    void Enrollment::clearSession() {
        cookie.clear();
        session = {};
        device = {};
        taken = {};
        id.clear();
        savedIds.clear();
        password = QJsonValue::Null;
        codes.clear();
        warning.clear();
        retryPassword = refreshFailed = needsPassword = activate = false;
    }

    void Enrollment::start(const QString &resumeId) {
        resume = resumeId;
        const auto saved = store.Load(resume);
        if (!resume.isEmpty() && !Defguard::activationPending(saved)) {
            emit finished(resume, {});
            return;
        }
        invitation = !resume.isEmpty();
        proxy = saved.value("proxy_url").toString();
        deviceName = saved.value("device").toObject().value("name").toString("Throne");
        showAccess();
    }

    void Enrollment::showAccess() {
        clearSession();
        auto *inputs = new QWidget(this);
        auto *form = newForm(inputs);
        purpose = new QComboBox(inputs);
        purpose->setObjectName("dgPurpose");
        purpose->addItem(tr("Add device (Client Activation)"));
        purpose->addItem(tr("Activate account by invitation"));
        purpose->setCurrentIndex(invitation ? 1 : 0);
        edge = new QLineEdit(proxy, inputs);
        edge->setObjectName("dgProxy");
        edge->setPlaceholderText("https://vpn.example.org");
        edge->setReadOnly(!resume.isEmpty());
        token = new QLineEdit(inputs);
        token->setObjectName("dgToken");
        token->setEchoMode(QLineEdit::Password);
        name = new QLineEdit(deviceName, inputs);
        name->setObjectName("dgDeviceName");
        name->setReadOnly(!resume.isEmpty());
        form->addRow(tr("Token purpose"), purpose);
        form->addRow(tr("Defguard Edge HTTPS URL"), edge);
        form->addRow(tr("One-time token"), token);
        form->addRow(tr("Device name"), name);
        auto *hint = message({}, inputs);
        form->addRow(hint);
        const auto update = [this, hint] {
            invitation = purpose->currentIndex() == 1;
            hint->setText(invitation
                ? tr("If Defguard requires MFA, you will set it up after registering the device.")
                : tr("Adding a device leaves account MFA unchanged. For initial MFA setup, use an account invitation."));
        };
        update();
        connect(purpose, &QComboBox::currentIndexChanged, inputs, [this, update] { update(); emit changed(); });
        for (auto *field : {edge, token, name}) {
            connect(field, &QLineEdit::textChanged, this, [this] {
                notice->hide();
                emit changed();
            });
        }
        inputs->setFocusProxy(proxy.isEmpty() ? edge : token);
        setPage(Step::Access, inputs);
    }

    void Enrollment::checkToken() {
        proxy = edge->text().trimmed();
        deviceName = name->text().trimmed();
        const auto start = request("enrollment_start", proxy, {{"token", token->text().trimmed()}}, {});
        token->clear();
        if (!start.error.isEmpty()) return showError(enrollmentError(start));
        const auto user = start.body.value("user").toObject();
        const auto settings = start.body.value("settings").toObject();
        const auto instance = start.body.value("instance").toObject();
        if (user.isEmpty() || settings.isEmpty() || settings.value("admin_device_management").toBool() ||
            instance.value("username").toString().isEmpty() || instance.value("id").toString().isEmpty() ||
            !Defguard::policyError(start.body, {}).isEmpty()) {
            return showError(tr("The server did not allow client-managed device enrollment; contact your administrator."));
        }
        const auto action = Defguard::enrollmentAction(user, invitation);
        if (action == Defguard::EnrollmentAction::Unknown)
            return showError(tr("Defguard did not confirm the account status. Check the Core and Edge versions with your administrator. No device or account changes were requested."));
        if (!resume.isEmpty() && !Defguard::matchesEnrollment(store.Load(resume), start.body, proxy, deviceName))
            return showError(tr("The token belongs to a different account."));

        activate = action == Defguard::EnrollmentAction::ActivateAccount;
        needsPassword = activate && !user.value("password_management_disabled").toBool();
        session = start.body;
        cookie = start.cookie;
        taken = user.value("device_names").toArray();
        // Cache identities, not private keys, while editing the suggested name.
        for (const auto &candidate : store.Ids()) {
            const auto local = store.Load(candidate);
            const auto label = local.value("device").toObject().value("name").toString().trimmed();
            if (Defguard::matchesEnrollment(local, session, proxy, label))
                savedIds.insert(label.toCaseFolded(), candidate);
        }
        showConfirmation();
    }

    void Enrollment::resolveName() {
        id = resume;
        const bool takenName = Defguard::availableDeviceName(deviceName, taken) != deviceName;
        if (id.isEmpty() && (takenName || !session.value("user").toObject().contains("device_names")))
            id = savedIds.value(deviceName.toCaseFolded());
    }

    void Enrollment::showConfirmation() {
        const auto user = session.value("user").toObject();
        const auto account = session.value("instance").toObject().value("username").toString();
        auto *inputs = new QWidget(this);
        auto *form = newForm(inputs);
        form->addRow(tr("Server"), message(QUrl(proxy).host(), inputs));
        form->addRow(tr("Account"), message(account, inputs));
        resolveName();
        const auto requested = deviceName;
        if (id.isEmpty()) deviceName = Defguard::availableDeviceName(requested, taken);
        const auto suggested = deviceName;
        name = new QLineEdit(deviceName, inputs);
        name->setObjectName("dgDeviceName");
        name->setReadOnly(!resume.isEmpty());
        form->addRow(tr("Device name"), name);
        auto *reason = message({}, inputs);
        form->addRow(reason);
        const auto explainName = [this, reason, requested, suggested] {
            deviceName = name->text().trimmed();
            resolveName();
            QString hint;
            if (!id.isEmpty()) hint = tr("Throne will verify the public key of the saved device with Defguard.");
            else if (Defguard::availableDeviceName(deviceName, taken) != deviceName) hint = tr("This name is already in use.");
            else if (deviceName == suggested && requested != suggested)
                hint = tr("The name “%1” is taken. Confirm the suggested name or enter another one.").arg(requested);
            reason->setText(hint);
            reason->setVisible(!hint.isEmpty());
        };
        explainName();
        connect(name, &QLineEdit::textChanged, inputs, [this, explainName] { explainName(); emit changed(); });
        QString policy;
        if (activate) {
            if (needsPassword) policy = tr("Set a new password to activate this account.");
            if (session.value("settings").toObject().value("mfa_required").toBool()) {
                if (!policy.isEmpty()) policy += ' ';
                policy += tr("Set up MFA after registering the device.");
            }
            if (policy.isEmpty()) policy = tr("Registering the device will activate this account.");
        } else if (!user.value("enrolled").toBool()) {
            policy = tr("Defguard reports unfinished account setup. Continue only if you copied the token from My Profile → Devices → Client Activation. Throne will not change your password or MFA settings.");
        } else {
            policy = tr("This account is already active. Adding the device will not change MFA.");
        }
        form->addRow(message(policy, inputs));
        form->addRow(message(tr("Throne stores device keys and any refresh token without encryption in throne.db "
                                "and includes them in profile backups. The one-time token is not saved."), inputs));
        if (resume.isEmpty()) {
            inputs->setFocusProxy(name);
            name->selectAll();
        }
        setPage(Step::Confirm, inputs);
    }

    void Enrollment::showPassword(bool retry) {
        const auto account = session.value("instance").toObject().value("username").toString();
        auto *fields = new PasswordPage(account + " · " + QUrl(proxy).host(), retry, this);
        fields->changed = [this] { emit changed(); };
        setPage(retry ? Step::RetryPassword : Step::Password, fields);
    }

    DefguardAuth::Reply Enrollment::networkInfo() {
        const auto pubkey = device.value("device").toObject().value("pubkey");
        return request("enrollment_network_info", proxy, {{"pubkey", pubkey}}, cookie);
    }

    void Enrollment::registerDevice() {
        const auto user = session.value("user").toObject();
        const bool reuse = !id.isEmpty();
        Reply result;
        if (reuse) {
            // A local name is a hint only. Pin the actual account and public key
            // again after confirmation, before accepting updated credentials.
            device = store.Load(id);
            if (!Defguard::matchesEnrollment(device, session, proxy, deviceName))
                return showError(tr("The saved device changed. Go back and check the token again."));
            if (!activate && !user.value("enrolled").toBool() && Defguard::activationPending(device))
                return showError(tr("Account activation for this device is still pending. Finish it in Defguard before using Client Activation."));
            result = networkInfo();
            if (result.status == 404)
                return showError(tr("The saved device was not found on this server. Check it in Defguard or register a different name."));
        } else {
            const auto keys = request("keygen", {}, {}, {});
            const auto pubkey = keys.body.value("public_key").toString();
            const auto privateKey = keys.body.value("private_key").toString();
            if (!keys.error.isEmpty() || !Defguard::validKey(pubkey) || !Defguard::validKey(privateKey))
                return showError(tr("Could not generate WireGuard keys"));
            result = request("enrollment_create_device", proxy, {{"name", deviceName}, {"pubkey", pubkey}}, cookie);
            if (result.reason == "name_taken") {
                password = QJsonValue::Null;
                taken.append(deviceName);
                return showConfirmation();
            }
            device = {{"instance", session.value("instance")}, {"device", QJsonObject{{"pubkey", pubkey}}},
                      {"proxy_url", proxy}, {"private_key", privateKey}};
        }
        if (!result.error.isEmpty()) {
            const auto error = (reuse ? tr("Could not verify the saved device.") : tr("Could not create the device."))
                               + " " + enrollmentError(result);
            showAccess();
            return showError(error);
        }

        // Persist the key before account activation. A cancelled/failed setup
        // must be resumable without registering a second device.
        if (!reuse) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto update = activate ? DeviceUpdate::PendingActivation : clientDeviceUpdate(session);
        if (const auto error = store.Apply(id, device, result.body, update); !error.isEmpty()) {
            showAccess();
            return showError(reuse ? error : error + tr("\nCheck the newly created device in Defguard before trying again."));
        }
        if (!activate) return complete();
        const auto settings = session.value("settings").toObject();
        if (!settings.value("mfa_required").toBool()) return activateAccount();

        const auto configured = session.value("instance").toObject().value("mfa_user_state").toObject()
                                    .value("configured_methods").toArray();
        const bool emailAllowed = settings.value("smtp_configured").toBool();
        if (!emailAllowed && !configured.contains(0)) return beginMfa();
        auto *fields = new MethodPage(emailAllowed, configured.contains(0), this);
        fields->changed = [this] { emit changed(); };
        setPage(Step::Method, fields);
    }

    void Enrollment::beginMfa() {
        factor = step == Step::Method ? static_cast<MethodPage *>(page)->method() : Defguard::EnrollmentFactor::Totp;
        const auto reply = request("enrollment_register_mfa_start", proxy, Defguard::enrollmentMfaRequest(factor), cookie);
        if (!reply.error.isEmpty()) return complete(tr("Could not start MFA setup.") + " " + enrollmentError(reply));
        QString secret;
        if (factor == Defguard::EnrollmentFactor::Totp) {
            secret = reply.body.value("totp_secret").toString();
            if (secret.isEmpty()) return complete(tr("The server did not provide TOTP setup information."));
        }
        auto *fields = new CodePage(secret, this);
        fields->changed = [this] { emit changed(); };
        setPage(Step::Code, fields);
    }

    void Enrollment::verifyCode() {
        auto *fields = static_cast<CodePage *>(page);
        const auto reply = request("enrollment_register_mfa_finish", proxy,
                                   Defguard::enrollmentMfaRequest(factor, fields->code()), cookie);
        if (reply.status == 400 && reply.reason == "invalid_code") return fields->rejectCode();
        if (!reply.error.isEmpty()) return complete(tr("Could not confirm the MFA code.") + " " + enrollmentError(reply));
        for (const auto &value : reply.body.value("recovery_codes").toArray()) codes << value.toString();
        if (Defguard::needsEnrollmentRefresh(device)) {
            const auto info = networkInfo();
            if (info.error.isEmpty()) {
                const auto error = store.Apply(id, device, info.body, DeviceUpdate::PendingActivation);
                if (!error.isEmpty()) return complete(error);
            } else if (!info.status || info.reason == "invalid_session") {
                return complete(enrollmentError(info));
            } else {
                refreshFailed = true;
            }
        }
        activateAccount();
    }

    void Enrollment::activateAccount() {
        const auto reply = request("enrollment_activate_user", proxy,
                                   {{"password", password}, {"phone_number", QJsonValue::Null}}, cookie);
        const bool supplied = password.isString();
        password = QJsonValue::Null;
        if (!reply.error.isEmpty()) {
            if (supplied && reply.status == 400 && reply.reason == "weak_password") {
                // Don't lose issued recovery codes if the user cancels password retry.
                if (codes.isEmpty()) return showPassword(true);
                retryPassword = true;
                setPage(Step::Recovery, new RecoveryPage(codes, this));
                codes.clear();
                return;
            }
            return complete(tr("Could not activate the account.") + " " + enrollmentError(reply));
        }
        complete(store.Apply(id, device, device, DeviceUpdate::Activated));
    }

    void Enrollment::complete(const QString &error) {
        warning = error;
        if (!warning.isEmpty() && Defguard::activationPending(store.Load(id)))
            warning += tr("\nThe device key is saved. Select Continue enrollment to resume with a valid token.");
        if (warning.isEmpty() && refreshFailed)
            warning = tr("The account is active, but MFA settings could not be updated. Refresh locations before connecting.");
        if (codes.isEmpty()) return finish();
        // Codes are returned by MFA setup, even if final activation fails.
        setPage(Step::Recovery, new RecoveryPage(codes, this));
        codes.clear();
        if (!warning.isEmpty()) showError(warning);
    }

    void Enrollment::finish() {
        const auto saved = id;
        const auto result = warning;
        clearSession();
        setPage(Step::Done, nullptr);
        emit finished(saved, result);
    }

    bool Enrollment::showingCodes() const {
        return step == Step::Recovery;
    }

    bool Enrollment::canAdvance() const {
        switch (step) {
        case Step::Access:
            return Defguard::validProxy(edge->text().trimmed()) && !token->text().trimmed().isEmpty() &&
                   !name->text().trimmed().isEmpty();
        case Step::Confirm:
            return !deviceName.isEmpty() && (!id.isEmpty() || Defguard::availableDeviceName(deviceName, taken) == deviceName);
        case Step::Password:
        case Step::RetryPassword: return static_cast<PasswordPage *>(page)->valid();
        case Step::Method: return static_cast<MethodPage *>(page)->valid();
        case Step::Code: return static_cast<CodePage *>(page)->valid();
        case Step::Recovery: return true;
        case Step::Done: return false;
        }
        return false;
    }

    QString Enrollment::actionText() const {
        switch (step) {
        case Step::Access: return tr("Check token");
        case Step::Confirm:
            if (needsPassword) return tr("Set password");
            [[fallthrough]];
        case Step::Password: return id.isEmpty() ? tr("Register device") : tr("Use saved device");
        case Step::Method: return tr("Continue");
        case Step::Code: return tr("Confirm code");
        case Step::RetryPassword: return tr("Activate account");
        case Step::Recovery: return tr("Codes saved");
        case Step::Done: return {};
        }
        return {};
    }

    void Enrollment::advance() {
        if (!canAdvance()) return;
        notice->hide();
        switch (step) {
        case Step::Access: return checkToken();
        case Step::Confirm:
            if (needsPassword) return showPassword(false);
            return registerDevice();
        case Step::Password:
        case Step::RetryPassword:
            password = static_cast<PasswordPage *>(page)->password();
            if (step == Step::RetryPassword) return activateAccount();
            return registerDevice();
        case Step::Method: return beginMfa();
        case Step::Code: return verifyCode();
        case Step::Recovery:
            if (retryPassword) {
                retryPassword = false;
                return showPassword(true);
            }
            return finish();
        case Step::Done: return;
        }
    }

    bool Enrollment::canBack() const {
        return step == Step::Confirm || step == Step::Password;
    }

    void Enrollment::back() {
        if (step == Step::Confirm) showAccess();
        else if (step == Step::Password) {
            password = QJsonValue::Null;
            showConfirmation();
        }
    }
} // namespace DefguardUI
