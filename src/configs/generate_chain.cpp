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
#include <optional>
#include <string_view>

namespace Configs {
    using namespace gen;

    namespace gen {

        // Names the setting that still points at a deleted profile, so the user knows what to amend.
        QString missingHopError(const BuildContext &ctx, int id)
        {
            const auto idText = QString::number(id);
            if (ctx.ent != nullptr && ctx.ent->type == "chain")
            {
                const auto chain = ctx.ent->Chain();
                if (chain != nullptr && chain->list.contains(id))
                    return QObject::tr("Chain \"%1\" has a hop (profile id %2) that no longer exists, edit the chain to remove it").arg(ctx.ent->name, idText);
            }
            auto groupIDs = dataManager->groupsRepo->GetAllGroupIds();
            if (ctx.ent != nullptr) groupIDs.prepend(ctx.ent->gid);
            for (const int gid : groupIDs)
            {
                const auto group = dataManager->groupsRepo->GetGroup(gid);
                if (group == nullptr) continue;
                if (group->front_proxy_id == id)
                    return QObject::tr("Group \"%1\" has a front proxy that has been deleted.").arg(group->name, idText);
                if (group->landing_proxy_id == id)
                    return QObject::tr("Group \"%1\" has a landing proxy that has been deleted.").arg(group->name, idText);
            }
            return QObject::tr("A proxy in the chain can no longer be found.").arg(idText);
        }

    } // namespace gen

    namespace {

        struct resolvedHops {
            QList<std::shared_ptr<Profile>> ents;
            HopScan scan;
            QString error;
        };

        resolvedHops entIDListtoEntList(const BuildContext &ctx, const QList<int> &entIDs, bool tailIntoSing)
        {
            resolvedHops res;
            QList<HopKind> kinds;
            for (const int id : entIDs)
            {
                auto ent = id == warpProfileID ? exitProfile(&res.error) : getProfile(id);
                if (ent == nullptr)
                {
                    if (res.error.isEmpty()) res.error = missingHopError(ctx, id);
                    return res;
                }
                kinds << HopKindOf(ent);
                res.ents << ent;
            }
            res.scan = ScanHops(kinds, tailIntoSing);
            res.error = HopProblemText(res.scan.problem);
            return res;
        }

        struct hopChainOptions {
            QString prefix;
            bool includeProxy = false;
            bool link = true;
            int startSuffix = 0;
            bool warpWrap = false;
            bool auxiliary = false;
            QSet<QString> addressableTags;
            // The last hop's detour, an outbound built outside this chain.
            QString tailDetour;
            bool tailResolvesViaDns = false;
            // A custom Xray full config hop is emitted as a socks outbound into this bridge.
            std::optional<BridgeEndpoint> xrayFullConfigBridge;
            // A custom DNS object owns the entire server list.
            bool allowHopResolvers = true;
            // The outbound that carries the last hop's handshakes.
            QString handshakeTag;
        };

    } // namespace

    namespace gen {

        bool resolvesHostnamesViaDnsRules(const Profile &hop) {
            if (hop.outbound->IsEndpoint()) return true;
            const auto *socksOutbound = hop.Socks();
            return socksOutbound != nullptr && socksOutbound->version == 4 && !socksOutbound->socks4a;
        }

    } // namespace gen

    namespace {

        // The resolver a hop's ECH fetches its config list through; one ParseDnsAddress refuses, or a dhcp one, counts as unset.
        QString hopEchResolver(const Profile &hop) {
            if (!hop.outbound->HasTLS()) return {};
            const auto tls = hop.outbound->GetTLS();
            if (!tls->enabled || !tls->ech->enabled) return {};
            if (!tls->ech->config.isEmpty() || !tls->ech->config_path.isEmpty()) return {};
            const auto resolver = tls->ech->resolver.trimmed();
            DnsAddress parsed;
            if (!ParseDnsAddress(resolver, &parsed) || parsed.type == "dhcp") return {};
            return resolver;
        }

