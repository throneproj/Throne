#include "include/configs/DefguardTun.h"
#include "include/configs/TunRanges.h"

#include <QJsonArray>

namespace Configs::gen {
    namespace {
        QJsonArray excludeExcept(const QJsonArray &addresses, const QStringList &ranges) {
            QStringList cidrs;
            for (const auto &address : addresses) {
                if (!address.isString()) return addresses;
                cidrs << address.toString();
            }
            return QJsonArray::fromStringList(rangesWithout(cidrs, ranges));
        }

        // Linux auto_redirect stores the private bypass in an inline set so the DNS hijack runs first.
        void updatePrivateRanges(QJsonObject &config, QJsonObject &inbound, const QStringList &ranges) {
            auto refs = inbound.value("route_exclude_address_set").toArray();
            if (!refs.contains(tags::privateRangesRuleSet)) return;

            auto route = config.value("route").toObject();
            auto sets = route.value("rule_set").toArray();
            for (qsizetype i = 0; i < sets.size(); ++i) {
                auto set = sets.at(i).toObject();
                if (set.value("tag") != tags::privateRangesRuleSet || set.value("type") != "inline") continue;
                auto rules = set.value("rules").toArray();
                for (qsizetype j = rules.size(); j-- > 0;) {
                    auto rule = rules.at(j).toObject();
                    if (rule.size() != 1 || !rule.value("ip_cidr").isArray()) continue;
                    const auto remaining = excludeExcept(rule.value("ip_cidr").toArray(), ranges);
                    // Empty match conditions could turn the bypass into a match for every address.
                    if (remaining.isEmpty()) {
                        rules.removeAt(j);
                    } else {
                        rule["ip_cidr"] = remaining;
                        rules.replace(j, rule);
                    }
                }
                if (rules.isEmpty()) {
                    sets.removeAt(i);
                    for (qsizetype j = refs.size(); j-- > 0;)
                        if (refs.at(j) == tags::privateRangesRuleSet) refs.removeAt(j);
                    if (refs.isEmpty()) inbound.remove("route_exclude_address_set");
                    else inbound["route_exclude_address_set"] = refs;
                } else {
                    set["rules"] = rules;
                    sets.replace(i, set);
                }
                route["rule_set"] = sets;
                config["route"] = route;
                return;
            }
        }
    } // namespace

    void includeDefguardTunRanges(QJsonObject &config, const QStringList &ranges) {
        if (ranges.isEmpty()) return;
        auto inbounds = config.value("inbounds").toArray();
        for (qsizetype i = 0; i < inbounds.size(); ++i) {
            auto inbound = inbounds.at(i).toObject();
            if (inbound.value("tag") != tags::tunIn || inbound.value("type") != "tun") continue;

            // Never reclaim the static loopback and broadcast exclusions, even for a broad peer prefix.
            auto cuts = ranges;
            cuts.removeIf([](const QString &cidr) { return cidr.endsWith("/0"); });
            cuts = rangesWithout(cuts, {"127.0.0.0/8", "::1/128", "255.255.255.255/32"});
            if (cuts.isEmpty()) return;
            const auto excluded = inbound.value("route_exclude_address");
            if (excluded.isArray()) inbound["route_exclude_address"] = excludeExcept(excluded.toArray(), cuts);
            updatePrivateRanges(config, inbound, cuts);
            inbounds.replace(i, inbound);
            config["inbounds"] = inbounds;
            return;
        }
    }
}
