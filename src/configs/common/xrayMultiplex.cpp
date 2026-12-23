#include "include/configs/common/xrayMultiplex.h"

#include <QCoreApplication>
#include <QUrlQuery>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        void readQueryCount(const QUrlQuery& query, const QString& key, std::optional<int>& target, int min = -1, int max = kXrayMuxMaxCount) {
            if (!query.hasQueryItem(key)) return;
            const auto text = query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
            if (!AcceptOptional(key, Validation::Int(text, min, max), text)) return;
            if (const auto value = Validation::ToInt(text)) target = static_cast<int>(*value);
        }

        // ParseFromJson is also the DB loader: only an import drops values.
        void readJsonCount(const QJsonObject& object, const QString& key, std::optional<int>& target) {
            if (!object.contains(key)) return;
            const auto value = object[key].toInt();
            const auto text = QString::number(value);
            if (ParseDiag::Active() && !AcceptOptional("mux." + key, Validation::Int(text, -1, kXrayMuxMaxCount), text)) return;
            target = value;
        }

        // Xray refuses a negative count in settings.multiplex; cores before 26.12.22 read it under the older name.
        int readMultiplexCount(const QJsonObject& object, const QString& name, const QString& older = {}) {
            const auto& key = older.isEmpty() || object.contains(name) ? name : older;
            const auto value = object.value(key).toInt();
            const auto text = QString::number(value);
            if (ParseDiag::Active() && !AcceptOptional("settings.multiplex." + key, Validation::Int(text, 0, kXrayMuxMaxCount), text)) return 0;
            return value;
        }

        // Xray decodes a reuse limit into an int32 and takes 0 for its default.
        std::optional<int> readReuseTimes(const QJsonObject& object, const QString& at, const QString& key) {
            const auto value = object.value(key).toInt();
            const auto text = QString::number(value);
            if (ParseDiag::Active() && !AcceptOptional(at + key, Validation::Int(text, 0, INT_MAX), text)) return std::nullopt;
            return value > 0 ? std::optional(value) : std::nullopt;
        }
    }

    // Every On profile used to store the then built-in xudpConcurrency 16; alone it is no setting of its own.
    void xrayMultiplex::dropLegacyXudpDefault() {
        if (!concurrency && !maxConnections && xudpProxyUDP443.isEmpty() && xudpConcurrency == 16) xudpConcurrency.reset();
    }

    bool xrayMultiplex::ParseFromLink(const QString &link) {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        if (query.hasQueryItem("mux")) enabled = query.queryItemValue("mux", QUrl::FullyDecoded).replace("1", "true") == "true", useDefault = false;
        readQueryCount(query, "mux_concurrency", concurrency);
        readQueryCount(query, "mux_max_connections", maxConnections);
        readQueryCount(query, "mux_xudp_concurrency", xudpConcurrency);
        readQueryCount(query, "mux_max_reuse_times", maxReuseTimes, 1, INT_MAX);
        readQueryCount(query, "mux_xudp_max_reuse_times", xudpMaxReuseTimes, 1, INT_MAX);
        if (query.hasQueryItem("mux_xudp_proxy_udp443")) {
            const auto value = query.queryItemValue("mux_xudp_proxy_udp443", QUrl::FullyDecoded).trimmed();
            if (AcceptOptional("mux_xudp_proxy_udp443", Checks::XrayXudpProxyUDP443(value), value)) xudpProxyUDP443 = value;
        }
        dropLegacyXudpDefault();
        return true;
    }

    bool xrayMultiplex::ParseFromJson(const QJsonObject &object) {
        if (object.isEmpty()) return false;
        if (object.contains("enabled")) enabled = object["enabled"].toBool(), useDefault = false;
        readJsonCount(object, "concurrency", concurrency);
        readJsonCount(object, "maxConnections", maxConnections);
        readJsonCount(object, "xudpConcurrency", xudpConcurrency);
        maxReuseTimes = readReuseTimes(object, "mux.", "maxReuseTimes");
        xudpMaxReuseTimes = readReuseTimes(object, "mux.", "xudpMaxReuseTimes");
        if (object.contains("xudpProxyUDP443")) {
            const auto value = object["xudpProxyUDP443"].toString();
            if (!ParseDiag::Active() || AcceptOptional("mux.xudpProxyUDP443", Checks::XrayXudpProxyUDP443(value), value)) xudpProxyUDP443 = value;
        }
        dropLegacyXudpDefault();
        return true;
    }

    void xrayMultiplex::ParseFromMultiplex(const QJsonObject &object) {
        XrayMuxSettings settings;
        const int tcp = readMultiplexCount(object, "maxInnerConns", "concurrency");
        settings.concurrency = tcp > 0 ? tcp : -1;
        settings.xudp_concurrency = readMultiplexCount(object, "xudpMaxInnerConns", "xudpConcurrency");
        settings.max_connections = readMultiplexCount(object, "maxConnections");
        if (object.contains("xudpProxyUDP443")) {
            const auto value = object["xudpProxyUDP443"].toString();
            if (!ParseDiag::Active() || AcceptOptional("settings.multiplex.xudpProxyUDP443", Checks::XrayXudpProxyUDP443(value), value)) {
                if (!value.isEmpty()) settings.xudp_proxy_udp443 = value;
            }
        }
        useDefault = false;
        enabled = tcp > 0 || settings.xudp_concurrency > 0;
        ClearOwnSettings();
        if (!enabled) return;
        // Every field is set, so neither the preset nor the legacy xudp default can fill one in.
        SetCustomSettings(settings);
        maxReuseTimes = readReuseTimes(object, "settings.multiplex.", "maxReuseTimes");
        xudpMaxReuseTimes = readReuseTimes(object, "settings.multiplex.", "xudpMaxReuseTimes");
    }

    bool xrayMultiplex::ParseFromClash(const clash::Proxies& object) {
        enabled = object.smux.enabled;
        useDefault = false;
        if (object.smux.max_streams > 0) {
            concurrency = object.smux.max_streams.value;
        } else if (object.smux.max_connections > 0) {
            // Under a cap, concurrency is when another connection opens: sing-mux's min_streams.
            maxConnections = object.smux.max_connections.value;
            if (object.smux.min_streams > 0) concurrency = object.smux.min_streams.value;
        }
        return true;
    }

    QString xrayMultiplex::ExportToLink() {
        QUrlQuery query;
        if (useDefault) return "";
        query.addQueryItem("mux", enabled ? "true" : "false");
        if (enabled) {
            if (concurrency) query.addQueryItem("mux_concurrency", QString::number(*concurrency));
            if (maxConnections) query.addQueryItem("mux_max_connections", QString::number(*maxConnections));
            if (xudpConcurrency) query.addQueryItem("mux_xudp_concurrency", QString::number(*xudpConcurrency));
            if (!xudpProxyUDP443.isEmpty()) query.addQueryItem("mux_xudp_proxy_udp443", queryText(xudpProxyUDP443));
            if (maxReuseTimes) query.addQueryItem("mux_max_reuse_times", QString::number(*maxReuseTimes));
            if (xudpMaxReuseTimes) query.addQueryItem("mux_xudp_max_reuse_times", QString::number(*xudpMaxReuseTimes));
        }
        return query.toString(QUrl::FullyEncoded);
    }

    QJsonObject xrayMultiplex::ExportToJson() {
        QJsonObject object;
        // Tri-state: omit only for "Keep Default" (useDefault); On/Off are persisted explicitly.
        if (useDefault) return object;
        object["enabled"] = enabled;
        if (!enabled) return object;
        if (concurrency) object["concurrency"] = *concurrency;
        if (maxConnections) object["maxConnections"] = *maxConnections;
        if (xudpConcurrency) object["xudpConcurrency"] = *xudpConcurrency;
        if (!xudpProxyUDP443.isEmpty()) object["xudpProxyUDP443"] = xudpProxyUDP443;
        if (maxReuseTimes) object["maxReuseTimes"] = *maxReuseTimes;
        if (xudpMaxReuseTimes) object["xudpMaxReuseTimes"] = *xudpMaxReuseTimes;
        return object;
    }

    BuildResult xrayMultiplex::Build() {
        return {BuildMux(Configs::dataManager->settingsRepo->xray_mux_default_on), ""};
    }

    QJsonObject xrayMultiplex::BuildMux(bool defaultOn) {
        if (useDefault ? !defaultOn : !enabled) return {};
        if (!IsCustom()) return XrayMuxSettings::Preset().Build();
        auto object = CustomSettings().Build();
        if (maxReuseTimes && object.contains("maxInnerConns")) object["maxReuseTimes"] = *maxReuseTimes;
        if (xudpMaxReuseTimes && object.contains("xudpMaxInnerConns")) object["xudpMaxReuseTimes"] = *xudpMaxReuseTimes;
        return object;
    }

    bool xrayMultiplex::HasOwnSettings() const {
        return concurrency || maxConnections || xudpConcurrency || !xudpProxyUDP443.isEmpty() || maxReuseTimes || xudpMaxReuseTimes;
    }

    XrayMuxSettings xrayMultiplex::CustomSettings() const {
        auto settings = XrayMuxSettings::Preset();
        if (concurrency) settings.concurrency = *concurrency;
        if (maxConnections) settings.max_connections = *maxConnections;
        if (xudpConcurrency) settings.xudp_concurrency = *xudpConcurrency;
        if (!xudpProxyUDP443.isEmpty()) settings.xudp_proxy_udp443 = xudpProxyUDP443;
        return settings;
    }

    void xrayMultiplex::SetCustomSettings(const XrayMuxSettings& settings) {
        concurrency = settings.concurrency;
        maxConnections = settings.max_connections;
        xudpConcurrency = settings.xudp_concurrency;
        xudpProxyUDP443 = settings.xudp_proxy_udp443;
    }

    void xrayMultiplex::ClearOwnSettings() {
        concurrency.reset();
        maxConnections.reset();
        xudpConcurrency.reset();
        xudpProxyUDP443.clear();
        maxReuseTimes.reset();
        xudpMaxReuseTimes.reset();
    }

    void xrayMultiplex::Validate(Validation::Issues& issues) {
        using Validation::Severity;
        if (!IsCustom()) return;
        for (const auto& [key, value]: {std::pair{QStringLiteral("mux.concurrency"), concurrency},
                                        std::pair{QStringLiteral("mux.maxConnections"), maxConnections},
                                        std::pair{QStringLiteral("mux.xudpConcurrency"), xudpConcurrency}}) {
            if (!value) continue;
            const auto text = QString::number(*value);
            if (const auto message = Validation::Int(text, -1, kXrayMuxMaxCount); !message.isEmpty()) issues.append({Severity::Error, key, message, text});
        }
        if (const auto message = Checks::XrayXudpProxyUDP443(xudpProxyUDP443); !message.isEmpty()) {
            issues.append({Severity::Error, "mux.xudpProxyUDP443", message, xudpProxyUDP443});
        }
    }

    XrayMuxSettings XrayMuxSettings::Preset() {
        const auto& repo = *Configs::dataManager->settingsRepo;
        XrayMuxSettings settings;
        settings.concurrency = repo.xray_mux_concurrency;
        settings.max_connections = repo.xray_mux_max_connections;
        settings.xudp_concurrency = repo.xray_mux_xudp_concurrency;
        settings.xudp_proxy_udp443 = repo.xray_mux_xudp_proxy_udp443;
        return settings;
    }

    void XrayMuxSettings::SaveAsPreset(SettingsValues &values) const {
        values.xray_mux_concurrency = concurrency;
        values.xray_mux_max_connections = max_connections;
        values.xray_mux_xudp_concurrency = xudp_concurrency;
        values.xray_mux_xudp_proxy_udp443 = xudp_proxy_udp443;
    }

    QJsonObject XrayMuxSettings::Build() const {
        // In settings.multiplex 0 turns a pool off and UDP without a pool rides the TCP one; UDP kept out of a TCP mux gets a connection per flow.
        const int tcp = concurrency < 0 ? 0 : concurrency == 0 ? 8 : concurrency;
        const int udp = xudp_concurrency >= 0 ? xudp_concurrency : tcp > 0 ? 1 : 0;
        if (tcp == 0 && udp == 0) return {};
        QJsonObject object;
        if (tcp > 0) object["maxInnerConns"] = tcp;
        if (udp > 0) object["xudpMaxInnerConns"] = udp;
        if (max_connections > 0) object["maxConnections"] = max_connections;
        if (!xudp_proxy_udp443.isEmpty()) object["xudpProxyUDP443"] = xudp_proxy_udp443;
        return object;
    }

    namespace Checks {
        QString XrayXudpProxyUDP443(const QString& mode) {
            return Validation::OneOf(mode, xrayXudpProxyUDP443Modes);
        }
    }
}
