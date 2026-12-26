#include "include/configs/generate.h"
#include "include/configs/generate_internal.h"
#include "include/api/RPC.h"
#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/HopPath.h"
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
#include <optional>
#include <string_view>

namespace Configs {
    using namespace gen;

    namespace {

        bool fitsUpstream(const QList<int> &hopIDs)
        {
            QList<HopKind> kinds;
            for (const int id : hopIDs) kinds << HopKindOf(getProfile(id));
            return ScanHops(kinds, true).problem == HopProblem::None;
        }

        // The path ends in the group's landing proxy or else the profile's own exit, whatever tag it got there.
        void noteExitEndpoint(BuildContext &ctx, const Group &group, const ChainOutput &out)
        {
            for (const int id : {OwnHops(ctx.ent).first(), group.landing_proxy_id})
            {
                // The same VPN can stand in the path twice, and the first place is the one nearest the exit.
                const auto hop = std::find_if(out.vpnHops.cbegin(), out.vpnHops.cend(),
                                              [id](const auto &vpnHop) { return vpnHop.second->id == id; });
                if (hop == out.vpnHops.cend()) continue;
                const auto &[tag, profile] = *hop;
                const auto *tailscale = profile->Tailscale();
                if (tailscale == nullptr)
                {
                    ctx.result->vpnExitTag = tag;
                    continue;
                }
                ctx.tailscaleDns = QJsonObject{
                    {"type", "tailscale"},
                    {"tag", tags::dnsTailscale},
                    {"endpoint", tag},
                    {"accept_default_resolvers", tailscale->globalDNS},
                };
            }
        }

        // What goes past WARP counts under the tag behind it, unless the watched tag lies behind Xray: that one carries both parts.
        void addMainTraffic(BuildContext &ctx, const TrafficChainGroup &group, bool warpWrap)
        {
            ctx.result->chainGroups.append(group);
            if (!warpWrap || group.watchTag != tags::proxy) return;
            auto bypass = group;
            bypass.watchTag = tags::warpBypass;
            bypass.profiles.removeIf([](const auto &profile) { return profile->id == warpProfileID; });
            ctx.result->chainGroups.append(bypass);
        }

        struct SelectorGroupRequest
        {
            QString groupTag;
            // A rule's selector takes its own prefix, so two selectors in one config never clash.
            QString poolPrefix = tags::poolChainPrefix;
            // Every member dials through this outbound; empty when they are dialed directly.
            QString upstreamTag;
            bool upstreamResolvesViaDns = false;
            // Off when a landing or chain hop wraps the group: connections name that hop, which cannot tell the members apart.
            bool memberTraffic = true;
            // Only WARP wraps the group: its traffic counts at WARP, so members count just what is routed to the group itself.
            bool behindWarp = false;
            // Credited with every member's traffic alongside the selector.
            QList<std::shared_ptr<Profile>> credited;
            // Set when a member's outermost hop looks hostnames up via DNS rules.
            bool *headsResolveViaDns = nullptr;
            // The group whose landing (and, with an upstream, front) already wraps the whole selector.
            int outerGid = -1;
            // The hops right before and right behind the selector.
            int hopBefore = -1, hopBehind = -1;
            // Where a rule's selector counts its members' traffic.
            TrafficChainKind trafficKind = TrafficChainKind::Main;
            int trafficProfileId = -1;
            QString trafficName;
            // A rule's selector is not the one the start tracks.
            bool recordBuild = true;
        };

