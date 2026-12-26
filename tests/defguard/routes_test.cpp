#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardRoutes.h"
#include "include/configs/DefguardStart.h"

#include <QJsonArray>
#include <cassert>

using namespace Configs;
using Kind = RouteRuleOriginKind;

namespace {
    QJsonObject endpoint(const QString &tag, const QJsonArray &networks) {
        return {{"tag", tag}, {"type", "wireguard"}, {"private_key", "test-only"},
                {"address", QJsonArray{"10.42.1.2/32"}},
                {"peers", QJsonArray{QJsonObject{{"allowed_ips", networks}}}}};
    }

    QJsonObject via(const QString &tag, const QJsonArray &networks) {
        return {{"action", "route"}, {"outbound", tag}, {"ip_cidr", networks}};
    }

    const QJsonObject site{{"domain_keyword", QJsonArray{"office"}}, {"action", "route"}, {"outbound", "route-0"}};
    const QJsonObject local{{"ip_is_private", true}, {"action", "route"}, {"outbound", "direct"}};
    const QJsonObject tun{{"tag", "tun-in"}, {"type", "tun"}, {"route_exclude_address", QJsonArray{"10.42.0.0/23"}}};
    const QJsonObject other = endpoint("other-wg", {"10.20.0.0/16"});

    QJsonObject configFor(const QJsonArray &rules, const QJsonObject &peer) {
        return {{"endpoints", QJsonArray{other, peer}}, {"inbounds", QJsonArray{tun}},
                {"dns", QJsonObject{{"final", "dns-remote"}}},
                {"route", QJsonObject{{"rules", rules}, {"final", "proxy"}}}};
    }

    void applyAfterSignIn() {
        const QJsonObject marker{{"type", "wireguard"}, {"tag", "route-0"}, {"_throne_defguard_profile", 7}};
        const QJsonObject twin{{"ip_is_private", true}, {"preferred_by", QJsonArray{"l3-direct"}},
                               {"action", "route"}, {"outbound", "l3-direct"}};
        const auto original = configFor({site, twin, local}, marker);
        for (const auto *cidr : {"10.42.0.0/24", "10.42.1.0/24"}) {
            auto config = original;
            QList<RouteRuleOrigin> origins{{Kind::ProfileRule, 1, "Office"}, {Kind::L3Bridge, 3, "LAN"},
                                           {Kind::ProfileRule, 3, "LAN"}};
            ApplyDefguardRoutes(config, origins, {"route-0"});
            assert(config == original && origins.size() == 3);
            const auto login = [&](int id, QString &) {
                assert(id == 7);
                return endpoint("untrusted", {cidr, "::/0", "0.0.0.0/0"});
            };
            assert(AuthorizeDefguardEndpoints(config, {7}, login, {}).isEmpty());
            const auto peers = config.value("endpoints");
            assert(config.value("route") == original.value("route"));
            ApplyDefguardRoutes(config, origins, {"route-0"});
            assert(config.value("dns") == original.value("dns") && config.value("endpoints") == peers);
            const QJsonArray expected{site, via("route-0", {cidr}), twin, local};
            assert(config.value("route").toObject().value("rules").toArray() == expected);
            assert(origins.size() == 4 && origins[1].kind == Kind::DefguardAllowedIPs &&
                   origins[1].name == "route-0" && origins[1].profileRule == -1);
            assert(origins[2].kind == Kind::L3Bridge && origins[3].profileRule == 3);
            const auto excluded = config["inbounds"].toArray().first().toObject().value("route_exclude_address").toArray();
            assert(excluded.size() == 1 && !excluded.contains(cidr));
            const auto applied = config;
            ApplyDefguardRoutes(config, origins, {"route-0"});
            assert(config == applied && origins.size() == 4);
        }
    }

    void explicitRoutesAndOverlaps() {
        const auto manual = via("route-0", {"10.42.0.0/24"});
        const auto denied = QJsonObject{{"action", "reject"}, {"ip_cidr", QJsonArray{"10.42.1.128/25"}}};
        const auto second = QJsonObject{{"domain_suffix", QJsonArray{"remote.example"}}, {"outbound", "route-1"}, {"action", "route"}};
        const auto firstPeer = endpoint("route-0", {"10.42.0.0/24", "10.42.1.0/24"});
        const auto secondPeer = endpoint("route-1", {"10.42.1.0/24", "fd42::/64"});
        auto config = configFor({manual, denied, site, second, local}, firstPeer);
        config["endpoints"] = QJsonArray{secondPeer, firstPeer};
        QList<RouteRuleOrigin> origins(5);
        ApplyDefguardRoutes(config, origins, {"route-1", "route-0"});
        const QJsonArray expected{manual, denied, site, second, via("route-0", {"10.42.1.0/25"}),
                                  via("route-1", {"fd42::/64"}), local};
        assert(config.value("route").toObject().value("rules").toArray() == expected && origins.size() == expected.size());
        // An existing copy is not duplicated or identified by its display name.
        config = configFor({site, manual, local}, endpoint("route-0", {"10.42.0.0/24"}));
        const auto original = config;
        origins = QList<RouteRuleOrigin>(3);
        ApplyDefguardRoutes(config, origins, {"route-0"});
        assert(config == original && origins.size() == 3);
    }

    void preserveScope() {
        const auto peer = endpoint("route-0", {"10.42.1.0/24"});
        const auto unchanged = [&](const QJsonObject &original, const QStringList &tags, Kind kind = Kind::ProfileRule) {
            auto config = original;
            QList<RouteRuleOrigin> origins{{kind, 0, "custom"}, {Kind::ProfileRule, 1, "LAN"}};
            ApplyDefguardRoutes(config, origins, tags);
            assert(config == original && origins.size() == 2);
        };
        unchanged(configFor({site, local}, peer), {});
        unchanged(configFor({site, local}, peer), {"route-0"}, Kind::RawRule);
        unchanged(configFor({site, local}, endpoint("route-0", {"0.0.0.0/0", "::/0"})), {"route-0"});
        for (const auto *condition : {"process_name", "inbound", "port", "network", "invert", "ip_version"}) {
            auto scoped = site;
            scoped[condition] = true;
            unchanged(configFor({scoped, local}, peer), {"route-0"});
        }
        unchanged(configFor({via("route-0", {"10.42.1.55/32"}), local}, peer), {"route-0"});

        // Even the selected main profile can be restricted to a single app.
        auto appOnly = configFor({QJsonObject{{"action", "route"}, {"outbound", "proxy"},
                                              {"process_name", QJsonArray{"example"}}}, local},
                                 endpoint("proxy", {"10.42.0.0/24"}));
        auto route = appOnly.value("route").toObject();
        route["final"] = "direct";
        appOnly["route"] = route;
        unchanged(appOnly, {"proxy"});

        const QJsonObject sniff{{"action", "sniff"}};
        const QJsonObject gate{{"preferred_by", QJsonArray{"aux-0"}}, {"action", "route"}, {"outbound", "aux-0"}};
        auto config = configFor({sniff, gate}, endpoint("proxy", {"10.42.1.0/24"}));
        QList<RouteRuleOrigin> origins{{Kind::Sniff, -1, {}}, {Kind::EndpointGate, -1, "aux-0"}};
        ApplyDefguardRoutes(config, origins, {"proxy"});
        const QJsonArray expected{sniff, via("proxy", {"10.42.1.0/24"}), gate};
        assert(config.value("route").toObject().value("rules").toArray() == expected && origins[2].kind == Kind::EndpointGate);
    }
}

int main() {
    applyAfterSignIn();
    explicitRoutesAndOverlaps();
    preserveScope();
}
