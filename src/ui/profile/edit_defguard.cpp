#include "include/ui/profile/edit_defguard.h"
#include "include/database/entities/Profile.h"
#include "include/global/Configs.hpp"
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHostAddress>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>

namespace {
    QString secretDir() {
        return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/defguard-devices";
    }

    QString credentialPath(const QString &id) {
        const auto parsed = QUuid(id);
        if (parsed.isNull() || parsed.toString(QUuid::WithoutBraces) != id)
            return {};
        return secretDir() + "/" + id + ".json";
    }

    QJsonObject loadDevice(const QString &id) {
        const auto path = credentialPath(id);
        if (path.isEmpty() || QFileInfo(path).isSymLink())
            return {};
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 4 * 1024 * 1024)
            return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    bool saveDevice(const QString &id, const QJsonObject &obj) {
        const auto path = credentialPath(id);
        if (path.isEmpty() || QFileInfo(path).isSymLink())
            return false;
        if (!QDir().mkpath(secretDir()) || QFileInfo(secretDir()).isSymLink())
            return false;
#ifndef Q_OS_WIN
        if (!QFile::setPermissions(secretDir(),
                                   QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
            return false;
#endif
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return false;
#ifndef Q_OS_WIN
        if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return false;
#endif
        const auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        return file.write(bytes) == bytes.size() && file.commit();
    }

    struct Reply {
        QJsonObject body;
        QString cookie;
        QString error;
        int status = 0;
    };
    Reply call(const QString &operation, const QString &proxy = {}, const QJsonObject &body = {},
               const QString &cookie = {}) {
        QProcess process;
        auto directory = QApplication::applicationDirPath();
        QString binary = "ThroneDefguard";
#ifdef Q_OS_WIN
        binary += ".exe";
#endif
        auto program = directory + "/" + binary;
        if (!QFileInfo(program).isExecutable())
            program = directory + "/core/" + binary;
        process.start(program, QStringList{});

        if (!process.waitForStarted(3000))
            return {{}, {}, QObject::tr("Cannot start the unprivileged ThroneDefguard helper")};
        process.write(
            QJsonDocument(
                QJsonObject{{"operation", operation}, {"proxy_url", proxy}, {"cookie", cookie}, {"body", body}})
                .toJson(QJsonDocument::Compact));
        process.closeWriteChannel();
        if (!process.waitForFinished(35000)) {
            process.kill();
            process.waitForFinished(1000);
            return {{}, {}, QObject::tr("Defguard request timed out")};
        }
        if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
            return {{}, {}, QObject::tr("Defguard control process failed")};
        const auto obj = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        if (obj.isEmpty())
            return {{}, {}, QObject::tr("Invalid response from Defguard control process")};
        return {obj.value("body").toObject(), obj.value("cookie").toString(), obj.value("error").toString(),
                obj.value("status").toInt()};
    }
    QString networkID(const QJsonObject &config) { return QString::number(config.value("network_id").toInteger(-1)); }

    bool validKey(const QString &value) {
        const auto bytes = QByteArray::fromBase64(value.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        return bytes.size() == 32 && bytes != QByteArray(32, '\0');
    }
    bool validCIDR(const QString &value) {
        auto parts = value.split('/');
        if (parts.size() != 2)
            return false;
        QHostAddress ip;
        if (!ip.setAddress(parts.first()))
            return false;
        bool numeric = false;
        int prefix = parts.last().toInt(&numeric);
        return numeric && prefix >= 0 && prefix <= (ip.protocol() == QAbstractSocket::IPv4Protocol ? 32 : 128);
    }
    QJsonArray cidrs(const QString &value, bool *ok, bool address = false) {
        QJsonArray result;
        for (auto part : value.split(',', Qt::SkipEmptyParts)) {
            part = part.trimmed();
            if (address && !part.contains('/')) {
                QHostAddress ip;
                if (ip.setAddress(part))
                    part += ip.protocol() == QAbstractSocket::IPv4Protocol ? "/32" : "/128";
            }
            if (!validCIDR(part)) {
                *ok = false;
                return {};
            }
            result.append(part);
        }
        if (result.isEmpty())
            *ok = false;
        return result;
    }

    QString policyError(const QJsonObject &device, const QJsonObject &location) {
        const auto instance = device.value("instance").toObject();
        const auto traffic =
            instance.value("client_traffic_policy").toInt(instance.value("disable_all_traffic").toBool() ? 1 : 0);
        if (traffic != 0 || instance.value("disable_tunnels").toBool())
            return QObject::tr("This Defguard instance enforces a routing or tunnel policy that the Throne integration "
                               "does not support. Use the official client.");
        if (location.value("posture_check_required").toBool() || location.value("service_location_mode").toInt() > 1)
            return QObject::tr("Device posture or service-location policies require the official Defguard client.");
        return {};
    }

    QJsonObject selectedLocation(const QJsonObject &device, const QString &id) {
        for (const auto &v : device.value("configs").toArray()) {
            auto loc = v.toObject();
            if (networkID(loc) == id)
                return loc;
        }
        return {};
    }

    // Accept only a valid completed response for the selected code-based step(s).
    // Unsupported steps deliberately fail closed, never falling back to legacy.
    QString authorizePSK(const QJsonObject &device, const QJsonObject &loc, const QString &proxy, QWidget *parent,
                         QString *error) {
        const auto pubkey = device.value("device").toObject().value("pubkey").toString();
        const auto instance = device.value("instance").toObject();
        const bool multi = instance.value("mfa_user_state").isObject();
        const auto steps = loc.value("steps").toArray();
        const auto mode = loc.value("location_mfa_mode").toInt(0);
        bool required = !steps.isEmpty() || loc.value("mfa_enabled").toBool() || mode > 1;
        if (mode > 3 || (!multi && !loc.value("mfa_enabled").isBool() && !loc.value("location_mfa_mode").isDouble())) {
            *error = QObject::tr("Unrecognized MFA configuration");
            return {};
        }
        if (multi && !required && mode != 1 && !loc.value("steps").isArray()) {
            *error = QObject::tr("Cannot determine MFA requirements for this location");
            return {};
        }
        if (!required) {
            const auto psk = loc.value("preshared_key").toString();
            if (!psk.isEmpty() && !validKey(psk))
                *error = QObject::tr("Invalid static WireGuard key");
            return psk;
        }
        QJsonArray plan;
        QStringList labels;
        if (multi) {
            if (steps.isEmpty()) {
                *error = QObject::tr("Server did not provide an MFA step plan");
                return {};
            }
            for (const auto &step : steps) {
                QStringList options;
                QList<int> values;
                for (const auto &val : step.toObject().value("methods").toArray()) {
                    const auto obj = val.toObject();
                    const int method = obj.value("method").toInt(-1);
                    if (!obj.value("configured").toBool() || method < 0 || method > 2)
                        continue;
                    options << QStringList{"TOTP", "Email", "OIDC"}[method];
                    values << method;
                }
                if (options.isEmpty()) {
                    *error = QObject::tr("Required MFA method is not implemented in Throne");
                    return {};
                }
                bool ok = true;
                auto picked = options.size() == 1 ? options.first()
                                                  : QInputDialog::getItem(parent, QObject::tr("Defguard MFA"),
                                                                          QObject::tr("Choose authentication method"),
                                                                          options, 0, false, &ok);
                if (!ok) {
                    *error = QObject::tr("MFA cancelled");
                    return {};
                }
                labels << picked;
                plan.append(values.at(options.indexOf(picked)));
            }
        } else {
            if (mode == 3) {
                plan.append(2);
                labels << "OIDC";
            } else {
                bool ok = false;
                const auto selected = QInputDialog::getItem(parent, QObject::tr("Defguard MFA"),
                                                            QObject::tr("Choose authentication method"),
                                                            {"TOTP", "Email"}, 0, false, &ok);
                if (!ok) {
                    *error = QObject::tr("MFA cancelled");
                    return {};
                }
                labels << selected;
                plan.append(selected == "TOTP" ? 0 : 1);
            }
        }
        QJsonObject startBody{
            {"location_id", loc.value("network_id")}, {"pubkey", pubkey}, {"posture_data", QJsonValue::Null}};
        if (multi)
            startBody["selected_methods"] = plan;
        else
            startBody["method"] = plan.first();
        auto start = call(multi ? "mfa_flow_start" : "mfa_start", proxy, startBody);
        if (!start.error.isEmpty()) {
            *error = start.error;
            return {};
        }
        auto data = multi ? start.body.value("outcome").toObject().value("Accepted").toObject() : start.body;
        const auto token = data.value("token").toString();
        auto attempt = data.value("first_step").toObject().value("step_attempt_id").toString();
        if (token.isEmpty() || (multi && attempt.isEmpty())) {
            *error = QObject::tr("Defguard did not accept the MFA plan");
            return {};
        }
        for (qsizetype i = 0; i < plan.size(); ++i) {
            QJsonObject finish{{"token", token}};
            if (multi)
                finish["step_attempt_id"] = attempt;
            const auto method = plan.at(i).toInt();
            if (method == 2) {
                QUrl base(proxy);
                auto path = base.path();
                if (!path.endsWith('/'))
                    path += '/';
                base.setPath(path + "openid/mfa");
                QUrlQuery query;
                query.addQueryItem("token", token);
                if (multi)
                    query.addQueryItem("step_attempt_id", attempt);
                base.setQuery(query);
                if (!QDesktopServices::openUrl(base)) {
                    *error = QObject::tr("Could not open browser for Defguard SSO");
                    return {};
                }
                if (multi)
                    finish["submission"] = QJsonValue::Null;
                else
                    finish["code"] = QJsonValue::Null;
            } else {
                bool ok = false;
                auto code = QInputDialog::getText(
                    parent, QObject::tr("Defguard MFA"),
                    QObject::tr("Enter %1 code for %2").arg(labels.at(i), loc.value("network_name").toString()),
                    QLineEdit::Password, {}, &ok);
                if (!ok || code.trimmed().isEmpty()) {
                    *error = QObject::tr("MFA cancelled");
                    return {};
                }
                if (multi)
                    finish["submission"] = QJsonObject{{"Code", QJsonObject{{"code", code.trimmed()}}}};
                else
                    finish["code"] = code.trimmed();
            }
            Reply result;
            QElapsedTimer timer;
            timer.start();
            QProgressDialog wait(QObject::tr("Waiting for Defguard SSO approval…"), QObject::tr("Cancel"), 0, 0,
                                 parent);
            wait.setWindowModality(Qt::WindowModal);
            if (method == 2)
                wait.show();
            do {
                result = call(multi ? "mfa_step_finish" : "mfa_finish", proxy, finish);
                const bool awaiting =
                    multi &&
                    result.body.value("result").toObject().value("outcome").toObject().contains("AwaitingExternal");
                if (method != 2 || (!awaiting && result.status != 428))
                    break;
                for (int n = 0; n < 50 && !wait.wasCanceled(); ++n) {
                    QApplication::processEvents();
                    QThread::msleep(100);
                }
            } while (!wait.wasCanceled() && timer.elapsed() < 300000);
            if (method == 2 && (wait.wasCanceled() || timer.elapsed() >= 300000)) {
                *error = QObject::tr("Defguard SSO cancelled or timed out");
                return {};
            }
            if (!result.error.isEmpty()) {
                *error = result.error;
                return {};
            }
            const auto outcome = result.body.value("result").toObject().value("outcome").toObject();
            const auto psk = multi ? outcome.value("Completed").toObject().value("preshared_key").toString()
                                   : result.body.value("preshared_key").toString();
            if (i == plan.size() - 1) {
                if (!validKey(psk)) {
                    *error = QObject::tr("MFA did not complete with a valid session key");
                    return {};
                }
                return psk;
            }
            if (!multi || !outcome.contains("Advanced") ||
                outcome.value("Advanced").toObject().value("next_step").toInt(-1) != i + 1) {
                *error = QObject::tr("Unexpected MFA step response");
                return {};
            }
            auto next = call("mfa_step_start", proxy, {{"token", token}, {"method", plan.at(i + 1)}});
            attempt = next.body.value("started").toObject().value("step_attempt_id").toString();
            if (!next.error.isEmpty() || attempt.isEmpty()) {
                *error = QObject::tr("Could not start the next MFA step");
                return {};
            }
        }
        *error = QObject::tr("MFA did not complete");
        return {};
    }
} // namespace

namespace DefguardUI {
    Configs::BuildResult authorize(Configs::defguard &profile, QWidget *parent) {
        auto device = loadDevice(profile.credentialID);
        if (device.isEmpty())
            return {{}, QObject::tr("Defguard device credentials are missing; re-enroll on this computer")};
        const auto proxy = device.value("proxy_url").toString();
        // Configuration polling is required for enterprise instances where the
        // server provides it; never silently continue after a rejected refresh.
        const auto instance = device.value("instance").toObject();
        if (instance.value("enterprise_enabled").toBool()) {
            const auto token = device.value("token").toString();
            if (token.isEmpty())
                return {{}, QObject::tr("Defguard polling token is missing")};
            auto refresh = call("poll", proxy, {{"token", token}});
            const auto fresh = refresh.body.value("device_config").toObject();
            if (!refresh.error.isEmpty() || fresh.isEmpty() ||
                fresh.value("device").toObject().value("pubkey").toString() !=
                    device.value("device").toObject().value("pubkey").toString())
                return {{}, QObject::tr("Defguard configuration refresh failed")};
            auto updated = fresh;
            updated["proxy_url"] = proxy;
            updated["private_key"] = device.value("private_key");
            if (updated.value("token").toString().isEmpty())
                updated["token"] = token;
            device = updated;
        }
        const auto loc = selectedLocation(device, profile.locationID);
        if (loc.isEmpty())
            return {{}, QObject::tr("Defguard location is no longer available")};
        auto error = policyError(device, loc);
        if (!error.isEmpty())
            return {{}, error};
        const auto privateKey = device.value("private_key").toString();
        const auto publicKey = loc.value("pubkey").toString();
        if (!validKey(privateKey) || !validKey(publicKey))
            return {{}, QObject::tr("Invalid WireGuard credentials")};
        auto endpoint = QUrl("udp://" + loc.value("endpoint").toString());
        if (!endpoint.isValid() || endpoint.host().isEmpty() || endpoint.port() < 1 || endpoint.port() > 65535 ||
            !endpoint.userInfo().isEmpty() || !endpoint.path().isEmpty() || endpoint.hasQuery() ||
            endpoint.hasFragment())
            return {{}, QObject::tr("Invalid Defguard WireGuard endpoint")};
        bool ok = true;
        auto addresses = cidrs(loc.value("assigned_ip").toString(), &ok, true);
        auto allowed = cidrs(loc.value("allowed_ips").toString(), &ok);
        if (!ok)
            return {{}, QObject::tr("Invalid or empty Defguard addresses/allowed IPs")};
        auto psk = authorizePSK(device, loc, proxy, parent, &error);
        if (!error.isEmpty())
            return {{}, error};
        QJsonObject peer{{"address", endpoint.host()},
                         {"port", endpoint.port()},
                         {"public_key", publicKey},
                         {"allowed_ips", allowed}};
        if (!psk.isEmpty())
            peer["pre_shared_key"] = psk;
        auto keepalive = loc.value("keepalive_interval").toInt(25);
        if (keepalive > 0)
            peer["persistent_keepalive_interval"] = keepalive;
        return {QJsonObject{{"type", "wireguard"},
                            {"address", addresses},
                            {"private_key", privateKey},
                            {"mtu", loc.value("mtu").toInt(1420)},
                            {"peers", QJsonArray{peer}}},
                {}};
    }
} // namespace DefguardUI

EditDefguard::EditDefguard(QWidget *parent) : QWidget(parent) {
    auto form = new QFormLayout(this);
    instances = new QComboBox(this);
    locations = new QComboBox(this);
    enrollButton = new QPushButton(tr("Enroll Defguard device…"), this);
    form->addRow(tr("Device"), instances);
    form->addRow(tr("VPN location"), locations);
    form->addRow(enrollButton);
    auto *details = new QLabel(this);
    details->setWordWrap(true);
    details->setTextFormat(Qt::PlainText);
    form->addRow(tr("Network information"), details);
    connect(locations, &QComboBox::currentIndexChanged, this, [this, details] {
        auto loc =
            selectedLocation(loadDevice(instances->currentData().toString()), locations->currentData().toString());
        details->setText(
            loc.isEmpty()
                ? QString()
                : tr("Allowed IPs: %1\nAdvertised DNS: %2\nConfigure private DNS in the routing profile as needed.")
                      .arg(loc.value("allowed_ips").toString(), loc.value("dns").toString()));
    });
    connect(instances, &QComboBox::currentIndexChanged, this, [this] { reloadLocations(); });
    connect(enrollButton, &QPushButton::clicked, this, [this] { enroll(); });
}
void EditDefguard::onStart(std::shared_ptr<Configs::Profile> profile) {
    ent = profile;
    auto dg = dynamic_cast<Configs::defguard *>(ent->outbound.get());
    if (!dg)
        return;
    reloadInstances(dg->credentialID);
    reloadLocations(dg->locationID);
}
void EditDefguard::reloadInstances(const QString &chosen) {
    instances->clear();
    for (const auto &name : QDir(secretDir()).entryList({"*.json"}, QDir::Files)) {
        auto id = name;
        id.chop(5);
        auto device = loadDevice(id);
        if (device.isEmpty())
            continue;
        auto instance = device.value("instance").toObject();
        instances->addItem(instance.value("name").toString() + " / " + instance.value("username").toString(), id);
    }
    auto idx = instances->findData(chosen);
    if (idx >= 0)
        instances->setCurrentIndex(idx);
    reloadLocations();
}
void EditDefguard::reloadLocations(const QString &chosen) {
    locations->clear();
    const auto device = loadDevice(instances->currentData().toString());
    for (const auto &v : device.value("configs").toArray()) {
        auto loc = v.toObject();
        if (loc.isEmpty() || networkID(loc) == "-1" || !policyError(device, loc).isEmpty())
            continue;
        locations->addItem(loc.value("network_name").toString(), networkID(loc));
    }
    const auto idx = locations->findData(chosen);
    if (idx >= 0)
        locations->setCurrentIndex(idx);
}
bool EditDefguard::onEnd() {
    if (!ent || instances->currentIndex() < 0 || locations->currentIndex() < 0) {
        QMessageBox::warning(this, tr("Defguard"), tr("Enroll a device and select a supported location first."));
        return false;
    }
    auto dg = dynamic_cast<Configs::defguard *>(ent->outbound.get());
    if (!dg)
        return false;
    dg->credentialID = instances->currentData().toString();
    dg->locationID = locations->currentData().toString();
    dg->locationName = locations->currentText();
    return true;
}
void EditDefguard::enroll() {
    bool ok = false;
    const auto proxy = QInputDialog::getText(this, tr("Defguard enrollment"), tr("Defguard Edge HTTPS URL"),
                                             QLineEdit::Normal, {}, &ok)
                           .trimmed();
    if (!ok || proxy.isEmpty())
        return;
    const auto token =
        QInputDialog::getText(this, tr("Defguard enrollment"), tr("One-time device activation / enrollment token"),
                              QLineEdit::Password, {}, &ok);
    if (!ok || token.isEmpty())
        return;
    auto start = call("enrollment_start", proxy, {{"token", token}});
    if (!start.error.isEmpty()) {
        QMessageBox::warning(this, tr("Defguard enrollment"), start.error);
        return;
    }
    auto user = start.body.value("user").toObject();
    auto settings = start.body.value("settings").toObject();
    if (user.isEmpty() || settings.isEmpty() || settings.value("admin_device_management").toBool() ||
        !policyError(start.body, {}).isEmpty()) {
        QMessageBox::warning(
            this, tr("Defguard enrollment"),
            tr("The server did not allow client-managed device enrollment; contact your administrator."));
        return;
    }
    const auto name =
        QInputDialog::getText(this, tr("Defguard enrollment"), tr("New device name"), QLineEdit::Normal, "Throne", &ok)
            .trimmed();
    if (!ok || name.isEmpty())
        return;
    auto keys = call("keygen");
    auto pubkey = keys.body.value("public_key").toString();
    auto privateKey = keys.body.value("private_key").toString();
    if (!keys.error.isEmpty() || !validKey(pubkey) || !validKey(privateKey)) {
        QMessageBox::warning(this, tr("Defguard enrollment"), tr("Could not generate WireGuard keys"));
        return;
    }
    if (QMessageBox::question(this, tr("Defguard enrollment"),
                              tr("Register device %1 on the selected Defguard instance?").arg(name)) !=
        QMessageBox::Yes)
        return;
    auto reg = call("enrollment_create_device", proxy, {{"name", name}, {"pubkey", pubkey}}, start.cookie);
    if (!reg.error.isEmpty() || reg.body.value("device").toObject().value("pubkey").toString() != pubkey ||
        reg.body.value("instance").toObject().isEmpty()) {
        QMessageBox::warning(this, tr("Defguard enrollment"),
                             tr("Device creation did not return matching credentials."));
        return;
    }
    auto device = reg.body;
    if (!user.value("enrolled").toBool()) {
        // Same order as the official client: create device, set up required
        // MFA, activate the user. Never skip a required enrollment factor.
        const auto abort = [this](const QString &message) {
            QMessageBox::warning(
                this, tr("Defguard enrollment"),
                message + tr("\nThe device may already exist; contact your administrator to complete or remove it."));
        };
        QJsonValue password = QJsonValue::Null;
        if (!user.value("password_management_disabled").toBool()) {
            const auto first = QInputDialog::getText(this, tr("Defguard enrollment"), tr("Create account password"),
                                                     QLineEdit::Password, {}, &ok);
            if (!ok || first.isEmpty()) {
                abort(tr("Account activation cancelled."));
                return;
            }
            const auto second = QInputDialog::getText(this, tr("Defguard enrollment"), tr("Confirm account password"),
                                                      QLineEdit::Password, {}, &ok);
            if (!ok || first != second) {
                abort(tr("Passwords do not match."));
                return;
            }
            password = first;
        }
        if (settings.value("mfa_required").toBool()) {
            QString method = "totp";
            if (settings.value("smtp_configured").toBool()) {
                auto chosen = QInputDialog::getItem(this, tr("Defguard enrollment"), tr("Set up MFA"),
                                                    {"TOTP", "Email"}, 0, false, &ok);
                if (!ok) {
                    abort(tr("MFA setup cancelled."));
                    return;
                }
                method = chosen == "Email" ? "email" : "totp";
            }
            auto setup = call("enrollment_register_mfa_start", proxy, {{"method", method}}, start.cookie);
            if (!setup.error.isEmpty()) {
                abort(setup.error);
                return;
            }
            if (method == "totp") {
                auto secret = setup.body.value("totp_secret").toString();
                if (secret.isEmpty()) {
                    abort(tr("The server did not provide TOTP setup information."));
                    return;
                }
                QMessageBox setupBox(QMessageBox::Information, tr("Set up TOTP"),
                                     tr("Add this secret to your authenticator:"), QMessageBox::Ok, this);
                setupBox.setInformativeText(secret);
                setupBox.setTextFormat(Qt::PlainText);
                setupBox.setTextInteractionFlags(Qt::TextSelectableByMouse);
                setupBox.exec();
            }
            auto code = QInputDialog::getText(this, tr("Defguard enrollment"), tr("Enter the verification code"),
                                              QLineEdit::Password, {}, &ok);
            if (!ok || code.isEmpty()) {
                abort(tr("MFA setup cancelled."));
                return;
            }
            auto confirmed =
                call("enrollment_register_mfa_finish", proxy, {{"method", method}, {"code", code}}, start.cookie);
            if (!confirmed.error.isEmpty()) {
                abort(confirmed.error);
                return;
            }
            QStringList codes;
            for (const auto &value : confirmed.body.value("recovery_codes").toArray())
                codes << value.toString();
            if (!codes.isEmpty()) {
                QMessageBox recovery(QMessageBox::Information, tr("Recovery codes"),
                                     tr("Save these codes in a secure place. They will not be stored by Throne."),
                                     QMessageBox::Ok, this);
                recovery.setInformativeText(codes.join('\n'));
                recovery.setTextFormat(Qt::PlainText);
                recovery.setTextInteractionFlags(Qt::TextSelectableByMouse);
                recovery.exec();
            }
        }
        auto activated = call("enrollment_activate_user", proxy,
                              {{"password", password}, {"phone_number", QJsonValue::Null}}, start.cookie);
        if (!activated.error.isEmpty()) {
            abort(activated.error);
            return;
        }
    }
    device["proxy_url"] = proxy;
    device["private_key"] = privateKey;
    auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!saveDevice(id, device)) {
        QMessageBox::warning(
            this, tr("Defguard enrollment"),
            tr("Could not save local device credentials. Remove the newly created device in Defguard if needed."));
        return;
    }
    reloadInstances(id);
    if (locations->count() == 0)
        QMessageBox::warning(this, tr("Defguard enrollment"),
                             tr("Device enrolled, but no supported locations are available."));
}
