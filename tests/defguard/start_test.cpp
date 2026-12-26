#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardStart.h"
#include "include/global/RunningProfiles.hpp"
#include <QJsonArray>
#include <cassert>

int main() {
    // The main path and each routed location have distinct probe targets.
    // A restart can reuse the very same tags, so an earlier reply is stale.
    Configs::RunningRouteRules live;
    live.connectionGeneration = 1;
    live.defguardTestTags = {{6, "proxy"}, {7, "route-0"}, {8, "route-1"}};
    assert(live.matchesDefguard(6, "proxy", 1));
    assert(live.matchesDefguard(7, "route-0", 1));
    assert(live.matchesDefguard(8, "route-1", 1));
    assert(!live.matchesDefguard(7, "proxy", 1));
    assert(!live.matchesDefguard(7, "route-1", 1));
    assert(!live.matchesDefguard(9, "route-0", 1));
    assert(!live.matchesDefguard(9, "", 1));
    ++live.connectionGeneration;
    assert(!live.matchesDefguard(7, "route-0", 1));
    assert(live.matchesDefguard(7, "route-0", 2));
    live = {};
    assert(!live.matchesDefguard(7, "route-0", 2));

    QJsonObject placeholder{
        {"type", "wireguard"}, {"tag", "route-0"}, {"detour", "config-1"}, {"_throne_defguard_profile", 7}};
    QJsonArray endpoints{placeholder, QJsonObject{{"type", "wireguard"}, {"tag", "ordinary"}}};
    QJsonArray rules{QJsonObject{{"domain", "internal.example"}, {"outbound", "route-0"}}};
    QJsonObject config{{"endpoints", endpoints}, {"route", QJsonObject{{"rules", rules}}}};
    const QJsonObject original = config;
    int calls = 0;
    auto ok = [&](int id, QString &) {
        assert(id == 7);
        ++calls;
        return QJsonObject{{"type", "wireguard"},
                           {"tag", "must-not-change"},
                           {"detour", "must-not-change"},
                           {"private_key", "test-only"},
                           {"address", QJsonArray{"10.0.0.3/32"}},
                           {"peers", QJsonArray{QJsonObject{{"allowed_ips", QJsonArray{"10.0.0.0/8"}}}}}};
    };
    // The policy callback decides how to authorize; this builder no longer rejects unattended starts.
    assert(!Configs::AuthorizeDefguardEndpoints(config, {8}, ok, {}).isEmpty());
    assert(config == original && calls == 0);
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, ok, [] { return true; }).isEmpty());
    assert(config == original && calls == 0);
    assert(Configs::AuthorizeDefguardEndpoints(config, {7}, ok, {}).isEmpty());
    assert(calls == 1 && config.value("route") == original.value("route"));
    const auto generated = config.value("endpoints").toArray().first().toObject();
    assert(generated.value("tag") == "route-0" && generated.value("detour") == "config-1");
    assert(!generated.contains("_throne_defguard_profile") && generated.contains("private_key"));
    assert(config.value("endpoints").toArray().at(1) == endpoints.at(1));
    config = original;
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7},
                                                [](int, QString &error) {
                                                    error = "MFA rejected";
                                                    return QJsonObject{};
                                                },
                                                {})
                .isEmpty());
    assert(config == original);

    // The same Defguard location used as both the main path and a route outbound:
    // authorize once and reuse the same session endpoint for every marker.
    auto routePlaceholder = placeholder;
    routePlaceholder["tag"] = "route-chain-0";
    routePlaceholder["detour"] = "config-2";
    config["endpoints"] = QJsonArray{placeholder, routePlaceholder};
    const int callsBeforeDuplicate = calls;
    assert(Configs::AuthorizeDefguardEndpoints(config, {7}, ok, {}).isEmpty());
    assert(calls == callsBeforeDuplicate + 1);
    const auto duplicateEndpoints = config.value("endpoints").toArray();
    assert(duplicateEndpoints.size() == 2);
    const auto first = duplicateEndpoints.at(0).toObject();
    const auto second = duplicateEndpoints.at(1).toObject();
    assert(first.value("tag") == "route-0" && second.value("tag") == "route-chain-0");
    assert(second.value("detour") == "config-2");
    assert(!first.contains("_throne_defguard_profile") && !second.contains("_throne_defguard_profile"));
    assert(first.value("private_key") == second.value("private_key"));
    assert(first.value("peers") == second.value("peers"));
    config = original;

    // Cancelling after a successful sign-in, or rejecting a later location, must
    // leave every placeholder intact and keep partial credentials out of the config.
    config = original;
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, ok, [&] { return calls == callsBeforeDuplicate + 2; }).isEmpty());
    assert(config == original);
    auto other = placeholder;
    other["_throne_defguard_profile"] = 8;
    other["tag"] = "route-1";
    config["endpoints"] = QJsonArray{placeholder, other};
    const auto pair = config;
    int pairCalls = 0;
    auto secondFails = [&](int id, QString &error) {
        ++pairCalls;
        if (pairCalls > 1) {
            error = "Second sign-in rejected";
            return QJsonObject{};
        }
        return QJsonObject{{"type", "wireguard"},
                           {"private_key", "test-only"},
                           {"address", QJsonArray{"10.0.0.3/32"}},
                           {"peers", QJsonArray{QJsonObject{{"allowed_ips", QJsonArray{"10.0.0.0/8"}}}}}};
    };
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7, 8}, secondFails, {}).isEmpty());
    assert(config == pair && pairCalls == 2);
}
