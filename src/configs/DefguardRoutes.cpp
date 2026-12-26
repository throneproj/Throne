#include "include/configs/DefguardRoutes.h"
#include "include/configs/DefguardRanges.h"
#include "include/configs/DefguardTun.h"
#include "include/configs/TunRanges.h"

#include <QJsonArray>
#include <QHash>
#include <utility>

namespace Configs {
    namespace {
        using Kind = RouteRuleOriginKind;

        // Only unrestricted site rules opt a secondary profile into routing its
        // advertised networks. A port, app, inbound or other condition must not
        // turn into permission to use this VPN for every connection.
        bool siteRoute(const QJsonObject &rule) {
            if (rule.value("action") != "route" || !rule.contains("outbound")) return false;
            bool site = false;
            for (auto it = rule.constBegin(); it != rule.constEnd(); ++it) {
                const auto key = it.key();
                if (key == "action" || key == "outbound") continue;
                if (key != "domain" && key != "domain_suffix" && key != "domain_keyword" && key != "domain_regex")
                    return false;
                site = true;
            }
            return site;
        }

        bool privateFallback(const QJsonObject &rule) {
            return rule.size() == 3 && rule.value("action") == "route" && rule.value("outbound") == "direct" &&
                   rule.value("ip_is_private").toBool();
        }

        // Keep explicit CIDR decisions, including an existing manual copy of
        // AllowedIPs, and let a partial copy cover just the listed subnets.
        void collectExplicitNetworks(const QJsonObject &rule, QStringList &networks) {
            if (!rule.contains("ip_cidr")) return;
            const auto action = rule.value("action").toString();
            if (action != "route" && action != "reject" && action != "bypass") return;
            for (auto it = rule.constBegin(); it != rule.constEnd(); ++it) {
                const auto key = it.key();
                if (key != "ip_cidr" && key != "action" && key != "outbound" && key != "method" && key != "no_drop")
                    return;
            }
            const auto cidrs = rule.value("ip_cidr");
            if (cidrs.isString()) networks << cidrs.toString();
            for (const auto &cidr : cidrs.toArray()) networks << cidr.toString();
        }
    } // namespace

    void ApplyDefguardRoutes(QJsonObject &config, QList<RouteRuleOrigin> &origins, const QStringList &defguardTags) {
        if (defguardTags.isEmpty()) return;
        auto route = config.value("route").toObject();
        auto rules = route.value("rules").toArray();
        if (!route.value("rules").isArray() || origins.size() != rules.size()) return;

        QHash<QString, QStringList> ranges;
        for (const auto &value : config.value("endpoints").toArray()) {
            const auto endpoint = value.toObject();
            if (endpoint.contains("_throne_defguard_profile")) return;
            const auto tag = endpoint.value("tag").toString();
            if (!tag.isEmpty() && defguardTags.contains(tag)) ranges.insert(tag, DefguardRouteRanges(endpoint));
        }
        if (ranges.isEmpty()) return;

        QStringList targets, claimed;
        qsizetype insertAt = rules.size();
        for (qsizetype i = 0; i < rules.size(); ++i) {
            const auto &origin = origins.at(i);
            if (origin.kind == Kind::RawRule || origin.kind == Kind::DefguardAllowedIPs) return;
            const auto rule = rules.at(i).toObject();
            if (origin.kind == Kind::ProfileRule) {
                const auto tag = rule.value("outbound").toString();
                if (ranges.contains(tag) && siteRoute(rule)) targets << tag;
                collectExplicitNetworks(rule, claimed);
                if (i < insertAt && privateFallback(rule)) {
                    insertAt = i;
                    // A pre-match L3 copy of private → direct must not win first.
                    if (i > 0 && origins.at(i - 1).kind == Kind::L3Bridge &&
                        origins.at(i - 1).profileRule == origin.profileRule) --insertAt;
                }
            } else if (i < insertAt && (origin.kind == Kind::EndpointGate || origin.kind == Kind::BlockFinal ||
                       origin.kind == Kind::TunnelGate || (origin.kind == Kind::L3Bridge && origin.profileRule < 0))) {
                insertAt = i;
            }
        }

        // Explicit site destinations win overlaps in saved rule order. The main
        // profile participates by default only when it is the final outbound.
        targets << route.value("final").toString("proxy");
        QStringList automatic;
        for (const auto &tag : std::as_const(targets)) {
            const auto advertised = ranges.take(tag);
            if (advertised.isEmpty()) continue;
            const auto selected = gen::rangesWithout(advertised, claimed);
            if (selected.isEmpty()) continue;
            rules.insert(insertAt, QJsonObject{{"ip_cidr", QJsonArray::fromStringList(selected)},
                                               {"action", "route"}, {"outbound", tag}});
            origins.insert(insertAt++, {Kind::DefguardAllowedIPs, -1, tag});
            automatic << selected;
            claimed << advertised;
        }
        if (automatic.isEmpty()) return;
        route["rules"] = rules;
        config["route"] = route;
        gen::includeDefguardTunRanges(config, automatic);
    }
} // namespace Configs
