#include "include/configs/generate.h"
#include "include/configs/generate_internal.h"
#include "include/api/RPC.h"
#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/HopPath.h"
#include "include/configs/common/Protocols.h"
#include "include/configs/common/ResolverSource.h"
#include "include/configs/common/utils.h"
#include "include/global/Configs.hpp"

#include <QApplication>
#include <QFileInfo>
#include <QHostAddress>
#include <QMutex>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QThreadPool>


#include "include/database/GroupsRepo.h"
#include "include/database/IpListsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"


#include "include/database/entities/Profile.h"
#include "include/global/OtpPlaceholder.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/global/VpnCredentialOverride.hpp"
#ifdef Q_OS_LINUX
#include "include/sys/linux/systemChecks.h"
#endif

#include <algorithm>
#include <cstring>
#include <optional>
#include <string_view>

namespace Configs {
    using namespace gen;

    namespace {

        struct SelectorSink {
            QJsonArray *ruleSets = nullptr;
            QJsonArray *domains = nullptr;
            QJsonArray *suffixes = nullptr;
            QJsonArray *keywords = nullptr;
            QJsonArray *regexes = nullptr;
            QJsonArray *ipCIDRs = nullptr;
        };

        SelectorSink sinkFor(DomainSelectors &selectors) {
            return {
                .ruleSets = &selectors.ruleSets,
                .domains = &selectors.domains,
                .suffixes = &selectors.suffixes,
                .keywords = &selectors.keywords,
                .regexes = &selectors.regexes,
            };
        }

        void parseSelectorList(const QStringList &items, const SelectorSink &sink) {
            const std::pair<QLatin1String, QJsonArray *> kinds[] = {
                {QLatin1String("ruleset:"), sink.ruleSets},
                {QLatin1String("domain:"), sink.domains},
                {QLatin1String("suffix:"), sink.suffixes},
                {QLatin1String("keyword:"), sink.keywords},
                {QLatin1String("regex:"), sink.regexes},
                {QLatin1String("ip:"), sink.ipCIDRs},
            };
            for (const auto &rawItem : items) {
                const QString item = rawItem.trimmed();
                for (const auto &[prefix, target] : kinds) {
                    if (!item.startsWith(prefix)) continue;
                    const QString value = item.mid(prefix.size()).trimmed();
                    if (target != nullptr && !value.isEmpty()) *target << value;
                    break;
                }
            }
        }

        // A .srs/.json URL downloads as is under its hashed tag, a built-in name through the mirror. An unknown name fails
        // here instead of at core start, unless the profile is raw: its structured rules are stale copies.
        void collectRuleSets(BuildContext &ctx, const RouteProfile &route) {
            auto &sets = ctx.prerequisites.routing.ruleSets;
            for (qsizetype index = 0; index < route.Rules.size(); index++) {
                const auto &rule = route.Rules.at(index);
                if (rule->disabled || rule->type == endpointPreferredBy) continue;
                for (const auto &raw : rule->rule_set) {
                    const QString entry = raw.trimmed();
                    if (entry.isEmpty()) continue;
                    const QString tag = get_rule_set_name(entry);
                    if (std::any_of(sets.cbegin(), sets.cend(), [&tag](const auto &set) { return set.first == tag; })) continue;
                    if (is_rule_set_url(entry)) {
                        sets.append({tag, entry});
                        continue;
                    }
                    const QString listed = entry == QLatin1String(adblockRuleSetTag) ? QString(adblockRuleSetUrl) : rule_set_list_url(entry);
                    if (listed.isEmpty()) {
                        if (route.isRaw) continue;
                        ctx.error = "Unknown rule-set \"" + entry + "\" in rule \"" + route.RuleLabel(index) + "\" of routing profile \"" + route.name + "\"";
                        return;
                    }
                    sets.append({tag, get_jsdelivr_link(listed)});
                }
            }
        }

