#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardStart.h"
#include <QJsonArray>
#include <cassert>

int main() {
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
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, false, ok, {}).isEmpty());
    assert(config == original && calls == 0);
    assert(!Configs::AuthorizeDefguardEndpoints(config, {8}, true, ok, {}).isEmpty());
    assert(config == original && calls == 0);
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, true, ok, [] { return true; }).isEmpty());
    assert(config == original && calls == 0);
    assert(Configs::AuthorizeDefguardEndpoints(config, {7}, true, ok, {}).isEmpty());
    assert(calls == 1 && config.value("route") == original.value("route"));
    const auto generated = config.value("endpoints").toArray().first().toObject();
    assert(generated.value("tag") == "route-0" && generated.value("detour") == "config-1");
    assert(!generated.contains("_throne_defguard_profile") && generated.contains("private_key"));
    assert(config.value("endpoints").toArray().at(1) == endpoints.at(1));
    config = original;
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, true,
                                                [](int, QString &error) {
                                                    error = "MFA rejected";
                                                    return QJsonObject{};
                                                },
                                                {})
                .isEmpty());
    assert(config == original);
    config["endpoints"] = QJsonArray{placeholder, placeholder};
    const auto duplicate = config;
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, true, ok, {}).isEmpty());
    assert(config == duplicate && calls == 1);

    // Cancelling after a successful sign-in, or rejecting a later location, must
    // leave every placeholder intact and keep partial credentials out of the config.
    config = original;
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7}, true, ok, [&] { return calls == 2; }).isEmpty());
    assert(config == original && calls == 2);
    auto other = placeholder;
    other["_throne_defguard_profile"] = 8;
    other["tag"] = "route-1";
    config["endpoints"] = QJsonArray{placeholder, other};
    const auto pair = config;
    auto secondFails = [&](int id, QString &error) {
        if (id == 7) return ok(id, error);
        error = "Second sign-in rejected";
        return QJsonObject{};
    };
    assert(!Configs::AuthorizeDefguardEndpoints(config, {7, 8}, true, secondFails, {}).isEmpty());
    assert(config == pair && calls == 3);
}