        // Look up the member's own group even when a selector or a test batch mixes groups.
        void applyGroupServerDns(const Profile &hop, QJsonObject &object, HopNeeds &needs) {
            if (hop.gid < 0 || hop.outbound->IsEndpoint() || object.contains("domain_resolver") ||
                object.contains("detour") || object.contains("handshake_detour")) return;
            const auto group = dataManager->groupsRepo->GetGroup(hop.gid);
            if (!group) return;
            QString resolver, suffix;
            {
                QMutexLocker lock(&group->mutex);
                resolver = group->server_dns;
                suffix = group->server_dns_suffix;
            }
            if (resolver.isEmpty()) return;
            auto host = toAceHost(object.value("server").toString()).toLower();
            if (host.endsWith(u'.')) host.chop(1);
            if (host.isEmpty() || !QHostAddress(host).isNull()) return;
            if (!suffix.isEmpty() && host != suffix && !host.endsWith(u'.' + suffix)) return;

            const auto tag = QStringLiteral("dns-group-%1").arg(hop.gid);
            needs.hopResolvers.insert(tag, resolver);
            auto options = directDomainResolver();
            options["server"] = tag;
            object["domain_resolver"] = options;
        }

        void collectDnsTunnelDomains(HopNeeds &needs, const Profile &hop) {
            QStringList domains;
            if (const auto *dnstt = hop.Dnstt()) domains << dnstt->domain;
            if (const auto *masterDns = hop.MasterDns()) domains << masterDns->domains;
            for (const auto &domain : domains) {
                // sing-box lower-cases the query name but matches domain_suffix entries verbatim.
                auto name = toAceHost(domain.trimmed()).toLower();
                if (name.endsWith(u'.')) name.chop(1);
                if (!name.isEmpty() && !needs.dnsTunnelDomains.contains(name)) needs.dnsTunnelDomains << name;
            }
        }

        // What DNS and route have to know about a VPN whose tag a rule names.
        void noteNamedVpn(HopNeeds &needs, const QString &tag, const Profile &hop, bool auxiliary) {
            if (!Protocols::Is(hop.type, Protocols::VpnEndpoint)) return;
            const auto *ovpn = hop.OpenVPN();
            const auto *ocon = hop.OpenConnect();
            const auto *ike = hop.IKEv2();
            const auto *sst = hop.SSTP();
            const auto *nb = hop.NetBird();
            const bool gated = !auxiliary &&
                               ((ovpn != nullptr && ovpn->only_advertised_routes) ||
                                (ocon != nullptr && ocon->only_advertised_routes) ||
                                (ike != nullptr && ike->only_advertised_routes) ||
                                (sst != nullptr && sst->only_advertised_routes));
            const QString tunnelDns = ovpn != nullptr ? ovpn->tunnel_dns
                                    : ocon != nullptr ? ocon->tunnel_dns
                                    : ike != nullptr ? ike->tunnel_dns
                                    : sst != nullptr ? sst->tunnel_dns
                                    : nb != nullptr ? nb->tunnel_dns : QString();
            if (tunnelDns != kTunnelDnsNone) needs.vpnEndpointTags.insert(tag, hop.type);
            // Only the main profile owns the remote queries; an auxiliary tunnel keeps to the names it claims.
            if (tunnelDns == kTunnelDnsStrict && (tag == tags::proxy || tag == tags::warpBypass)) needs.vpnStrictTag = tag;
            if (gated) needs.vpnGateTags << tag;
        }