        // The core has no bridge backend for Windows on ARM, and a failed one aborts the config.
        bool l3BridgeEnabled(const BuildContext &ctx) {
#if defined(Q_OS_WIN) && defined(Q_PROCESSOR_ARM)
            return false;
#else
            return ctx.tunEnabled && ctx.policy.listeners && dataManager->settingsRepo->vpn_l3_bridge;
#endif
        }

        using Subnet = QPair<QHostAddress, int>;

        // Two subnets are nested or apart. False when one is invalid.
        bool subnetsOverlap(const Subnet &lhs, const Subnet &rhs) {
            return lhs.second <= rhs.second ? rhs.first.isInSubnet(lhs) : lhs.first.isInSubnet(rhs);
        }

        // By address, the wider one first where two start alike.
        bool subnetBefore(const Subnet &lhs, const Subnet &rhs) {
            if (lhs.first.protocol() != rhs.first.protocol()) return lhs.first.protocol() < rhs.first.protocol();
            const auto a = lhs.first.toIPv6Address();
            const auto b = rhs.first.toIPv6Address();
            if (const int order = std::memcmp(a.c, b.c, sizeof(a.c)); order != 0) return order < 0;
            return lhs.second < rhs.second;
        }

        // Sorted, without the invalid ones and those inside another.
        QList<Subnet> outermostSubnets(const QStringList &cidrs) {
            QList<Subnet> all;
            for (const auto &cidr : cidrs) all << QHostAddress::parseSubnet(cidr);
            std::sort(all.begin(), all.end(), subnetBefore);
            QList<Subnet> outermost;
            for (const auto &subnet : std::as_const(all)) {
                if (subnet.second >= 0 && (outermost.isEmpty() || !subnetsOverlap(outermost.last(), subnet))) outermost << subnet;
            }
            return outermost;
        }

        // Null when none does. Only the two neighbours of a range can overlap it, so lists of thousands stay cheap.
        const Subnet *findOverlap(const QList<Subnet> &outermost, const Subnet &range) {
            const auto next = std::lower_bound(outermost.cbegin(), outermost.cend(), range, subnetBefore);
            if (next != outermost.cend() && subnetsOverlap(range, *next)) return &*next;
            if (next != outermost.cbegin() && subnetsOverlap(range, *std::prev(next))) return &*std::prev(next);
            return nullptr;
        }

        bool overlapsAny(const QList<Subnet> &outermost, const QString &cidr) {
            return findOverlap(outermost, QHostAddress::parseSubnet(cidr)) != nullptr;
        }

        Subnet upperHalf(const Subnet &range) {
            const int bit = range.second;
            if (range.first.protocol() == QAbstractSocket::IPv4Protocol) return {QHostAddress(range.first.toIPv4Address() | (0x80000000u >> bit)), bit + 1};
            auto address = range.first.toIPv6Address();
            address[bit / 8] |= quint8(0x80 >> (bit % 8));
            return {QHostAddress(address), bit + 1};
        }

        void addAround(QStringList &out, const Subnet &range, const QList<Subnet> &holes) {
            const auto *hole = findOverlap(holes, range);
            if (hole == nullptr) {
                out << range.first.toString() + '/' + QString::number(range.second);
            } else if (hole->second > range.second) {
                addAround(out, {range.first, range.second + 1}, holes);
                addAround(out, upperHalf(range), holes);
            }
        }

        QList<int> groupProxyIDs(int gid)
        {
            const auto group = dataManager->groupsRepo->GetGroup(gid);
            if (group == nullptr) return {};
            QList<int> ids;
            if (group->front_proxy_id >= 0) ids << group->front_proxy_id;
            if (group->landing_proxy_id >= 0) ids << group->landing_proxy_id;
            return ids;
        }

        // A selector member is wrapped in its own group's front/landing; the started profile's group wraps the whole selector.
        QList<int> memberGroupProxyIDs(const QList<int> &memberIDs)
        {
            QSet<int> groups;
            QList<int> ids;
            for (int pid : memberIDs) {
                const auto member = getProfile(pid);
                if (member == nullptr || groups.contains(member->gid)) continue;
                groups.insert(member->gid);
                for (int id : groupProxyIDs(member->gid)) {
                    if (!ids.contains(id)) ids << id;
                }
            }
            return ids;
        }

    } // namespace

