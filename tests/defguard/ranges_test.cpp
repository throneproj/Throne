#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardRanges.h"
#include <QJsonArray>
#include <cassert>

int main() {
    using Configs::DefguardRouteRanges;
    const auto peer = [](const QJsonArray &ranges) { return QJsonObject{{"allowed_ips", ranges}}; };
    const auto endpoint = [](const QJsonArray &peers) {
        return QJsonObject{{"type", "wireguard"}, {"address", QJsonArray{"10.42.0.2/32"}}, {"peers", peers}};
    };

    // Normalize host bits and spelling before deduplication. Keep public routes and
    // more specific prefixes in the order in which they first appeared across peers.
    const auto config = endpoint({
        peer({"10.42.7.8/8", "172.20.9.7/12", "192.168.19.123/24", "FD42:0001::7/64", "10.42.7.9/32"}),
        peer({"10.0.0.0/8", "fd42:1::/64", "10.42.7.8/24", "203.0.113.7/27", "2001:db8:1::a/128"}),
        peer({"203.0.113.15/27", "2001:db8:1::a/128", "2001:db8:ff::1/48", "8.8.8.8/32"}),
    });
    const auto original = config;
    const QStringList expected{"10.0.0.0/8", "172.16.0.0/12", "192.168.19.0/24", "fd42:1::/64", "10.42.7.9/32",
                               "10.42.7.0/24", "203.0.113.0/27", "2001:db8:1::a/128", "2001:db8:ff::/48", "8.8.8.8/32"};
    assert(DefguardRouteRanges(config) == expected);
    assert(config == original);

    const auto defaults = endpoint({
        peer({"0.0.0.0/0", "::/0", "192.0.2.4/0", "fd01::1/0", "0.0.0.0/1", "128.0.0.0/1", "::/1", "8000::/1"}),
        peer({"10.20.3.4/24", "fd00:1::/64"}),
    });
    assert(DefguardRouteRanges(defaults) == (QStringList{"10.20.3.0/24", "fd00:1::/64"}));

    const auto protectedDestinations = endpoint({
        peer({"0.0.0.0/32", "127.0.0.1/32", "127.42.0.0/16", "126.0.0.0/7", "224.0.0.0/4",
              "239.1.1.1/32", "192.0.0.0/2", "255.255.255.255/32", "255.255.255.254/31"}),
        peer({"::/128", "::1/128", "::/126", "ff02::1/128", "ff00::/8", "fe00::/7",
              "::ffff:192.0.2.1/128", "::ffff:0:0/96", "::fffe:0:0/95"}),
    });
    assert(DefguardRouteRanges(protectedDestinations).isEmpty());

    const auto malformed = endpoint({
        QJsonValue::Null, 4, QJsonObject{{"allowed_ips", "10.0.0.0/8"}},
        peer({true, 2, "", "bad", "10.0.0.1", "10/8", "010.0.0.1/8", "10.0.0.1/255.255.255.0",
              "10.1.1.1/33", "10.1.1.1/-1", "10.1.1.1/024", "10.1.1.1/24/1", "10.1.1.1/+24",
              "fe80::5%eth0/64", "fe80::5%/64", "2001:db8::1/129", "fd01::/64", "10.1.2.3/32"}),
    });
    assert(DefguardRouteRanges(malformed) == (QStringList{"fd01::/64", "10.1.2.3/32"}));
    assert(DefguardRouteRanges({}).isEmpty());
    assert(DefguardRouteRanges(endpoint({})).isEmpty());
    auto other = config;
    other["type"] = "direct";
    assert(DefguardRouteRanges(other).isEmpty());
}
