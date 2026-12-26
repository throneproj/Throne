#include "include/configs/DefguardDevice.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

namespace Defguard {
    namespace {
        QJsonObject scalarFields(const QJsonObject &source, std::initializer_list<const char *> names) {
            QJsonObject result;
            for (const auto *name : names) {
                const auto value = source.value(name);
                if (!value.isUndefined() && !value.isArray() && !value.isObject()) result.insert(name, value);
            }
            return result;
        }

        bool validCIDR(const QString &value) {
            auto parts = value.split('/');
            if (parts.size() != 2)
                return false;
            QHostAddress ip;
            if (!ip.setAddress(parts.first()) || !ip.scopeId().isEmpty() ||
                (ip.protocol() == QAbstractSocket::IPv4Protocol && ip.toString() != parts.first()))
                return false;
            bool numeric = false;
            int prefix = parts.last().toInt(&numeric);
            return numeric && QString::number(prefix) == parts.last() && prefix >= 0 &&
                   prefix <= (ip.protocol() == QAbstractSocket::IPv4Protocol ? 32 : 128);
        }
        QJsonArray cidrs(const QString &value, bool *ok, bool address = false) {
            QJsonArray result;
            for (auto part : value.split(',')) {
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

        bool optionalBool(const QJsonValue &value) {
            return value.isUndefined() || value.isNull() || value.isBool();
        }

        bool optionalString(const QJsonValue &value) {
            return value.isUndefined() || value.isNull() || value.isString();
        }

        bool validPolicy(const QJsonObject &instance) {
            const auto traffic = instance.value("client_traffic_policy");
            const auto state = instance.value("mfa_user_state");
            return !instance.isEmpty() && instance.value("enterprise_enabled").isBool() &&
                   optionalBool(instance.value("disable_tunnels")) && optionalBool(instance.value("disable_all_traffic")) &&
                   (traffic.isUndefined() || traffic.isNull() || traffic.toInt(-1) >= 0) &&
                   (state.isUndefined() || state.isNull() || state.isObject());
        }

        bool validLocation(const QJsonObject &instance, const QJsonObject &loc) {
            const auto steps = loc.value("steps");
            const auto mode = loc.value("location_mfa_mode");
            const auto enabled = loc.value("mfa_enabled");
            const auto service = loc.value("service_location_mode");
            const bool multi = instance.value("mfa_user_state").isObject();
            if (networkID(loc).isEmpty() || loc.value("network_name").toString().trimmed().isEmpty() ||
                !optionalBool(loc.value("posture_check_required")) || !optionalBool(enabled) ||
                !optionalString(loc.value("dns")) || !optionalString(loc.value("preshared_key")) ||
                !(service.isUndefined() || service.isNull() || service.toInt(-1) >= 0) ||
                !(mode.isUndefined() || mode.isNull() || (mode.toInt(-1) >= 0 && mode.toInt() <= 3)) ||
                (!steps.isUndefined() && !steps.isArray()))
                return false;
            if (!steps.toArray().isEmpty()) {
                if (!multi) return false;
                for (const auto &step : steps.toArray()) {
                    const auto methods = step.toObject().value("methods").toArray();
                    if (methods.isEmpty()) return false;
                    for (const auto &item : methods) {
                        const auto method = item.toObject();
                        if (method.value("method").toInt(-1) < 0 || !method.value("configured").isBool())
                            return false;
                    }
                }
                return true;
            }
            if (requiresMfa(loc)) return !multi;
            return mode.toInt() == 1 || (multi ? steps.isArray() : enabled.isBool());
        }
    } // namespace

    EnrollmentAction enrollmentAction(const QJsonObject &user, bool accountInvitation) {
        // Both token flows use enrollment/start. "enrolled" describes account
        // setup, not the result of create_device or network_info.
        const auto enrolled = user.value("enrolled");
        const auto active = user.value("is_active");
        if (!enrolled.isBool() || (!active.isUndefined() && !active.toBool()))
            return EnrollmentAction::Unknown;
        if (enrolled.toBool()) return EnrollmentAction::DeviceOnly;
        if (!accountInvitation)
            return active.toBool() ? EnrollmentAction::DeviceOnly : EnrollmentAction::Unknown;
        if (!optionalBool(user.value("password_management_disabled"))) return EnrollmentAction::Unknown;
        return EnrollmentAction::ActivateAccount;
    }

    QJsonObject enrollmentMfaRequest(EnrollmentFactor factor, const QString &code) {
        // Edge deserializes the case-sensitive enum name on both enrollment routes.
        // The VPN sign-in routes use numeric method IDs.
        QJsonObject body{{"method", factor == EnrollmentFactor::Totp ? "Totp" : "Email"}};
        if (!code.isEmpty()) body["code"] = code;
        return body;
    }

    bool validEnrollmentPassword(const QString &password) {
        // Core's check_password_strength counts UTF-8 bytes and tests ASCII ranges.
        const auto size = password.toUtf8().size();
        if (size < 8 || size > 128) return false;
        bool upper = false, lower = false, digit = false, special = false;
        for (const auto ch : password) {
            if (ch >= 'A' && ch <= 'Z') upper = true;
            else if (ch >= 'a' && ch <= 'z') lower = true;
            else if (ch >= '0' && ch <= '9') digit = true;
            else special = true;
        }
        return upper && lower && digit && special;
    }

    QString availableDeviceName(const QString &name, const QJsonArray &usedNames) {
        QSet<QString> taken;
        for (const auto &item : usedNames)
            taken.insert(item.toString().trimmed().toCaseFolded());
        const auto base = name.trimmed();
        auto candidate = base;
        for (int i = 2; taken.contains(candidate.toCaseFolded()); ++i)
            candidate = base + "-" + QString::number(i);
        return candidate;
    }

    bool matchesEnrollment(const QJsonObject &device, const QJsonObject &start, const QString &proxy, const QString &name) {
        const auto info = device.value("device").toObject();
        const auto baseUrl = [](QString url) {
            while (url.endsWith('/')) url.chop(1);
            return QUrl(url);
        };
        return sameAccount(device, start) && baseUrl(device.value("proxy_url").toString()) == baseUrl(proxy) &&
               !name.trimmed().isEmpty() &&
               info.value("name").toString().trimmed().compare(name.trimmed(), Qt::CaseInsensitive) == 0;
    }

    bool activationPending(const QJsonObject &device) {
        return device.value("pending_activation").toBool();
    }

    bool needsEnrollmentRefresh(const QJsonObject &device) {
        // Enterprise devices poll on start. Others need a live enrollment
        // session to update the method flags returned before MFA setup.
        if (device.value("instance").toObject().value("enterprise_enabled").toBool()) return false;
        for (const auto &config : device.value("configs").toArray()) {
            for (const auto &step : config.toObject().value("steps").toArray()) {
                for (const auto &entry : step.toObject().value("methods").toArray()) {
                    const auto method = entry.toObject();
                    const int type = method.value("method").toInt(-1);
                    if ((type == 0 || type == 1) && !method.value("configured").toBool()) return true;
                }
            }
        }
        return false;
    }

    bool validProxy(const QString &value) {
        const QUrl url(value, QUrl::StrictMode);
        return url.isValid() && url.scheme() == "https" && !url.host().isEmpty() && !url.authority().contains('@') &&
               !url.hasQuery() && !url.hasFragment();
    }

    bool validKey(const QString &value) {
        const auto bytes = QByteArray::fromBase64(value.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        return bytes.size() == 32 && bytes != QByteArray(32, '\0') && bytes.toBase64() == value.toLatin1();
    }

    QString networkID(const QJsonObject &location) {
        const auto id = location.value("network_id").toInteger(-1);
        return id < 0 ? QString() : QString::number(id);
    }

    QJsonObject selectedLocation(const QJsonObject &device, const QString &id) {
        if (id.isEmpty()) return {};
        for (const auto &v : device.value("configs").toArray()) {
            const auto loc = v.toObject();
            if (networkID(loc) == id) return loc;
        }
        return {};
    }

    QStringList locationDnsServers(const QJsonObject &device, const QString &id) {
        static const QRegularExpression separators(QStringLiteral("[,;\\s]+"));
        const auto location = selectedLocation(device, id);
        if (!location.value("dns").isString()) return {};
        QStringList result;
        for (auto part : location.value("dns").toString().split(separators, Qt::SkipEmptyParts)) {
            QHostAddress address;
            if (!address.setAddress(part) || !address.scopeId().isEmpty()) continue;
            if (address.protocol() != QAbstractSocket::IPv4Protocol &&
                address.protocol() != QAbstractSocket::IPv6Protocol) continue;
            const auto canonical = address.toString();
            if (!result.contains(canonical)) result << canonical;
        }
        return result;
    }

    bool requiresMfa(const QJsonObject &location) {
        return !location.value("steps").toArray().isEmpty() || location.value("mfa_enabled").toBool() ||
               location.value("location_mfa_mode").toInt() > 1;
    }

    QString policyError(const QJsonObject &device, const QJsonObject &location) {
        if (activationPending(device))
            return QObject::tr("Finish account activation before connecting. Use Continue enrollment with a valid token.");
        const auto instance = device.value("instance").toObject();
        if (!validPolicy(instance))
            return QObject::tr("Invalid Defguard instance policy.");
        const auto traffic = instance.value("client_traffic_policy").toInt(instance.value("disable_all_traffic").toBool() ? 1 : 0);
        if (traffic != 0 || instance.value("disable_tunnels").toBool())
            return QObject::tr("This Defguard instance enforces a routing or tunnel policy that the Throne integration "
                               "does not support. Use the official client.");
        if (location.isEmpty()) return {};
        if (!validLocation(instance, location))
            return QObject::tr("Invalid Defguard location or MFA configuration.");
        if (device.value("enrollment_mfa_required").toBool() && !requiresMfa(location))
            return QObject::tr("Defguard requires MFA for this account. Choose a location with MFA or complete account enrollment.");
        if (location.value("posture_check_required").toBool() || location.value("service_location_mode").toInt() > 1)
            return QObject::tr("Device posture or service-location policies require the official Defguard client.");
        return {};
    }

    QString prepareEndpoint(const QJsonObject &device, const QJsonObject &loc, QJsonObject &endpoint) {
        if (const auto error = policyError(device, loc); !error.isEmpty()) return error;
        const auto privateKey = device.value("private_key").toString();
        const auto publicKey = loc.value("pubkey").toString();
        if (!validKey(privateKey) || !validKey(publicKey) || !validKey(device.value("device").toObject().value("pubkey").toString()))
            return QObject::tr("Invalid WireGuard credentials");
        const QUrl address("udp://" + loc.value("endpoint").toString(), QUrl::StrictMode);
        if (!address.isValid() || address.host().isEmpty() || address.port() < 1 || address.port() > 65535 ||
            !address.userInfo().isEmpty() || !address.path().isEmpty() || address.hasQuery() || address.hasFragment())
            return QObject::tr("Invalid Defguard WireGuard endpoint");
        bool ok = true;
        const auto addresses = cidrs(loc.value("assigned_ip").toString(), &ok, true);
        const auto allowed = cidrs(loc.value("allowed_ips").toString(), &ok);
        if (!ok) return QObject::tr("Invalid or empty Defguard addresses/allowed IPs");
        const auto mtuValue = loc.value("mtu");
        const auto keepaliveValue = loc.value("keepalive_interval");
        const int mtu = mtuValue.isUndefined() || mtuValue.isNull() ? 1420 : mtuValue.toInt(-1);
        const int keepalive = keepaliveValue.isUndefined() || keepaliveValue.isNull() ? 25 : keepaliveValue.toInt(-1);
        if (mtu < 68 || mtu > 65535 || keepalive < 0 || keepalive > 65535)
            return QObject::tr("Invalid WireGuard MTU or keepalive interval.");
        QJsonObject peer{{"address", address.host()}, {"port", address.port()}, {"public_key", publicKey}, {"allowed_ips", allowed}};
        if (keepalive > 0) peer["persistent_keepalive_interval"] = keepalive;
        if (!requiresMfa(loc)) {
            const auto psk = loc.value("preshared_key").toString();
            if (!psk.isEmpty() && !validKey(psk)) return QObject::tr("Invalid static WireGuard key");
            if (!psk.isEmpty()) peer["pre_shared_key"] = psk;
        }
        endpoint = {{"type", "wireguard"}, {"address", addresses}, {"private_key", privateKey},
                    {"mtu", mtu}, {"peers", QJsonArray{peer}}};
        return {};
    }

    bool sameAccount(const QJsonObject &device, const QJsonObject &response) {
        const auto expected = device.value("instance").toObject();
        const auto actual = response.value("instance").toObject();
        return !expected.value("id").toString().isEmpty() && expected.value("id") == actual.value("id") &&
               !expected.value("username").toString().isEmpty() && expected.value("username") == actual.value("username");
    }

    QString normalizeDevice(const QJsonObject &device, const QJsonObject &response, QJsonObject &updated) {
        const auto expected = device.value("device").toObject();
        const auto returned = response.value("device").toObject();
        const auto instance = response.value("instance").toObject();
        if (!validProxy(device.value("proxy_url").toString()) || !validKey(device.value("private_key").toString()) ||
            !validKey(expected.value("pubkey").toString()) || expected.value("pubkey") != returned.value("pubkey") ||
            (expected.contains("id") && expected.value("id") != returned.value("id")) || !sameAccount(device, response))
            return QObject::tr("Defguard returned a different account or device.");
        if (!validPolicy(instance) || !response.value("configs").isArray() || !optionalString(response.value("token")) ||
            !optionalString(instance.value("name")) || !optionalString(returned.value("name")) ||
            returned.value("id").isObject() || returned.value("id").isArray())
            return QObject::tr("Incomplete Defguard configuration.");

        // Keep only connection data. Raw WireGuard configs, setup secrets and MFA session keys
        // must not travel from an Edge response into the device table.
        updated = scalarFields(device, {"proxy_url", "private_key", "token"});
        updated["device"] = scalarFields(returned, {"id", "name", "pubkey"});
        updated["instance"] = instance;
        QJsonArray configs;
        QSet<QString> seen;
        for (const auto &value : response.value("configs").toArray()) {
            const auto loc = value.toObject();
            const auto network = networkID(loc);
            if (!validLocation(instance, loc) || seen.contains(network))
                return QObject::tr("Invalid Defguard location or MFA configuration.");
            seen.insert(network);
            if (policyError(updated, loc).isEmpty()) {
                QJsonObject endpoint;
                if (const auto error = prepareEndpoint(updated, loc, endpoint); !error.isEmpty()) return error;
            }
            auto saved = scalarFields(loc, {"network_id", "network_name", "assigned_ip", "endpoint", "pubkey",
                                            "allowed_ips", "dns", "keepalive_interval", "mtu", "mfa_enabled",
                                            "location_mfa_mode", "posture_check_required", "service_location_mode"});
            if (loc.contains("steps")) {
                QJsonArray steps;
                for (const auto &step : loc.value("steps").toArray()) {
                    QJsonArray methods;
                    for (const auto &method : step.toObject().value("methods").toArray())
                        methods.append(scalarFields(method.toObject(), {"method", "configured"}));
                    steps.append(QJsonObject{{"methods", methods}});
                }
                saved["steps"] = steps;
            }
            if (!requiresMfa(loc) && !loc.value("preshared_key").toString().isEmpty()) {
                if (!validKey(loc.value("preshared_key").toString())) return QObject::tr("Invalid static WireGuard key");
                saved.insert("preshared_key", loc.value("preshared_key"));
            }
            configs.append(saved);
        }
        auto info = scalarFields(instance, {"id", "name", "username", "enterprise_enabled", "client_traffic_policy",
                                            "disable_all_traffic", "disable_tunnels"});
        if (instance.value("mfa_user_state").isObject()) info["mfa_user_state"] = QJsonObject{};
        updated["instance"] = info;
        updated["configs"] = configs;
        if (!response.value("token").toString().isEmpty()) updated["token"] = response.value("token");
        if (instance.value("enterprise_enabled").toBool() && updated.value("token").toString().isEmpty())
            return QObject::tr("Defguard polling token is missing");

        return {};
    }
} // namespace Defguard