    namespace gen {

        QStringList rangesWithout(const QStringList &ranges, const QStringList &holes) {
            const auto cuts = outermostSubnets(holes);
            QStringList out;
            for (const auto &cidr : ranges) {
                const auto range = QHostAddress::parseSubnet(cidr);
                if (findOverlap(cuts, range) == nullptr) out << cidr;
                else addAround(out, range, cuts);
            }
            return out;
        }

        AutoSelectorPlan selectorPlan(BuildContext &ctx, const std::shared_ptr<Profile> &selectorEnt, bool forRule) {
            const std::pair key{selectorEnt->id, forRule};
            if (const auto it = ctx.selectorPlans.constFind(key); it != ctx.selectorPlans.cend()) return *it;
            auto plan = forRule ? PlanRuleAutoSelector(selectorEnt) : PlanAutoSelector(selectorEnt, ctx.ent->gid);
            // The Rule Tester builds on the UI thread and never connects.
            if (forRule && offlineValidation()) plan.build = plan.build.mid(0, autoSelector::kRulePoolSize);
            ctx.selectorPlans.insert(key, plan);
            return plan;
        }

    } // namespace gen

    namespace {

        // Decided up front: the sidecar's DNS carve-outs must be in place before the first connection.
        bool proxyPathUsesXray(BuildContext &ctx, const std::shared_ptr<Profile> &ent)
        {
            if (ent->type == "chain") {
                if (auto chain = ent->Chain(); chain != nullptr) {
                    for (int pid : chain->list) {
                        auto hop = getProfile(pid);
                        if (hop == nullptr) continue;
                        if (hop->type == "autoselector" ? proxyPathUsesXray(ctx, hop) : usesXrayCore(hop)) return true;
                    }
                }
                return false;
            }
            if (ent->type == "autoselector") {
                const auto plan = selectorPlan(ctx, ent);
                for (int pid : plan.build) {
                    auto member = getProfile(pid);
                    if (member != nullptr && usesXrayCore(member)) return true;
                }
                for (int id : memberGroupProxyIDs(plan.build)) {
                    if (auto proxy = getProfile(id); proxy != nullptr && usesXrayCore(proxy)) return true;
                }
                return false;
            }
            return usesXrayCore(ent);
        }

        QList<int> unwrapChain(int entID) {
            return OwnHops(getProfile(entID));
        }

    } // namespace

    namespace gen {

