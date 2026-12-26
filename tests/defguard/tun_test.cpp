#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardTun.h"

#include <QJsonArray>
#include <cassert>

namespace {
    using Configs::gen::includeDefguardTunRanges;

    const QJsonObject customTun{{"type", "tun"}, {"tag", "user-tun"}, {"route_exclude_address", QJsonArray{"10.0.0.0/8"}}};
    const QJsonObject customSet{{"type", "inline"}, {"tag", "user-ranges"},
                                {"rules", QJsonArray{QJsonObject{{"ip_cidr", QJsonArray{"10.0.0.0/8"}}}}}};

    QJsonObject generatedTun(const QJsonArray &excluded) {
        return {{"type", "tun"}, {"tag", "tun-in"}, {"route_exclude_address", excluded}};
    }

    QJsonObject privateSet(const QJsonArray &excluded) {
        return {{"type", "inline"}, {"tag", "throne-private-ranges"},
                {"rules", QJsonArray{QJsonObject{{"ip_cidr", excluded}}}}};
    }

    QJsonObject configWithSet(const QJsonObject &tun, const QJsonArray &sets) {
        return {{"inbounds", QJsonArray{customTun, tun}},
                {"route", QJsonObject{{"rule_set", sets}, {"final", "proxy"}}}};
    }

    void explicitExclusions() {
        const auto tun = generatedTun({"127.0.0.0/8", "255.255.255.255/32", "10.42.0.0/22", "10.55.0.36/30",
                                       "fd12::/126", "192.168.0.0/16", "::1/128"});
        QJsonObject config{{"inbounds", QJsonArray{tun, customTun}}};
        // Nested and repeated cuts, a single host of each family, and all the static exclusions.
        const QStringList ranges{"10.42.1.8/32", "10.42.1.0/24", "10.42.1.0/24", "10.55.0.36/32",
                                 "fd12::1/128", "127.0.0.1/32", "255.255.255.254/31", "::/127"};
        includeDefguardTunRanges(config, ranges);
        const auto expected = generatedTun({"127.0.0.0/8", "255.255.255.255/32", "10.42.0.0/24", "10.42.2.0/23",
                                            "10.55.0.37/32", "10.55.0.38/31", "fd12::/128", "fd12::2/127",
                                            "192.168.0.0/16", "::1/128"});
        const QJsonObject wanted{{"inbounds", QJsonArray{expected, customTun}}};
        assert(config == wanted);
        includeDefguardTunRanges(config, ranges);
        assert(config == wanted);
    }

    void inlineExclusions() {
        auto tun = generatedTun({"10.42.0.0/23", "127.0.0.0/8"});
        tun["auto_redirect"] = true;
        tun["route_exclude_address_set"] = QJsonArray{"throne-private-ranges", "user-ranges"};
        auto config = configWithSet(tun, {customSet, privateSet({"10.42.0.0/22", "fd00::/8"})});
        includeDefguardTunRanges(config, {"10.42.1.0/24", "fd00::/9"});

        tun["route_exclude_address"] = QJsonArray{"10.42.0.0/24", "127.0.0.0/8"};
        assert(config == configWithSet(tun, {customSet, privateSet({"10.42.0.0/24", "10.42.2.0/23", "fd80::/9"})}));

        // Covering everything removes the generated set and just its own reference.
        includeDefguardTunRanges(config, {"10.0.0.0/8", "fc00::/7"});
        tun["route_exclude_address"] = QJsonArray{"127.0.0.0/8"};
        tun["route_exclude_address_set"] = QJsonArray{"user-ranges"};
        assert(config == configWithSet(tun, {customSet}));

        tun["route_exclude_address_set"] = QJsonArray{"throne-private-ranges"};
        config = configWithSet(tun, {privateSet({"10.42.1.0/24"})});
        includeDefguardTunRanges(config, {"10.42.1.0/24"});
        tun.remove("route_exclude_address_set");
        assert(config == configWithSet(tun, {}));
    }

    void unmodifiedConfigs() {
        auto unchanged = [](const QJsonObject &original, const QStringList &ranges) {
            auto config = original;
            includeDefguardTunRanges(config, ranges);
            assert(config == original);
        };
        const QStringList ranges{"10.1.0.0/16"};
        unchanged({}, ranges);
        unchanged({{"inbounds", QJsonArray{customTun}}}, ranges);
        auto tun = generatedTun({"10.0.0.0/8", "fc00::/7"});
        unchanged(configWithSet(tun, {}), {});
        unchanged(configWithSet(tun, {}), {"0.0.0.0/0", "::/0"});
        auto other = tun;
        other["type"] = "mixed";
        unchanged(configWithSet(other, {}), ranges);

        // A tag alone is insufficient. The generated TUN must reference the inline set.
        tun["route_exclude_address"] = QJsonArray{"127.0.0.0/8"};
        unchanged(configWithSet(tun, {privateSet({"10.0.0.0/8"})}), ranges);
        tun["route_exclude_address_set"] = QJsonArray{"throne-private-ranges"};
        const QJsonObject remote{{"type", "remote"}, {"tag", "throne-private-ranges"}};
        unchanged(configWithSet(tun, {remote}), ranges);
    }
}

int main() {
    explicitExclusions();
    inlineExclusions();
    unmodifiedConfigs();
}