        QString buildAutoSelectorGroup(BuildContext &ctx, const std::shared_ptr<Profile> &selectorEnt, const SelectorGroupRequest &req)
        {
            const auto &settings = *dataManager->settingsRepo;
            auto *live = selectorEnt->AutoSelector();
            if (live == nullptr)
            {
                ctx.error = "Ent is nullptr after cast to auto selector, data is corrupted";
                return {};
            }
            // A copy: Normalize() writes even when it changes nothing, and other threads read the live bean.
            auto normalized = *live;
            normalized.Normalize();
            const auto *selector = &normalized;
            const auto plan = selectorPlan(ctx, selectorEnt);
            if (!plan.error.isEmpty())
            {
                ctx.error = plan.error;
                return {};
            }

            const QString groupTag = req.groupTag;
            const bool viaUpstream = !req.upstreamTag.isEmpty();

            AutoSelectorBuildInfo info;
            info.groupTag = groupTag;
            info.profile = selectorEnt;
            info.upstream = viaUpstream;
            // Ahead of the checks and the chains, so that a member changed meanwhile counts as changed.
            QHash<int, QByteArray> otherHops;
            for (const int id : plan.build)
            {
                if (const auto member = dataManager->profilesRepo->GetProfile(id)) info.pathKeys.insert(id, PathKey(member, &otherHops));
            }

            // One member the core rejects fails the whole group's start, so drop it instead.
            const bool coreConnected = API::defaultClient->IsConnected();
            const auto checks = CheckProfiles(plan.build, false);
            auto dropped = checks.invalid + checks.startOnly;
            if (!checks.unanswered.isEmpty())
            {
                if (coreConnected && API::defaultClient->IsConnected())
                {
                    MW_show_log(QString("Failed to Call the Core: %1 profile(s) left out").arg(checks.unanswered.size()));
                    dropped.unite(checks.unanswered);
                }
                else
                {
                    // The start waits for the core and builds again.
                    ctx.result->membersUnchecked = true;
                }
            }
            // A member runs as if started on its own: wrapped in its own group's landing/front.
            QHash<int, std::shared_ptr<Group>> memberGroups;
            QHash<int, QList<int>> paths;
            QSet<int> carriers;
            QList<int> candidates;
            int unfitForUpstream = 0;
            const auto isNeighbour = [&req](int id) { return id == req.hopBefore || id == req.hopBehind; };
            const auto isReachable = [&](const QList<int> &hopIDs) { return !viaUpstream || fitsUpstream(hopIDs); };
            for (int id : plan.build)
            {
                const auto member = dropped.contains(id) ? nullptr : getProfile(id);
                if (member == nullptr) continue;
                if (!memberGroups.contains(member->gid))
                    memberGroups.insert(member->gid, dataManager->groupsRepo->GetGroup(member->gid));
                // Wrapping it again would put the same hop in the path twice.
                const bool outerGroup = member->gid == req.outerGid;
                auto hopIDs = WithGroupHops({id}, memberGroups.value(member->gid));
                if (hopIDs.first() != id && (outerGroup || hopIDs.first() == req.hopBehind)) hopIDs.removeFirst();
                if (hopIDs.last() != id && (outerGroup ? viaUpstream : hopIDs.last() == req.hopBefore)) hopIDs.removeLast();
                if (hopIDs.last() != id && !isNeighbour(id) && isReachable(hopIDs)) carriers << hopIDs.last();
                paths.insert(id, hopIDs);
                candidates << id;
            }
            const auto carriesOthers = [&](int id) {
                return carriers.contains(id) && paths.value(id).size() == 1 && getProfile(id)->outbound->IsEndpoint();
            };
            // Members only for want of others: a hop beside the selector would run through itself, a tunnel in front of its own group outpaces all behind it.
            const auto runsAlready = [&](int id) {
                const auto member = getProfile(id);
                if (isNeighbour(id)) return id != selector->pinnedID || member->outbound->IsEndpoint();
                const auto group = memberGroups.value(member->gid);
                return carriesOthers(id) && group != nullptr && group->front_proxy_id == id;
            };
            std::stable_partition(candidates.begin(), candidates.end(), [&](int id) { return !runsAlready(id); });

            const auto builtAt = QDateTime::currentSecsSinceEpoch();
            QJsonArray warm;
            QString pinnedTag;

            QJsonArray memberTags;
            QList<QJsonArray> tierTags(selector->Prioritized() ? selector->tiers.size() : 0);
            QList<TrafficChainGroup> memberChainGroups;
            int idx = 0;
            for (int id : std::as_const(candidates))
            {
                auto member = generateEndpointLive(getProfile(id));
                if (member == nullptr) continue;
                if (idx > 0 && runsAlready(id))
                {
                    info.carriers << id;
                    MW_show_log(QObject::tr("[Auto selector] Left out %1, because the other profiles already run through it.").arg(profileDisplayName(member)));
                    continue;
                }
                const auto hopIDs = paths.value(id);
                if (!isReachable(hopIDs))
                {
                    unfitForUpstream++;
                    continue;
                }
                if (req.headsResolveViaDns != nullptr)
                {
                    if (const auto head = getProfile(hopIDs.first()); head != nullptr && resolvesHostnamesViaDnsRules(*head))
                        *req.headsResolveViaDns = true;
                }

                ChainOutput out;
                const std::pair ownTunnel{id, req.upstreamTag};
                const auto sharedTag = carriesOthers(id) ? ctx.tunnels.value(ownTunnel).first : QString();
                if (sharedTag.isEmpty())
                {
                    out = buildOutboundChain(ctx, {
                        .hopIDs = hopIDs,
                        .prefix = hopTag(req.poolPrefix, idx),
                        .sideXrayInstance = true,
                        .tailDetour = req.upstreamTag,
                        .tailResolvesViaDns = req.upstreamResolvesViaDns,
                    });
                    absorbChain(ctx, out);
                    if (!ctx.error.isEmpty()) return {};
                    if (carriesOthers(id) && !out.endpoints.isEmpty()) ctx.tunnels.insert(ownTunnel, {out.ingressTag, member});
                }
                else
                {
                    out.ingressTag = sharedTag;
                    out.traffic = TrafficChainGroup{.watchTag = sharedTag, .profiles = {member}};
                }
                const auto &tag = out.ingressTag;
                memberTags.append(tag);
                // Members matching no tier stay unlisted: the core ranks them after the last tier.
                if (const int tier = plan.tierOf.value(member->id, -1); tier >= 0 && tier < tierTags.size()) tierTags[tier].append(tag);
                info.members.append({tag, member});
                // Connections carry the member the selector picked, never the group's own tag.
                ctx.result->outboundNames.insert(tag, profileDisplayName(member));
                if (member->id == selector->pinnedID) pinnedTag = tag;
                // A direct result does not describe a member reached through the upstream.
                if (!viaUpstream && member->HasLatencyResult() && member->latency_at > 0)
                {
                    if (const auto age = builtAt - member->latency_at;
                        age >= 0 && age <= AutoSelectorResultValiditySecs(*member))
                    {
                        warm.append(QJsonObject{
                            {"tag", tag},
                            // rtt 0 is how the core reads "known bad" rather than "never measured".
                            {"rtt", member->latency > 0 ? member->latency : 0},
                            {"age", static_cast<double>(age)},
                        });
                        info.warmed.insert(member->id);
                    }
                }
                // WARP's traffic through an Xray member reaches a shared tunnel's tag too, where nothing tells it from the tunnel's own.
                if (req.behindWarp && carriesOthers(id)) out.traffic.reset();
                if (out.traffic)
                {
                    if (req.behindWarp) out.traffic->watchTag = tag;
                    out.traffic->profiles << selectorEnt << req.credited;
                    out.traffic->kind = req.trafficKind;
                    out.traffic->profileId = req.trafficProfileId;
                    if (!req.trafficName.isEmpty()) out.traffic->name = req.trafficName;
                    memberChainGroups << *out.traffic;
                }
                idx++;
            }
            if (unfitForUpstream > 0)
                MW_show_log(QObject::tr("[Auto selector] Left out %n profile(s) that cannot be reached through the hops in front of the selector "
                                        "(Direct profiles, custom Xray configs, or too many switches between %1 and Xray).", nullptr, unfitForUpstream)
                                .arg(software_core_name));
            if (memberTags.isEmpty())
            {
                ctx.error = "Auto selector produced no usable members";
                return {};
            }

            if (req.memberTraffic) ctx.result->chainGroups << memberChainGroups;

            QJsonObject groupObject{
                {"type", "auto-selector"},
                {"tag", groupTag},
                {"outbounds", memberTags},
                {"url", selector->testURL.isEmpty() ? settings.test_latency_url : selector->testURL},
                {"interval", Int2String(selector->intervalSec) + "s"},
                {"bench_interval", Int2String(selector->BenchIntervalSec(static_cast<int>(memberTags.size()))) + "s"},
                {"watch_interval", Int2String(selector->WatchIntervalSec()) + "s"},
                {"active_size", selector->ActiveSize()},
                {"sampling", autoSelector::kSampling},
                {"tolerance", selector->toleranceMs},
                {"expected", selector->expected},
                {"dial_retries", autoSelector::kDialRetries},
                {"interrupt_exist_connections", selector->interruptOnSwitch},
            };
            if (!warm.isEmpty()) groupObject["warm"] = warm;
            if (!pinnedTag.isEmpty()) groupObject["pinned"] = pinnedTag;
            if (selector->maxRTTms > 0) groupObject["max_rtt"] = Int2String(selector->maxRTTms) + "ms";
            // Never the latency test URL: that one is fetched through the proxy, and is routinely
            // blocked directly. Omitted when unset, so the core uses the OS network state.
            const auto connectivityURL = selector->connectivityURL.isEmpty() ? settings.direct_test_url
                                                                             : selector->connectivityURL;
            if (!connectivityURL.isEmpty()) groupObject["connectivity_url"] = connectivityURL;
            if (settings.url_test_check_stall) groupObject["stall_check"] = true;
            if (viaUpstream) groupObject["upstream"] = req.upstreamTag;
            if (selector->balance)
            {
                groupObject["balance"] = true;
                groupObject["balance_mode"] = selector->balanceMode;
                groupObject["balance_interval"] = Int2String(autoSelector::kBalanceIntervalSec) + "s";
            }
            if (selector->Prioritized())
            {
                QJsonArray tiers;
                for (const auto &tags : std::as_const(tierTags)) tiers.append(tags);
                groupObject["strategy"] = "priority";
                groupObject["tiers"] = tiers;
                groupObject["failback_checks"] = autoSelector::kFailbackChecks;
                groupObject["failback_delay"] = Int2String(autoSelector::kFailbackDelaySec) + "s";
            }
            if (selector->passive)
                groupObject["passive"] = QJsonObject{{"enabled", true}, {"site_memory", Int2String(autoSelector::kSiteMemoryMins) + "m"}};
            ctx.outbounds.append(groupObject);
            if (req.recordBuild) ctx.result->autoSelectors.append(info);
            return groupTag;
        }