        void calculatePrerequisites(BuildContext &ctx) {
            const auto &settings = *dataManager->settingsRepo;
            ctx.tunEnabled = settings.spmode_vpn;
            ctx.os = getOS();
#ifdef Q_OS_LINUX
            ctx.isResolvedUsed = isSystemdResolvedDefaultResolver();
#endif
            ctx.dns = RouteDns::OfRoute(ctx.routeId, &ctx.routeOwnsDns);
            auto &preReqs = ctx.prerequisites;

            auto routeChain = dataManager->routesRepo->GetRouteProfile(ctx.routeId);
            if (routeChain == nullptr) {
                ctx.error = "Routing profile does not exist, try resetting the routing profile in Network Settings";
                return;
            }
            // A verbatim raw profile takes no twins, and an unreachable bridge still starts a tun.
            ctx.l3Bridge = l3BridgeEnabled(ctx) && !(routeChain->isRaw && routeChain->preventModifications);
            preReqs.routing.adblock = settings.adblock_enable && !(routeChain->isRaw && routeChain->preventModifications);

            if (auto exitRefusal = exitError(); !exitRefusal.isEmpty()) {
                ctx.error = std::move(exitRefusal);
                return;
            }

            auto neededOutbounds = routeChain->get_used_outbounds();
            preReqs.routing.outboundMap[-1] = tags::proxy;
            preReqs.routing.outboundMap[-2] = tags::direct;
            preReqs.routing.outboundMap[warpBypassID] = exitWrapperOn() ? tags::warpBypass : tags::proxy;
            int suffix = 0;
            if (proxyPathUsesXray(ctx, ctx.ent)) ctx.proxyUsesXray = true;
            for (const auto &item: *neededOutbounds) {
                if (item < 0 || preReqs.routing.outboundMap.contains(item)) continue;
                auto neededEnt = getProfile(item);
                if (neededEnt == nullptr) {
                    ctx.error = "The routing profile is referencing outbounds that no longer exist, consider revising your settings";
                    return;
                }
                if (neededEnt->type == "autoselector" && item == ctx.ent->id) {
                    preReqs.routing.outboundMap[item] = preReqs.routing.outboundMap[warpBypassID];
                    continue;
                }
                if (ctx.error = RouteOutboundProblem(neededEnt, getProfile).text; !ctx.error.isEmpty()) return;
                // Wrapped in its own group's landing/front, as when the profile is started on its own.
                const auto hopIDs = WithGroupHops(OwnHops(neededEnt), dataManager->groupsRepo->GetGroup(neededEnt->gid));
                preReqs.routing.outboundMap[item] = hopTag(tags::routeChainPrefix, suffix);
                preReqs.routing.routeOutboundGroups << RoutingDeps::RouteOutboundGroup{hopIDs, neededEnt->type == "chain" ? neededEnt : nullptr, neededEnt, suffix};
                suffix += static_cast<int>(hopIDs.size());
            }

            if (!routeChain->endpointProfileIDs.isEmpty()) {
                QSet<int> usedProfileIDs;
                for (const auto &routeGroup : preReqs.routing.routeOutboundGroups) {
                    for (int hopID : routeGroup.hopIDs) usedProfileIDs << hopID;
                    if (routeGroup.profile->type != "autoselector") continue;
                    for (int proxyID : memberGroupProxyIDs(selectorPlan(ctx, routeGroup.profile, true).build)) usedProfileIDs << proxyID;
                }
                const auto entHopIDs = unwrapChain(ctx.ent->id);
                for (int hopID : entHopIDs) usedProfileIDs << hopID;
                auto entGroupProxyIDs = groupProxyIDs(ctx.ent->gid);
                if (const auto selectorEnt = RunningSelectorOf(ctx.ent, getProfile); selectorEnt != nullptr)
                    entGroupProxyIDs << memberGroupProxyIDs(selectorPlan(ctx, selectorEnt).build);
                for (int proxyID : entGroupProxyIDs) usedProfileIDs << proxyID;
                int auxSuffix = 0;
                for (int endpointID : routeChain->endpointProfileIDs) {
                    auto endpointEnt = getProfile(endpointID);
                    if (endpointEnt == nullptr || endpointEnt->outbound == nullptr) {
                        ctx.error = QObject::tr("The routing profile lists an endpoint profile (id %1) that no longer exists").arg(endpointID);
                        return;
                    }
                    const auto endpointName = endpointEnt->outbound->DisplayTypeAndName();
                    // unwrapChain reverses the stored list, so hop 0 is the exit that carries the tag.
                    const auto hopIDs = unwrapChain(endpointID);
                    if (hopIDs.isEmpty()) {
                        ctx.error = QObject::tr("%1 is listed as a routing profile endpoint but is empty or corrupted").arg(endpointName);
                        return;
                    }
                    auto exitEnt = getProfile(hopIDs.first());
                    if (exitEnt == nullptr || exitEnt->outbound == nullptr) {
                        ctx.error = QObject::tr("%1 is listed as a routing profile endpoint but a hop of it no longer exists").arg(endpointName);
                        return;
                    }
                    if (!Protocols::Is(exitEnt->type, Protocols::VpnEndpoint)) {
                        ctx.error = QObject::tr("%1 is listed as a routing profile endpoint, so its last hop must be an OpenVPN, OpenConnect, IKEv2, SSTP, Tailscale or NetBird profile").arg(endpointName);
                        return;
                    }
                    for (int hopID : hopIDs) {
                        auto hopEnt = getProfile(hopID);
                        if (hopEnt == nullptr || hopEnt->outbound == nullptr) {
                            ctx.error = QObject::tr("%1 is listed as a routing profile endpoint but a hop of it no longer exists").arg(endpointName);
                            return;
                        }
                        if (hopEnt->outbound->IsExtraCore() || isCustomFullConfig(hopEnt) || isXrayFullConfig(hopEnt)
                            || hopEnt->type == "chain") {
                            ctx.error = QObject::tr("Hops of the routing profile endpoint %1 cannot use an extra core, a full config, or be a chain").arg(endpointName);
                            return;
                        }
                        // An auxiliary endpoint is reached only through preferred_by, so there is no ingress to bridge.
                        if (usesXrayCore(hopEnt)) {
                            ctx.error = QObject::tr("Hops of the routing profile endpoint %1 cannot run on the Xray core").arg(endpointName);
                            return;
                        }
                        if (usedProfileIDs.contains(hopID)) {
                            ctx.error = QObject::tr("%1 is used as an endpoint of the routing profile and by the started profile at the same time, remove it from one of them").arg(hopEnt->outbound->DisplayTypeAndName());
                            return;
                        }
                    }
                    if (usedProfileIDs.contains(endpointID)) {
                        ctx.error = QObject::tr("%1 is listed twice in the endpoints of the routing profile").arg(endpointName);
                        return;
                    }
                    usedProfileIDs << endpointID;
                    for (int hopID : hopIDs) usedProfileIDs << hopID;
                    RoutingDeps::AuxEndpointGroup auxGroup{hopIDs, {}, endpointEnt};
                    if (routeChain->innerHopEndpointIDs.contains(endpointID)) {
                        // preferred_by needs an outbound that advertises routes; naming any other hop fails core start.
                        for (qsizetype i = 1; i < hopIDs.size(); i++) {
                            const auto hopEnt = getProfile(hopIDs[i]);
                            if (hopEnt == nullptr || !Protocols::Is(hopEnt->type, Protocols::VpnEndpoint)) continue;
                            auxGroup.innerHopIndexes << static_cast<int>(i);
                            preReqs.routing.outboundMap[hopIDs[i]] = hopTag(tags::auxEndpointPrefix, auxSuffix + static_cast<int>(i));
                        }
                    }
                    preReqs.routing.auxEndpointGroups << auxGroup;
                    preReqs.routing.outboundMap[endpointID] = hopTag(tags::auxEndpointPrefix, auxSuffix);
                    auxSuffix += static_cast<int>(hopIDs.size());
                }
                if (!routeChain->isRaw) {
                    for (const auto &rule : routeChain->Rules) {
                        if (rule->disabled || rule->type != endpointPreferredBy) continue;
                        if (const auto it = preReqs.routing.outboundMap.find(rule->outboundID); it != preReqs.routing.outboundMap.end())
                            preReqs.routing.endpointRuleTags << it->second;
                    }
                }
            }

            collectRuleSets(ctx, *routeChain);
            if (!ctx.error.isEmpty()) return;

            if (ctx.dns.enable_dns_routing) {
                auto &sites = preReqs.dns.sites;
                for (const auto &entry : routeChain->get_routed_sites()) {
                    if (sites.isEmpty() || sites.last().direct != entry.direct || sites.last().conditions != entry.conditions)
                        sites << DNSDeps::Sites{entry.direct, entry.conditions, {}};
                    parseSelectorList(entry.sites, sinkFor(sites.last().selectors));
                }
                preReqs.dns.autoDirect = routeChain->ProxiesOnlyListedSites();
            }
            for (const auto &id : groupProxyIDs(ctx.ent->gid))
            {
                if (auto pe = getProfile(id); pe != nullptr && usesXrayCore(pe)) ctx.proxyUsesXray = true;
            }

            // sing-tun keeps an excluded range out of the Tun entirely, so a rule aimed at one never fires (#1741).
            const auto carried = routeChain->get_tun_ranges();
            const auto hijacked = outermostSubnets(carried.hijacked);
            auto directIPs = routeChain->get_direct_ips();
            directIPs.removeIf([&hijacked](const QString &entry) { return entry.startsWith("ip:") && overlapsAny(hijacked, entry.mid(3)); });
            parseSelectorList(directIPs, {
                .ruleSets = &preReqs.tun.directIPSets,
                .ipCIDRs = &preReqs.tun.directIPCIDRs,
            });
            preReqs.tun.directIPCIDRs = QJsonArray::fromStringList(rangesWithout(QJsonArray2QListString(preReqs.tun.directIPCIDRs), carried.changed));

            if (!settings.disable_private_range_bypass) {
                for (const auto &saved : settings.vpn_private_ranges) {
                    if (saved.trimmed().isEmpty()) continue;
                    const auto range = routeExcludePrefix(saved);
                    if (range.isEmpty()) {
                        if (ctx.tunEnabled) MW_show_log(QObject::tr("Skipped the Tun private range \"%1\": it is not a valid IP address or CIDR.").arg(saved.trimmed()));
                        continue;
                    }
                    if (!overlapsAny(hijacked, range)) preReqs.tun.bypassedPrivateRanges << range;
                }
                // 0.0.0.0/0 and ::/0 mean everything, like no address at all, and must not pull the local network in.
                auto named = carried.changed;
                named.removeIf([](const QString &cidr) { return cidr.endsWith(QLatin1String("/0")); });
                preReqs.tun.bypassedPrivateRanges = rangesWithout(preReqs.tun.bypassedPrivateRanges, named);
                // A rule-set exclude is checked after auto_redirect's DNS hijack in every sing-tun order (#1895); a verbatim raw route cannot host the set.
                preReqs.tun.privateRangesAsRuleSet = ctx.tunEnabled && ctx.os == Linux && settings.vpn_auto_redirect &&
                    !preReqs.tun.bypassedPrivateRanges.isEmpty() && !(routeChain->isRaw && routeChain->preventModifications);
            }

            auto extraCoreEnt = resolveExtraCoreProfile(ctx.ent);
            if (extraCoreEnt == nullptr) return;
            auto outbound = extraCoreEnt->ExtraCore();
            if (outbound == nullptr)
            {
                MW_show_log("INVALID ENT TYPE, NEEDED EXTRACORE GOT NULLPTR");
                ctx.error = "failed to cast to extracore, type is: " + extraCoreEnt->type;
                return;
            }
            auto &extraCoreData = *ctx.result->extraCoreData;
            extraCoreData.path = QFileInfo(outbound->extraCorePath).canonicalFilePath();
            extraCoreData.args = outbound->extraCoreArgs;
            extraCoreData.config = outbound->extraCoreConf;
            extraCoreData.noLog = outbound->noLogs;
        }

    } // namespace gen

