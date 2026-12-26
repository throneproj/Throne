#include "include/configs/DefguardAuth.h"

#include "include/api/RPC.h"
#include "include/configs/ConfigBuild.h"
#include "include/configs/DefguardDevice.h"
#include "include/configs/outbounds/defguard.h"
#include "include/database/DatabaseManager.h"
#include "include/database/DefguardDevicesRepo.h"
#include "include/database/OtpProfilesRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/OtpProfile.h"
#include "include/database/entities/Profile.h"
#include "include/engine/Lifecycle.h"
#include "include/sys/KillSwitch.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTimer>
#include <QUrlQuery>

namespace DefguardAuth {
    namespace {
        constexpr int kHelperTimeoutMs = 35000;
        constexpr int kOidcTimeoutMs = 300000;
        constexpr int kOidcPollMs = 5000;

        QString tr(const char *text) { return QCoreApplication::translate("Defguard", text); }

        QString guardRequest(const QString &operation, const QString &proxy, QJsonObject &request) {
            if (operation == QLatin1String("keygen")) return {};
            using Switch = Sys::KillSwitch;
            const auto state = Switch::instance()->state();
            if (state == Switch::State::Disabled && !Configs::dataManager->settingsRepo->kill_switch) return {};
            if (state != Switch::State::Armed || !API::defaultClient || !API::defaultClient->IsConnected())
                return tr("Defguard is waiting for the kill switch and ThroneCore. Try again when both are ready.");

            // Never put passwords, cookies or MFA codes on the core's RPC channel.
            libcore::DefguardEdgeRequest edge;
            edge.operation = operation.toStdString();
            edge.proxy_url = proxy.toStdString();
            if (Engine::Lifecycle::RunningProfileId() < 0) {
                // As for ResolveDomains, use Throne's dns-direct even before Tun exists.
                const auto probe = Configs::BuildTestConfig({});
                if (!probe->error.isEmpty()) return probe->error;
                auto config = probe->coreConfig;
                config.remove("ntp");
                edge.probe_config = QJsonDocument(config).toJson(QJsonDocument::Compact).toStdString();
            }
            bool ok = false;
            QString error;
            const auto relay = API::defaultClient->PrepareDefguardEdge(&ok, edge, &error);
            if (!ok && error.startsWith(QLatin1String("unknown method")))
                return tr("Update ThroneCore and ThroneDefguard to use Defguard with the kill switch.");
            const int port = relay.port.value_or(0);
            const auto token = QString::fromStdString(relay.token.value_or(""));
            if (!ok || port < 1 || port > 65535 || token.size() != 64)
                return tr("ThroneCore could not prepare the Defguard connection with the kill switch on.");
            // No top-level operation: an older helper must refuse this instead of dialing directly.
            request = QJsonObject{{"guarded_request", request}, {"relay_port", port}, {"relay_token", token}};
            return {};
        }