        // The hops above the selector are built once and every member detours into them; the hops below detour into the group.
        // A selector started on its own is a chain of one, wrapped only by its group's front and landing.
        void buildChainAroundSelector(BuildContext &ctx, const Group &group, const std::shared_ptr<Profile> &selectorEnt, bool warpWrap)
        {
            if (ctx.error = GroupProxyProblem(group, getProfile); !ctx.error.isEmpty()) return;
            const bool standalone = ctx.ent == selectorEnt;
            const auto list = standalone ? QList<int>{selectorEnt->id} : ctx.ent->Chain()->list;
            const auto at = list.indexOf(selectorEnt->id);
            QList<int> exitIDs;
            if (warpWrap) exitIDs << warpProfileID;
            if (group.landing_proxy_id >= 0 && !list.endsWith(group.landing_proxy_id)) exitIDs << group.landing_proxy_id;
            for (auto i = list.size() - 1; i > at; --i) exitIDs << list[i];
            QList<int> upstreamIDs;
            for (auto i = at - 1; i >= 0; --i) upstreamIDs << list[i];
            const auto ownUpstreamIDs = upstreamIDs;
            // Members of this group alone keep the front in their own wrap, which is how their tests reach them.
            const bool membersCarryFront = group.front_proxy_id >= 0 && upstreamIDs.isEmpty() && SelectorDrawsOnlyFrom(selectorEnt, group.id);
            if (group.front_proxy_id >= 0 && !membersCarryFront && !upstreamIDs.endsWith(group.front_proxy_id)) upstreamIDs << group.front_proxy_id;

            for (const int id : exitIDs + upstreamIDs) {
                if (id == warpProfileID) continue;
                const auto hop = getProfile(id);
                if (hop == nullptr) {
                    ctx.error = missingHopError(ctx, id);
                    return;
                }
                if (hop->type == "autoselector") {
                    ctx.error = QObject::tr("A chain can hold only one auto selector");
                    return;
                }
                if ((hop->outbound != nullptr && hop->outbound->IsExtraCore()) || isCustomFullConfig(hop) || isXrayFullConfig(hop)) {
                    ctx.error = standalone ? QObject::tr("An auto selector's group cannot use an Extra Core profile or a custom config as its front or landing proxy")
                                           : QObject::tr("Extra Core profiles and custom configs cannot share a chain with an auto selector");
                    return;
                }
            }
            if (ctx.error = GroupHopsProblem(profileDisplayName(ctx.ent), ownUpstreamIDs, upstreamIDs, group, getProfile); !ctx.error.isEmpty()) return;

            QList<std::shared_ptr<Profile>> credited;
            if (!standalone) credited << ctx.ent;
            QString upstreamTag;
            bool upstreamResolvesViaDns = false;
            if (!upstreamIDs.isEmpty()) {
                const auto upstreamChain = buildOutboundChain(ctx, {.hopIDs = upstreamIDs, .prefix = tags::selectorUpstreamPrefix});
                absorbChain(ctx, upstreamChain);
                upstreamTag = upstreamChain.ingressTag;
                if (!ctx.error.isEmpty()) return;
                // No connection names the upstream as its outbound, so its bytes go to whatever carried them.
                if (upstreamChain.traffic) credited << upstreamChain.traffic->profiles;
                const auto nearest = getProfile(upstreamIDs.first());
                upstreamResolvesViaDns = nearest != nullptr && resolvesHostnamesViaDnsRules(*nearest);
                // For the same reason other paths can share a tunnel that is the whole upstream.
                if (upstreamIDs.size() == 1 && !upstreamChain.endpoints.isEmpty()) ctx.tunnels.insert({upstreamIDs.first(), {}}, {upstreamTag, nearest});
            }

            const bool onlyWarp = exitIDs == QList<int>{warpProfileID};
            const QString groupTag = exitIDs.isEmpty() ? tags::proxy : onlyWarp ? tags::warpBypass : tags::chainSelector;
            bool headsResolveViaDns = false;
            buildAutoSelectorGroup(ctx, selectorEnt, {
                .groupTag = groupTag,
                .upstreamTag = upstreamTag,
                .upstreamResolvesViaDns = upstreamResolvesViaDns,
                .memberTraffic = exitIDs.isEmpty() || onlyWarp,
                .behindWarp = onlyWarp,
                .credited = credited,
                .headsResolveViaDns = &headsResolveViaDns,
                .outerGid = group.id,
                .hopBefore = upstreamIDs.value(0, -1),
                .hopBehind = exitIDs.value(exitIDs.size() - 1, -1),
            });
            if (!ctx.error.isEmpty() || exitIDs.isEmpty()) return;

            auto exitChain = buildOutboundChain(ctx, {
                .hopIDs = exitIDs,
                .prefix = tags::mainChainPrefix,
                .includeProxy = true,
                .warpWrap = warpWrap,
                .tailDetour = groupTag,
                .tailResolvesViaDns = headsResolveViaDns,
            });
            absorbChain(ctx, exitChain);
            if (!ctx.error.isEmpty()) return;
            noteExitEndpoint(ctx, group, exitChain);
            if (exitChain.traffic) {
                exitChain.traffic->profiles << selectorEnt << credited;
                if (const auto front = membersCarryFront ? getProfile(group.front_proxy_id) : nullptr; front != nullptr)
                    exitChain.traffic->profiles << generateEndpointLive(front);
                addMainTraffic(ctx, *exitChain.traffic, warpWrap && !onlyWarp);
            }
        }

    } // namespace