        void buildSingboxChain(ChainOutput &out, const QList<std::shared_ptr<Profile>> &ents, const hopChainOptions &opts) {
            for (int idx = 0; idx < ents.size(); idx++)
            {
                auto tag = hopTag(opts.prefix, opts.startSuffix + idx);
                QString nextTag;
                if (idx < ents.size() - 1) nextTag = hopTag(opts.prefix, opts.startSuffix + idx + 1);
                if (opts.includeProxy && idx == 0) tag = tags::proxy;
                // idx 0 is the exit under the tag "proxy", so idx 1 takes "warp-bypass" for rules to name.
                if (opts.warpWrap && idx == 1) tag = tags::warpBypass;
                const auto& ent = ents[idx];
                // Only the head hop (and the exit's wrapped outbound) gets a tag rules can name.
                const bool addressableHop = idx == 0 || (opts.warpWrap && idx == 1) || opts.addressableTags.contains(tag);
                if (Protocols::Is(ent->type, Protocols::VpnEndpoint)) out.vpnHops.append({tag, ent});
                if (addressableHop) noteNamedVpn(out.needs, tag, *ent, opts.auxiliary);
                auto [object, error] = opts.xrayFullConfigBridge && ent->outbound->IsXrayFullConfig()
                                           ? BuildResult{socksBridgeOutbound(*opts.xrayFullConfigBridge), {}}
                                           : ent->outbound->Build();
                if (!error.isEmpty())
                {
                    out.error += error;
                    return;
                }
                object["tag"] = tag;
                collectDnsTunnelDomains(out.needs, *ent);
                // ECH fetches its config list through this key alone; the dns-ech server is direct and rule-free, so it also serves the realm and detour cases below.
                if (const auto echResolver = opts.allowHopResolvers ? hopEchResolver(*ent) : QString(); !echResolver.isEmpty()) {
                    const auto echTag = echResolverTag(echResolver);
                    out.needs.hopResolvers.insert(echTag, echResolver);
                    auto resolver = directDomainResolver();
                    resolver["server"] = echTag;
                    object["domain_resolver"] = resolver;
                }
                // Realm reads its STUN resolver off this key only; without it the hosts go through DNS rules.
                if (auto hy = ent->Hysteria(); hy != nullptr && hy->RealmActive() && !object.contains("domain_resolver"))
                    object["domain_resolver"] = QJsonObject{{"server", tags::dnsDirect}};
                const bool tail = nextTag.isEmpty() && !opts.tailDetour.isEmpty();
                if (!nextTag.isEmpty() && opts.link) object["detour"] = nextTag;
                if (tail) object["detour"] = opts.tailDetour;
                if (opts.warpWrap && idx == 0) object["detour"] = tags::warpBypass;
                if (nextTag.isEmpty() && !opts.handshakeTag.isEmpty()) object["handshake_detour"] = opts.handshakeTag;
                if (const auto *ts = ent->Tailscale(); ts != nullptr && object.contains("detour")) ts->DetourTraffic(object);
                if (const auto *nb = ent->NetBird(); nb != nullptr && object.contains("detour")) nb->DetourTraffic(object);
                // A detour gets the server hostname unresolved; endpoints look it up via DNS rules, which end at dns-remote over the proxy.
                const bool detourResolvesViaDns = tail ? opts.tailResolvesViaDns
                                                       : !nextTag.isEmpty() && opts.link && resolvesHostnamesViaDnsRules(*ents[idx + 1]);
                if (detourResolvesViaDns && !ent->outbound->IsEndpoint() && !object.contains("domain_resolver"))
                    object["domain_resolver"] = directDomainResolver();
                if (opts.allowHopResolvers) applyGroupServerDns(*ent, object, out.needs);
                if (ent->outbound->HasTLS()) ent->outbound->GetTLS()->ApplyEngine(object);
                if (ent->outbound->IsEndpoint())
                {
                    out.endpoints.append(object);
                } else
                {
                    out.outbounds.append(object);
                }
            }
        }

        void buildXrayChain(ChainOutput &out, const QList<std::shared_ptr<Profile>> &ents, const hopChainOptions &opts,
                            const std::optional<BridgeEndpoint> &xrayToSing) {
            for (int idx = 0; idx < ents.size(); idx++)
            {
                auto tag = hopTag(opts.prefix, opts.startSuffix + idx);
                QString nextTag;
                if (idx < ents.size() - 1 || xrayToSing.has_value()) nextTag = hopTag(opts.prefix, opts.startSuffix + idx + 1);
                if (opts.includeProxy && idx == 0) tag = tags::proxy;
                const auto& ent = ents[idx];
                auto [object, error] = ent->outbound->BuildXray();
                if (!error.isEmpty())
                {
                    out.error += error;
                    return;
                }
                object["tag"] = tag;
                // Xray removed outbound-level proxySettings; sockopt.dialerProxy is its 1:1 replacement.
                if (!nextTag.isEmpty() && (opts.link || xrayToSing.has_value())) SetXrayDialerProxy(object, nextTag);
                if (dataManager->settingsRepo->xray_use_system_ca) UseXraySystemCA(object);
                out.xrayOutbounds.append(object);
            }
            if (xrayToSing.has_value()) {
                out.xrayOutbounds.append(QJsonObject{
                    {"tag", hopTag(opts.prefix, opts.startSuffix + static_cast<int>(ents.size()))},
                    {"protocol", "socks"},
                    {"settings", QJsonObject{
                        {"address", xrayToSing->host},
                        {"port", xrayToSing->port},
                        {"user", xrayToSing->auth},
                        {"pass", xrayToSing->auth},
                    }},
                });
            }
        }