        Reply callHelper(const QString &operation, const QString &proxy, const QJsonObject &body,
                         const QString &cookie, const CallUi &ui) {
            QProcess process;
            auto directory = QCoreApplication::applicationDirPath();
            QString binary = QStringLiteral("ThroneDefguard");
#ifdef Q_OS_WIN
            binary += QStringLiteral(".exe");
#endif
            auto program = directory + QLatin1Char('/') + binary;
            if (!QFileInfo(program).isExecutable())
                program = directory + QStringLiteral("/core/") + binary;
            if (!QFileInfo(program).isExecutable())
                return {{}, {}, tr("Cannot start the unprivileged ThroneDefguard helper")};
            QJsonObject payload{
                {"operation", operation}, {"proxy_url", proxy}, {"cookie", cookie}, {"body", body}
            };
            if (const auto error = guardRequest(operation, proxy, payload); !error.isEmpty())
                return {{}, {}, error};
            const auto request = QJsonDocument(payload).toJson(QJsonDocument::Compact);
            bool cancelled = false;
            bool timedOut = false;
            QEventLoop loop;
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
                timedOut = true;
                loop.quit();
            });
            QObject::connect(&process, &QProcess::started, &loop, [&] {
                process.write(request);
                process.closeWriteChannel();
            });
            QObject::connect(&process, &QProcess::errorOccurred, &loop, &QEventLoop::quit);
            QObject::connect(&process, &QProcess::finished, &loop, &QEventLoop::quit);
            if (ui.cancelSource)
                QObject::connect(ui.cancelSource, SIGNAL(canceled()), &loop, SLOT(quit()));
            QTimer cancelPoll;
            if (ui.cancelled) {
                cancelPoll.setInterval(100);
                QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&] {
                    if (ui.cancelled()) {
                        cancelled = true;
                        loop.quit();
                    }
                });
                cancelPoll.start();
            }
            deadline.start(kHelperTimeoutMs);
            process.start(program, QStringList{});
            if (process.state() != QProcess::NotRunning) {
                if (ui.show) ui.show();
                loop.exec();
                if (ui.hide) ui.hide();
            }
            cancelPoll.stop();
            deadline.stop();
            if (process.state() != QProcess::NotRunning) {
                process.kill();
                process.waitForFinished(1000);
            }
            if (ui.wasCanceled && ui.wasCanceled()) return {{}, {}, tr("Defguard request cancelled")};
            if (cancelled) return {{}, {}, tr("Connection cancelled")};
            if (timedOut) return {{}, {}, tr("Defguard request timed out")};
            if (process.error() == QProcess::FailedToStart)
                return {{}, {}, tr("Cannot start the unprivileged ThroneDefguard helper")};
            if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
                return {{}, {}, tr("Defguard control process failed")};
            const auto obj = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
            if (obj.isEmpty())
                return {{}, {}, tr("Invalid response from Defguard control process")};
            if (payload.contains("guarded_request") && obj.value("error").toString() == QLatin1String("Unknown Defguard operation"))
                return {{}, {}, tr("Update ThroneCore and ThroneDefguard to use Defguard with the kill switch.")};
            return {obj.value("body").toObject(), obj.value("cookie").toString(), obj.value("error").toString(),
                    obj.value("status").toInt(), obj.value("reason").toString()};
        }

        QString checkCancelled(const Options &options) {
            return options.cancelled && options.cancelled() ? tr("Connection cancelled") : QString();
        }

        QString authorizePSK(const QJsonObject &device, const QJsonObject &loc, const QString &proxy,
                             const Options &options, const std::function<Reply(const QString &, const QString &, const QJsonObject &, const QString &)> &transport,
                             QString *error) {
            const auto pubkey = device.value("device").toObject().value("pubkey").toString();
            const auto instance = device.value("instance").toObject();
            const bool multi = instance.value("mfa_user_state").isObject();
            const auto steps = loc.value("steps").toArray();
            const auto mode = loc.value("location_mfa_mode").toInt(0);
            if (!Defguard::requiresMfa(loc)) return {};
            QJsonArray plan;
            QStringList labels;
            if (multi) {
                for (const auto &step : steps) {
                    QStringList methodOptions;
                    QList<int> values;
                    for (const auto &val : step.toObject().value("methods").toArray()) {
                        const auto obj = val.toObject();
                        const int method = obj.value("method").toInt(-1);
                        if (!obj.value("configured").toBool() || method < 0 || method > 2)
                            continue;
                        methodOptions << QStringList{"TOTP", "Email", "OIDC"}[method];
                        values << method;
                    }
                    if (methodOptions.isEmpty()) {
                        *error = tr("Required MFA method is not implemented in Throne");
                        return {};
                    }
                    QString picked;
                    if (options.interactive) {
                        if (methodOptions.size() == 1) picked = methodOptions.first();
                        else if (options.chooseMethod) picked = options.chooseMethod(methodOptions);
                        if (picked.isEmpty() || !methodOptions.contains(picked)) {
                            *error = tr("MFA cancelled");
                            return {};
                        }
                    } else {
                        // Unattended starts use TOTP only. Email/OIDC need interaction and fail closed.
                        if (!methodOptions.contains(QStringLiteral("TOTP"))) {
                            *error = tr("Defguard MFA requires %1, which is not available without interaction. "
                                        "Configure TOTP in Defguard and OTP Manager.")
                                         .arg(methodOptions.join(QStringLiteral(", ")));
                            return {};
                        }
                        picked = QStringLiteral("TOTP");
                    }
                    labels << picked;
                    plan.append(values.at(methodOptions.indexOf(picked)));
                }
            } else {
                if (mode == 3) {
                    if (!options.interactive) {
                        *error = tr("Defguard SSO (OIDC) requires an interactive sign-in");
                        return {};
                    }
                    plan.append(2);
                    labels << "OIDC";
                } else if (options.interactive) {
                    if (!options.chooseMethod) {
                        *error = tr("MFA cancelled");
                        return {};
                    }
                    const auto selected = options.chooseMethod({QStringLiteral("TOTP"), QStringLiteral("Email")});
                    if (selected.isEmpty()) {
                        *error = tr("MFA cancelled");
                        return {};
                    }
                    labels << selected;
                    plan.append(selected == "TOTP" ? 0 : 1);
                } else {
                    // Legacy locations offer TOTP or Email; unattended starts can only answer TOTP.
                    labels << "TOTP";
                    plan.append(0);
                }
            }
            QJsonObject startBody{
                {"location_id", loc.value("network_id")}, {"pubkey", pubkey}, {"posture_data", QJsonValue::Null}};
            if (multi)
                startBody["selected_methods"] = plan;
            else
                startBody["method"] = plan.first();
            if (const auto cancel = checkCancelled(options); !cancel.isEmpty()) {
                *error = cancel;
                return {};
            }
            auto start = transport(multi ? "mfa_flow_start" : "mfa_start", proxy, startBody, {});
            if (!start.error.isEmpty()) {
                *error = start.error;
                return {};
            }
            auto data = multi ? start.body.value("outcome").toObject().value("Accepted").toObject() : start.body;
            const auto token = data.value("token").toString();
            auto attempt = data.value("first_step").toObject().value("step_attempt_id").toString();
            if (token.isEmpty() || (multi && attempt.isEmpty())) {
                *error = tr("Defguard did not accept the MFA plan");
                return {};
            }
            for (qsizetype i = 0; i < plan.size(); ++i) {
                QJsonObject finish{{"token", token}};
                if (multi)
                    finish["step_attempt_id"] = attempt;
                const auto method = plan.at(i).toInt();
                if (method == 2) {
                    if (!options.interactive) {
                        *error = tr("Defguard SSO (OIDC) requires an interactive sign-in");
                        return {};
                    }
                    QUrl base(proxy);
                    auto path = base.path();
                    if (!path.endsWith(QLatin1Char('/')))
                        path += QLatin1Char('/');
                    base.setPath(path + QStringLiteral("openid/mfa"));
                    QUrlQuery query;
                    query.addQueryItem("token", token);
                    if (multi)
                        query.addQueryItem("step_attempt_id", attempt);
                    base.setQuery(query);
                    if (!options.openUrl || !options.openUrl(base)) {
                        *error = tr("Could not open browser for Defguard SSO");
                        return {};
                    }
                    if (multi)
                        finish["submission"] = QJsonValue::Null;
                    else
                        finish["code"] = QJsonValue::Null;
                } else {
                    QString code;
                    if (options.interactive) {
                        if (!options.promptCode) {
                            *error = tr("MFA cancelled");
                            return {};
                        }
                        code = options.promptCode(labels.at(i), loc.value("network_name").toString(), proxy);
                        if (code.isEmpty()) {
                            *error = tr("MFA cancelled");
                            return {};
                        }
                    } else {
                        if (method != 0) {
                            *error = tr("Defguard MFA method %1 is not available without interaction").arg(labels.at(i));
                            return {};
                        }
                        code = totpCode(error);
                        if (error && !error->isEmpty()) return {};
                    }
                    if (multi)
                        finish["submission"] = QJsonObject{{"Code", QJsonObject{{"code", code}}}};
                    else
                        finish["code"] = code;
                }
                Reply result;
                QElapsedTimer timer;
                timer.start();
                do {
                    if (const auto cancel = checkCancelled(options); !cancel.isEmpty()) {
                        *error = cancel;
                        return {};
                    }
                    result = transport(multi ? "mfa_step_finish" : "mfa_finish", proxy, finish, {});
                    const bool awaiting =
                        multi && result.body.value("result").toObject().value("outcome").toObject().contains("AwaitingExternal");
                    if (method != 2 || (!awaiting && result.status != 428))
                        break;
                    if (!options.interactive) {
                        *error = tr("Defguard SSO (OIDC) requires an interactive sign-in");
                        return {};
                    }
                    if (timer.elapsed() >= kOidcTimeoutMs) break;
                    if (options.wait) options.wait(kOidcPollMs);
                    else {
                        QEventLoop pause;
                        QTimer::singleShot(kOidcPollMs, &pause, &QEventLoop::quit);
                        pause.exec();
                    }
                    if (const auto cancel = checkCancelled(options); !cancel.isEmpty()) {
                        *error = cancel;
                        return {};
                    }
                } while (timer.elapsed() < kOidcTimeoutMs);
                if (method == 2 && timer.elapsed() >= kOidcTimeoutMs) {
                    *error = tr("Defguard SSO cancelled or timed out");
                    return {};
                }
                if (!result.error.isEmpty()) {
                    *error = result.error;
                    return {};
                }
                const auto outcome = result.body.value("result").toObject().value("outcome").toObject();
                if (multi && outcome.size() != 1) {
                    *error = tr("Unexpected MFA step response");
                    return {};
                }
                const auto psk = multi ? outcome.value("Completed").toObject().value("preshared_key").toString()
                                       : result.body.value("preshared_key").toString();
                if (i == plan.size() - 1) {
                    if (!Defguard::validKey(psk)) {
                        *error = tr("MFA did not complete with a valid session key");
                        return {};
                    }
                    return psk;
                }
                if (!multi || !outcome.contains("Advanced") ||
                    outcome.value("Advanced").toObject().value("next_step").toInt(-1) != i + 1) {
                    *error = tr("Unexpected MFA step response");
                    return {};
                }
                auto next = transport("mfa_step_start", proxy, {{"token", token}, {"method", plan.at(i + 1)}}, {});
                attempt = next.body.value("started").toObject().value("step_attempt_id").toString();
                if (!next.error.isEmpty() || attempt.isEmpty()) {
                    *error = tr("Could not start the next MFA step");
                    return {};
                }
            }
            *error = tr("MFA did not complete");
            return {};
        }
    } // namespace

    Reply call(const QString &operation, const QString &proxy, const QJsonObject &body, const QString &cookie,
               const CallUi &ui) {
        return callHelper(operation, proxy, body, cookie, ui);
    }

    Options nonInteractiveOptions() {
        return Options{};
    }

    QString totpCode(QString *error) {
        if (Configs::dataManager == nullptr || Configs::dataManager->otpProfilesRepo == nullptr) {
            if (error) *error = tr("OTP Manager is unavailable");
            return {};
        }
        QList<std::shared_ptr<Configs::OtpProfile>> usable;
        for (const auto &entry : Configs::dataManager->otpProfilesRepo->GetAllOtpProfiles()) {
            if (entry && entry->type == OTP::Type::TOTP && entry->Validate().isEmpty()) usable << entry;
        }
        if (usable.isEmpty()) {
            if (error) *error = tr("No valid TOTP profile is configured in OTP Manager");
            return {};
        }
        if (usable.size() > 1) {
            if (error) *error = tr("Several valid TOTP profiles exist in OTP Manager; cannot choose one automatically");
            return {};
        }
        const auto code = usable.first()->CurrentCode();
        if (code.isEmpty()) {
            if (error) *error = tr("Could not generate a TOTP code from OTP Manager");
            return {};
        }
        return code;
    }

    Result authorize(const Configs::defguard &profile, const Options &options) {
        if (Configs::dataManager == nullptr || Configs::dataManager->defguardDevicesRepo == nullptr)
            return {{}, tr("Defguard device storage is unavailable")};
        const auto id = profile.credentialID;
        const auto locationID = profile.locationID;
        auto device = Configs::dataManager->defguardDevicesRepo->Load(id);
        if (device.isEmpty())
            return {{}, tr("Defguard device credentials are missing. Restore a profile backup or enroll again.")};
        if (Defguard::activationPending(device))
            return {{}, Defguard::policyError(device, {})};

        const auto transport = [&options](const QString &operation, const QString &proxy, const QJsonObject &body,
                                          const QString &cookie) -> Reply {
            if (options.transport) return options.transport(operation, proxy, body, cookie);
            CallUi ui;
            ui.cancelled = options.cancelled;
            return call(operation, proxy, body, cookie, ui);
        };

        const auto proxy = device.value("proxy_url").toString();
        if (device.value("instance").toObject().value("enterprise_enabled").toBool()) {
            const auto token = device.value("token").toString();
            if (token.isEmpty())
                return {{}, tr("Defguard polling token is missing")};
            const auto reply = transport(QStringLiteral("poll"), proxy, {{"token", token}}, {});
            if (!reply.error.isEmpty()) return {{}, reply.error};
            const auto configuration = reply.body.value("device_config").toObject();
            const auto error = Configs::dataManager->defguardDevicesRepo->Apply(
                id, device, configuration, Configs::DefguardDevicesRepo::Update::Refresh);
            if (!error.isEmpty()) return {{}, error};
        }

        const auto loc = Defguard::selectedLocation(device, locationID);
        if (loc.isEmpty()) return {{}, tr("Defguard location is no longer available")};
        QJsonObject endpoint;
        auto error = Defguard::prepareEndpoint(device, loc, endpoint);
        if (!error.isEmpty()) return {{}, error};
        if (Defguard::requiresMfa(loc)) {
            const auto psk = authorizePSK(device, loc, proxy, options, transport, &error);
            if (!error.isEmpty()) return {{}, error};
            if (!Defguard::validKey(psk))
                return {{}, tr("MFA did not complete with a valid session key")};
            if (Configs::dataManager->defguardDevicesRepo->Load(id) != device)
                return {{}, tr("The local Defguard device changed. Open the profile again.")};
            auto peer = endpoint.value("peers").toArray().first().toObject();
            peer["pre_shared_key"] = psk;
            endpoint["peers"] = QJsonArray{peer};
        }
        return {endpoint, {}};
    }

    Result authorizeProfile(int profileId, const Options &options) {
        if (Configs::dataManager == nullptr || Configs::dataManager->profilesRepo == nullptr)
            return {{}, tr("Profile storage is unavailable")};
        const auto profile = Configs::dataManager->profilesRepo->GetProfile(profileId);
        const auto outbound = profile ? profile->outbound : nullptr;
        const auto *dg = dynamic_cast<const Configs::defguard *>(outbound.get());
        if (!dg) return {{}, tr("Defguard profile is missing")};
        auto result = authorize(*dg, options);
        if (profile->outbound != outbound ||
            Configs::dataManager->profilesRepo->GetProfile(profileId) != profile) {
            return {{}, tr("The Defguard profile changed during sign-in. Connect again.")};
        }
        return result;
    }
} // namespace DefguardAuth