    bool CanBeAuxEndpoint(const std::shared_ptr<Profile>& ent)
    {
        if (ent == nullptr || ent->outbound == nullptr) return false;
        if (Protocols::Is(ent->type, Protocols::VpnEndpoint)) return true;
        if (ent->type != "chain") return false;
        // unwrapChain reverses the stored list, so hop 0 is the exit.
        const auto hopIDs = unwrapChain(ent->id);
        if (hopIDs.isEmpty()) return false;
        const auto exitEnt = getProfile(hopIDs.first());
        if (exitEnt == nullptr) return false;
        return Protocols::Is(exitEnt->type, Protocols::VpnEndpoint);
    }

    QList<int> AuxEndpointInnerHops(int endpointProfileID)
    {
        const auto ent = getProfile(endpointProfileID);
        if (ent == nullptr || ent->type != "chain" || !CanBeAuxEndpoint(ent)) return {};
        QList<int> inner;
        const auto hopIDs = unwrapChain(endpointProfileID);
        for (qsizetype i = 1; i < hopIDs.size(); i++)
        {
            const auto hopEnt = getProfile(hopIDs[i]);
            if (hopEnt == nullptr || hopEnt->outbound == nullptr) continue;
            if (Protocols::Is(hopEnt->type, Protocols::VpnEndpoint)) inner << hopIDs[i];
        }
        return inner;
    }
}