        // Sets out.ingressTag to the outbound that carries hop's handshakes; the rest is empty when another hop has it built already.
        ChainOutput buildHandshakeCarrier(const BuildContext &ctx, const std::shared_ptr<Profile> &hop, bool trial)
        {
            ChainOutput out;
            if (out.error = HandshakeProblem(hop, getProfile); !out.error.isEmpty()) return out;
            const auto carrier = getProfile(HandshakeCarrier(*hop));
            const auto hopIDs = WithGroupHops(OwnHops(carrier), dataManager->groupsRepo->GetGroup(carrier->gid));
            out.ingressTag = ctx.carriers.value(carrier->id);
            if (out.ingressTag.isEmpty() && hopIDs.size() == 1) out.ingressTag = ctx.tunnels.value({carrier->id, QString()}).first;
            if (!out.ingressTag.isEmpty()) return out;
            out = buildOutboundChain(ctx, {
                .hopIDs = hopIDs,
                .prefix = hopTag(tags::handshakePrefix, carrier->id),
                .trial = trial,
                .sideXrayInstance = true,
                .auxiliary = true,
            });
            out.carriers.insert(carrier->id, out.ingressTag);
            return out;
        }

        void joinCarrier(ChainOutput &out, const ChainOutput &carrier)
        {
            QJSONARRAY_ADD(out.outbounds, carrier.outbounds)
            QJSONARRAY_ADD(out.endpoints, carrier.endpoints)
            QJSONARRAY_ADD(out.xrayOutbounds, carrier.xrayOutbounds)
            out.bridges << carrier.bridges;
            out.vpnHops << carrier.vpnHops;
            out.tunnels.insert(carrier.tunnels);
            out.carriers.insert(carrier.carriers);
            out.needs.merge(carrier.needs);
            if (carrier.xrayFullConfig.isEmpty()) return;
            out.xrayFullConfig = carrier.xrayFullConfig;
            out.sideXrayInstance = carrier.sideXrayInstance;
        }

    } // namespace

    namespace gen {