    namespace gen {

        void buildOutboundsSection(BuildContext &ctx) {
            auto group = dataManager->groupsRepo->GetGroup(ctx.ent->gid);
            if (group == nullptr)
            {
                ctx.error = "No group found for ent, data is corrupted";
                return;
            }
            const bool warpWrap = exitWrapperOn();
            if (const auto selectorHop = RunningSelectorOf(ctx.ent, getProfile); selectorHop != nullptr)
            {
                buildChainAroundSelector(ctx, *group, selectorHop, warpWrap);
                if (!ctx.error.isEmpty()) return;
            }
            else
            {
                const auto ownHops = OwnHops(ctx.ent);
                if (ownHops.isEmpty()) {
                    ctx.error = QObject::tr("The chain has no hops");
                    return;
                }
                if (ctx.error = GroupPathProblem(ctx.ent, getProfile); !ctx.error.isEmpty()) return;
                auto entIDs = WithGroupHops(ownHops, group);
                if (warpWrap) entIDs.prepend(warpProfileID);
                auto out = buildOutboundChain(ctx, {
                    .hopIDs = entIDs,
                    .prefix = tags::mainChainPrefix,
                    .includeProxy = true,
                    .warpWrap = warpWrap,
                });
                absorbChain(ctx, out);
                noteExitEndpoint(ctx, *group, out);

                if (out.traffic) {
                    if (ctx.ent->type == "chain") out.traffic->profiles.append(ctx.ent);
                    addMainTraffic(ctx, *out.traffic, warpWrap);
                }
            }
            ctx.result->outboundNames.insert(warpWrap ? tags::warpBypass : tags::proxy, profileDisplayName(ctx.ent));
            if (warpWrap) ctx.result->outboundNames.insert(tags::proxy, ExitName(activeExit()));

            int routeSuffix = 0;
            for (const auto& routeGroup : ctx.prerequisites.routing.routeOutboundGroups) {
                // A rule on a selector builds that selector's group, as a start would.
                if (routeGroup.profile != nullptr && routeGroup.profile->type == "autoselector") {
                    const auto &selectorEnt = routeGroup.profile;
                    const auto prefix = hopTag(tags::routeChainPrefix, routeSuffix);
                    const auto selectorTag = buildAutoSelectorGroup(ctx, selectorEnt, {
                        .groupTag = prefix,
                        .poolPrefix = prefix,
                        .outerGid = selectorEnt->gid,
                        .trafficKind = TrafficChainKind::Route,
                        .trafficProfileId = selectorEnt->id,
                        .trafficName = profileDisplayName(selectorEnt),
                        .recordBuild = false,
                    });
                    if (!ctx.error.isEmpty()) {
                        ctx.error = QObject::tr("The auto selector \"%1\" that a routing rule uses cannot start. %2").arg(profileDisplayName(selectorEnt), ctx.error);
                        return;
                    }
                    if (selectorTag.isEmpty()) return;
                    ctx.result->outboundNames.insert(selectorTag, profileDisplayName(selectorEnt));
                    routeSuffix += 1;
                    continue;
                }
                auto out = buildOutboundChain(ctx, {
                    .hopIDs = routeGroup.hopIDs,
                    .prefix = tags::routeChainPrefix,
                    .link = routeGroup.hopIDs.size() > 1,
                    .startSuffix = routeSuffix,
                    .sideXrayInstance = true,
                });
                absorbChain(ctx, out);
                if (!ctx.error.isEmpty()) return;
                const auto &tag = out.ingressTag;
                if (routeGroup.chainWrapper != nullptr && out.traffic) {
                    out.traffic->profiles.append(routeGroup.chainWrapper);
                }
                const auto named = routeGroup.profile;
                if (named != nullptr) ctx.result->outboundNames.insert(tag, profileDisplayName(named));
                if (named != nullptr && out.traffic) {
                    auto &chainGroup = *out.traffic;
                    chainGroup.kind = TrafficChainKind::Route;
                    chainGroup.profileId = named->id;
                    chainGroup.name = profileDisplayName(named);
                }
                if (out.traffic) ctx.result->chainGroups.append(*out.traffic);
                routeSuffix += static_cast<int>(routeGroup.hopIDs.size());
            }

            // preferred_by resolves an endpoint out of the endpoint manager, so nothing detours into these.
            if (ctx.policy.fullRouting) {
                int auxSuffix = 0;
                for (const auto &group : ctx.prerequisites.routing.auxEndpointGroups) {
                    QList<QString> innerTags;
                    for (const int idx : group.innerHopIndexes) {
                        innerTags << hopTag(tags::auxEndpointPrefix, auxSuffix + idx);
                        if (const auto hop = getProfile(group.hopIDs[idx]); hop != nullptr)
                            ctx.result->outboundNames.insert(innerTags.last(), profileDisplayName(hop));
                    }
                    auto out = buildOutboundChain(ctx, {
                        .hopIDs = group.hopIDs,
                        .prefix = tags::auxEndpointPrefix,
                        .includeProxy = false,
                        .link = group.hopIDs.size() > 1,
                        .startSuffix = auxSuffix,
                        .auxiliary = true,
                        .addressableTags = QSet<QString>(innerTags.cbegin(), innerTags.cend()),
                    });
                    absorbChain(ctx, out);
                    if (!ctx.error.isEmpty()) return;
                    const auto &tag = out.ingressTag;
                    if (group.endpoint != nullptr) ctx.result->outboundNames.insert(tag, profileDisplayName(group.endpoint));
                    if (group.endpoint != nullptr && out.traffic) {
                        auto &chainGroup = *out.traffic;
                        chainGroup.kind = TrafficChainKind::Aux;
                        chainGroup.profileId = group.endpoint->id;
                        chainGroup.name = profileDisplayName(group.endpoint);
                    }
                    if (out.traffic) ctx.result->chainGroups.append(*out.traffic);
                    ctx.vpnAuxTags << tag;
                    ctx.vpnAuxTags << innerTags;
                    auxSuffix += static_cast<int>(group.hopIDs.size());
                }
                // The rules list decides which tunnel wins a route or name two of them claim, so DNS must follow it too.
                QList<QString> ordered;
                for (const auto &tag : ctx.prerequisites.routing.endpointRuleTags) {
                    if (ctx.vpnAuxTags.contains(tag) && !ordered.contains(tag)) ordered << tag;
                }
                for (const auto &tag : std::as_const(ctx.vpnAuxTags)) {
                    if (!ordered.contains(tag)) ordered << tag;
                }
                ctx.vpnAuxTags = ordered;
            }

            QJsonArray inboundArr;
            if (ctx.result->coreConfig.contains("inbounds")) {
                inboundArr = ctx.result->coreConfig["inbounds"].toArray();
            }
            for (const auto &inbound : ctx.bridges.singInbounds(BridgeTagScheme::ByIngress)) inboundArr.append(inbound);
            ctx.result->coreConfig["inbounds"] = inboundArr;

            ctx.outbounds.append(QJsonObject{
            {"type", "direct"},
            {"tag", tags::direct}
            });

            if (ctx.l3Bridge) {
                // The Linux kill switch recognises the bridge tun by this name prefix.
                ctx.outbounds.append(QJsonObject{
                {"type", "bridge"},
                {"tag", tags::l3Direct},
                {"bridge_name", "throne-br"}
                });
            }

            ctx.result->coreConfig["endpoints"] = ctx.endpoints;
            ctx.result->coreConfig["outbounds"] = ctx.outbounds;
        }

    } // namespace gen
}