        ChainOutput buildOutboundChain(const BuildContext &ctx, ChainBuildRequest req)
        {
            ChainOutput out;
            const auto ingressTag = req.includeProxy ? QString(tags::proxy) : hopTag(req.prefix, req.startSuffix);
            out.ingressTag = ingressTag;

            // Copies of a tunnel share its key or login and shut each other out, so paths that start with the same one share it.
            const std::pair firstHop{req.hopIDs.isEmpty() ? -1 : req.hopIDs.last(), req.tailDetour};
            const auto [sharedTag, sharedTunnel] = req.hopIDs.size() > 1 ? ctx.tunnels.value(firstHop) : FirstTunnels::mapped_type{};
            if (sharedTunnel != nullptr) {
                req.hopIDs.removeLast();
                req.tailDetour = sharedTag;
                req.tailResolvesViaDns = true;
            }

            auto [ents, scan, hopError] = entIDListtoEntList(ctx, req.hopIDs, !req.tailDetour.isEmpty());
            out.error = hopError;
            // After an earlier failure only the hops are resolved: absorbChain lets a hop error replace that failure.
            if (!out.error.isEmpty() || !ctx.error.isEmpty()) return out;

            ChainOutput carrier;
            if (!ents.isEmpty() && req.tailDetour.isEmpty() && HandshakeCarrier(*ents.last()) >= 0) {
                carrier = buildHandshakeCarrier(ctx, ents.last(), req.trial);
                if (out.error = carrier.error; !out.error.isEmpty()) return out;
            }

            const auto takePort = [&] { return req.trial ? 1 : ctx.ports.take(); };
            std::optional<BridgeEndpoint> fullConfigBridge;
            if (!ents.isEmpty() && ents.last()->outbound != nullptr && ents.last()->outbound->IsXrayFullConfig()) {
                auto custom = ents.last()->Custom();
                if (custom == nullptr) {
                    out.error = "Failed to cast to Custom for Xray full config hop";
                    return out;
                }
                auto userXrayConfig = QString2QJsonObject(custom->config);
                if (userXrayConfig.isEmpty()) {
                    out.error = "Custom Xray full config is not valid JSON";
                    return out;
                }
                UpgradeXrayConfig(userXrayConfig);
                BridgeEndpoint bridge{.port = takePort()};
                if (bridge.port <= 0) {
                    out.error = "Could not reserve a local port for the custom Xray full config bridge";
                    return out;
                }
                bridge.auth = GetRandomString(32);
                out.bridges.append({Bridge::Kind::XrayFullConfig, bridge, {}});
                fullConfigBridge = bridge;

                auto bridgeInbound = xraySocksInbound(tags::xrayFullConfigIn, bridge);
                bridgeInbound["sniffing"] = QJsonObject{
                    {"enabled", true},
                    {"destOverride", QJsonArray{"http", "tls", "quic"}},
                    {"routeOnly", false}
                };
                // The bridge takes the place of the listener other clients feed, so the config's routing applies to it
                // unchanged; it must run before the inbounds are dropped.
                const auto userInbounds = userXrayConfig.value("inbounds").toArray();
                const auto listenerAt = XrayClientListenerIndex(userInbounds);
                if (listenerAt >= 0) TakeOverXrayListener(bridgeInbound, userInbounds[listenerAt].toObject());
                if (req.sideXrayInstance) isolateXrayConfig(userXrayConfig);
                auto inbounds = userXrayConfig["inbounds"].toArray();
                if (listenerAt >= 0 && listenerAt < inbounds.size()) inbounds.removeAt(listenerAt);
                inbounds.prepend(bridgeInbound);
                userXrayConfig["inbounds"] = inbounds;
                if (dataManager->settingsRepo->xray_use_system_ca) {
                    auto outbounds = userXrayConfig["outbounds"].toArray();
                    for (qsizetype i = 0; i < outbounds.size(); ++i) {
                        if (!outbounds[i].isObject()) continue;
                        auto outbound = outbounds[i].toObject();
                        UseXraySystemCA(outbound);
                        outbounds[i] = outbound;
                    }
                    userXrayConfig["outbounds"] = outbounds;
                }

                out.xrayFullConfig = userXrayConfig;
                out.sideXrayInstance = req.sideXrayInstance;
            }

            QList<std::shared_ptr<Profile>> initialSingEnts;
            QList<std::shared_ptr<Profile>> xrayEnts;
            QList<std::shared_ptr<Profile>> tailingSingEnts;
            for (const auto& ent : ents) {
                if (ent->outbound->IsXray()) xrayEnts.append(ent);
                else {
                    if (xrayEnts.isEmpty()) initialSingEnts.append(ent);
                    else tailingSingEnts.append(ent);
                }
            }
            if (scan.singToXray) {
                const int port = takePort();
                if (port <= 0) {
                    out.error = "Could not reserve a local port for the sing-box -> Xray bridge";
                    return out;
                }
                const BridgeEndpoint singToXrayBridgeConf{port, GetRandomString(32)};
                // Xray's head hop carries the chain's ingress tag in Xray's own tag space.
                out.bridges.append({Bridge::Kind::SingToXray, singToXrayBridgeConf, ingressTag});
                auto bridgeEnt = ProfilesRepo::NewProfile("socks");
                auto socksOutbound = bridgeEnt->Socks();
                socksOutbound->username = singToXrayBridgeConf.auth;
                socksOutbound->password = singToXrayBridgeConf.auth;
                socksOutbound->server = singToXrayBridgeConf.host;
                socksOutbound->server_port = singToXrayBridgeConf.port;
                initialSingEnts << bridgeEnt;
            }
            const int tailingStartSuffix = req.startSuffix + static_cast<int>(initialSingEnts.size());
            std::optional<BridgeEndpoint> xrayToSingBridgeConf;
            if (scan.xrayToSing) {
                const int port = takePort();
                if (port <= 0) {
                    out.error = "Could not reserve a local port for the Xray -> sing-box bridge";
                    return out;
                }
                xrayToSingBridgeConf = BridgeEndpoint{port, GetRandomString(32)};
                // Back into sing-box at the tailing chain's head, or at the detour when Xray ends the chain.
                out.bridges.append({Bridge::Kind::XrayToSing, *xrayToSingBridgeConf,
                                    tailingSingEnts.isEmpty() ? req.tailDetour : hopTag(req.prefix, tailingStartSuffix)});
            }

            const bool allowHopResolvers = !customDnsObject(ctx);
            const hopChainOptions leadingOpts{
                .prefix = req.prefix,
                .includeProxy = req.includeProxy,
                .link = req.link,
                .startSuffix = req.startSuffix,
                .warpWrap = req.warpWrap,
                .auxiliary = req.auxiliary,
                .addressableTags = req.addressableTags,
                .tailDetour = xrayEnts.isEmpty() ? req.tailDetour : QString(),
                .tailResolvesViaDns = req.tailResolvesViaDns,
                .xrayFullConfigBridge = fullConfigBridge,
                .allowHopResolvers = allowHopResolvers,
                .handshakeTag = xrayEnts.isEmpty() ? carrier.ingressTag : QString(),
            };
            if (!initialSingEnts.isEmpty()) {
                buildSingboxChain(out, initialSingEnts, leadingOpts);
            }
            if (!xrayEnts.isEmpty()) {
                buildXrayChain(out, xrayEnts, leadingOpts, xrayToSingBridgeConf);
            }
            if (!tailingSingEnts.isEmpty()) {
                buildSingboxChain(out, tailingSingEnts, {
                    .prefix = req.prefix,
                    .includeProxy = false,
                    .link = req.link,
                    .startSuffix = tailingStartSuffix,
                    .warpWrap = false,
                    .tailDetour = req.tailDetour,
                    .tailResolvesViaDns = req.tailResolvesViaDns,
                    .allowHopResolvers = allowHopResolvers,
                    .handshakeTag = carrier.ingressTag,
                });
            }

            if (!ents.isEmpty()) {
                TrafficChainGroup group;
                for (const auto &ent : ents) group.profiles << generateEndpointLive(ent);
                if (sharedTunnel != nullptr) group.profiles << generateEndpointLive(sharedTunnel);
                // The tag of a shared tunnel counts the other paths too.
                if (!tailingSingEnts.isEmpty() && (tailingSingEnts.size() > 1 || !tailingSingEnts.first()->outbound->IsEndpoint())) {
                    group.watchTag = hopTag(req.prefix, tailingStartSuffix);
                } else {
                    group.watchTag = ingressTag;
                }
                if (scan.xrayToSing && out.bridges.last().target != group.watchTag) group.passesTag = out.bridges.last().target;
                out.traffic = group;
            }
            if (sharedTunnel != nullptr) {
                // A bridge rule names the tunnel then, as it does the head of a part behind Xray.
                if (scan.xrayToSing && tailingSingEnts.isEmpty()) noteNamedVpn(out.needs, sharedTag, *sharedTunnel, false);
            } else if (firstHop.first >= 0 && out.error.isEmpty() && ents.last()->outbound->IsEndpoint()) {
                out.tunnels.insert(firstHop, {out.endpoints.last().toObject()["tag"].toString(), ents.last()});
            }
            joinCarrier(out, carrier);
            return out;
        }

        void absorbChain(BuildContext &ctx, const ChainOutput &out)
        {
            if (!out.error.isEmpty()) ctx.error = out.error;
            QJSONARRAY_ADD(ctx.outbounds, out.outbounds)
            QJSONARRAY_ADD(ctx.endpoints, out.endpoints)
            QJSONARRAY_ADD(ctx.xrayOutbounds, out.xrayOutbounds)
            for (const auto &bridge : out.bridges) ctx.bridges.add(bridge);
            ctx.needs.merge(out.needs);
            ctx.tunnels.insert(out.tunnels);
            ctx.carriers.insert(out.carriers);
            for (const auto &[tag, hop] : out.vpnHops) {
                // One node per state folder: the core refuses a second endpoint on it.
                if ((hop->Tailscale() != nullptr || hop->NetBird() != nullptr) && ctx.result->vpnEndpointProfiles.values().contains(hop->id)) {
                    ctx.error = QObject::tr("%1 would run twice in this configuration, but a Tailscale or NetBird profile can only run once").arg(hop->outbound->DisplayTypeAndName());
                }
                ctx.result->vpnEndpointProfiles.insert(tag, hop->id);
            }
            if (out.xrayFullConfig.isEmpty()) return;
            if (out.sideXrayInstance) {
                ctx.result->xrayFullConfigs << QJsonObject2QString(out.xrayFullConfig, false);
                return;
            }
            ctx.result->xrayConfig = out.xrayFullConfig;
            ctx.result->isXrayNeeded = true;
        }

        void HopNeeds::merge(const HopNeeds &later)
        {
            hopResolvers.insert(later.hopResolvers);
            for (const auto &domain : later.dnsTunnelDomains) {
                if (!dnsTunnelDomains.contains(domain)) dnsTunnelDomains << domain;
            }
            vpnEndpointTags.insert(later.vpnEndpointTags);
            if (!later.vpnStrictTag.isEmpty()) vpnStrictTag = later.vpnStrictTag;
            vpnGateTags << later.vpnGateTags;
        }

    } // namespace gen
}
