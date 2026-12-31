#include "include/configs/HopPath.h"

#include "include/configs/EndpointOverride.h"
#include "include/configs/common/Protocols.h"
#include "include/configs/common/transport.h"
#include "include/configs/common/xrayStreamSetting.h"
#include "include/configs/outbounds/chain.h"
#include "include/configs/outbounds/custom.h"
#include "include/configs/outbounds/dnstt.h"
#include "include/configs/outbounds/mieru.h"
#include "include/configs/outbounds/naive.h"
#include "include/configs/outbounds/openvpn.h"
#include "include/configs/outbounds/socks.h"
#include "include/configs/outbounds/trusttunnel.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/Group.h"
#include "include/database/entities/Profile.h"
#include "include/engine/EngineTr.h"
#include "include/global/Configs.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QHash>

#include <algorithm>

namespace Configs
{
    namespace
    {
        QList<HopKind> hopPathKinds(const QList<int> &hopIDs, const ProfileGetter &getProfile)
        {
            QList<HopKind> kinds;
            for (const int id : hopIDs) kinds << HopKindOf(getProfile(id));
            return kinds;
        }

        QList<HopKind> hopPathInGroup(QList<HopKind> exitFirst, const Group &group, const ProfileGetter &getProfile)
        {
            if (group.landing_proxy_id >= 0) exitFirst.prepend(HopKindOf(getProfile(group.landing_proxy_id)));
            if (group.front_proxy_id >= 0) exitFirst.append(HopKindOf(getProfile(group.front_proxy_id)));
            return exitFirst;
        }

        bool hopPathEndsOutside(HopKind kind)
        {
            return kind == HopKind::ExtraCore || kind == HopKind::XrayFullConfig;
        }

        // path: fine without the group's proxies. A usable landing proxy is none of these kinds, so only the front proxy can stand behind one.
        QString hopPathGroupClash(const QString &name, const QList<HopKind> &path, const Group &group, HopProblem problem)
        {
            if (std::any_of(path.cbegin(), path.cend() - 1, [](HopKind kind) { return hopPathEndsOutside(kind) || kind == HopKind::Direct; }))
                return QObject::tr("\"%1\" can only be dialed directly, so it cannot run behind the front proxy of its group \"%2\".").arg(name, group.name);
            return QObject::tr("\"%1\" does not work with the front or landing proxy of its group \"%2\". %3").arg(name, group.name, HopProblemText(problem));
        }

        // No extra core starts for a routing rule.
        QString hopPathRuleFrontProblem(const Group &group)
        {
            return QObject::tr("Group \"%1\" has a front or landing proxy that uses an extra core or is a full config, so its profiles cannot be routing rule outbounds").arg(group.name);
        }

        // own: what the rule sends traffic to, path: the same with the group's proxies.
        QString hopPathRouteGroupProblem(const QString &name, const QList<HopKind> &own, const QList<HopKind> &path, const Group &group, const ProfileGetter &getProfile)
        {
            if (group.landing_proxy_id < 0 && group.front_proxy_id < 0) return {};
            if (own.contains(HopKind::XrayFullConfig))
                return QCoreApplication::translate("Validation", "An Xray full config used in a routing rule cannot have a group front or landing proxy.");
            if (auto problem = GroupProxyProblem(group, getProfile); !problem.isEmpty()) return problem;
            if (hopPathEndsOutside(path.last())) return hopPathRuleFrontProblem(group);
            const auto problem = ScanHops(path).problem;
            return problem == HopProblem::None ? QString() : hopPathGroupClash(name, path, group, problem);
        }

        bool hopPathCarriesUdp(const Profile &hop)
        {
            static const QSet<QString> tcpOnly = {"masterdns", "shadowtls", "ssh"};
            if (const auto *naive = hop.Naive(); naive != nullptr) return naive->uot;
            if (const auto *dnstt = hop.Dnstt(); dnstt != nullptr)
            {
                if (dnstt->backend == QLatin1String("socks")) return dnstt->socks_udp_over_tcp;
                return dnstt->backend == QLatin1String("shadowsocks") && dnstt->ss_udp_over_tcp;
            }
            return !tcpOnly.contains(hop.type);
        }

        // The hops that carry hop's handshakes, and those that carry theirs; stops at a hop that comes twice, which *looped then tells.
        QList<int> hopPathHandshakeHops(std::shared_ptr<Profile> hop, const ProfileGetter &getProfile, bool *looped = nullptr)
        {
            QList<int> hops;
            QSet<int> seen;
            while (hop != nullptr)
            {
                seen.insert(hop->id);
                const int id = HandshakeCarrier(*hop);
                const auto carrier = id < 0 ? nullptr : getProfile(id);
                if (carrier == nullptr) break;
                const auto path = WithGroupHops(OwnHops(carrier), dataManager->groupsRepo->GetGroup(carrier->gid));
                if (path.isEmpty()) break;
                if (std::any_of(path.cbegin(), path.cend(), [&seen](int id) { return seen.contains(id); }))
                {
                    if (looped != nullptr) *looped = true;
                    break;
                }
                hops << path;
                hop = getProfile(path.last());
            }
            return hops;
        }

        // Without the name.
        QByteArray hopPathOwnSettings(const std::shared_ptr<Profile> &hop)
        {
            const auto kind = HopKindOf(hop);
            // An auto selector's settings hold the state of its run.
            if (kind == HopKind::Missing || kind == HopKind::AutoSelector) return {};
            auto settings = hop->outbound->ExportToJson();
            settings.remove(settings.contains("tag") ? "tag" : "name");
            return QJsonObject2QString(QJsonObject{{"endpoint", hop->endpoint.ToJson()}, {"outbound", settings}}, true).toUtf8();
        }

        QByteArray hopPathSettings(const std::shared_ptr<Profile> &hop)
        {
            auto settings = hopPathOwnSettings(hop);
            if (hop == nullptr || HandshakeCarrier(*hop) < 0) return settings;
            const auto getProfile = [](int id) { return dataManager->profilesRepo->GetProfile(id); };
            settings += "handshake";
            for (const int id : hopPathHandshakeHops(hop, getProfile)) settings += hopPathOwnSettings(getProfile(id));
            return settings;
        }
    } // namespace

    HopKind HopKindOf(const std::shared_ptr<Profile> &profile)
    {
        if (profile == nullptr || profile->outbound == nullptr) return HopKind::Missing;
        if (profile->type == "chain") return HopKind::Chain;
        if (profile->type == "autoselector") return HopKind::AutoSelector;
        if (profile->type == "direct") return HopKind::Direct;
        if (profile->outbound->IsExtraCore()) return HopKind::ExtraCore;
        if (profile->outbound->IsXrayFullConfig()) return HopKind::XrayFullConfig;
        if (profile->outbound->IsXray()) return HopKind::Xray;
        const auto *custom = profile->Custom();
        if (custom != nullptr && custom->IsDirect()) return HopKind::Direct;
        return custom != nullptr && custom->type == Custom::CustomFullConfig ? HopKind::SingBoxFullConfig : HopKind::SingBox;
    }

    HopScan ScanHops(const QList<HopKind> &exitFirst, bool tailIntoSing)
    {
        HopScan scan;
        int extraCores = 0, fullConfigs = 0, xrayHops = 0, switches = 0;
        bool singBoxFullConfig = false, inXray = false;
        for (const auto kind : exitFirst)
        {
            const bool xray = kind == HopKind::Xray;
            if (xray != inXray)
            {
                (xray ? scan.singToXray : scan.xrayToSing) = true;
                switches++;
            }
            inXray = xray;
            if (xray) xrayHops++;
            if (kind == HopKind::ExtraCore) extraCores++;
            if (kind == HopKind::XrayFullConfig) fullConfigs++;
            if (kind == HopKind::SingBoxFullConfig) singBoxFullConfig = true;
            if (scan.problem != HopProblem::None) continue;
            if (kind == HopKind::Missing) scan.problem = HopProblem::Missing;
            if (kind == HopKind::Chain) scan.problem = HopProblem::Chain;
            if (kind == HopKind::AutoSelector) scan.problem = HopProblem::AutoSelector;
        }
        if (tailIntoSing && inXray)
        {
            scan.xrayToSing = true;
            switches++;
        }
        if (scan.problem != HopProblem::None) return scan;

        // Two of them are reached through a local socks port, and the core refuses a direct outbound that dials through another one.
        const auto notFinal = [&](HopKind kind) {
            const auto at = exitFirst.indexOf(kind);
            return at >= 0 && (tailIntoSing || at < exitFirst.size() - 1);
        };
        if (singBoxFullConfig) scan.problem = HopProblem::SingBoxFullConfig;
        else if (extraCores > 1) scan.problem = HopProblem::TwoExtraCores;
        else if (fullConfigs > 1) scan.problem = HopProblem::TwoXrayFullConfigs;
        else if (extraCores > 0 && fullConfigs > 0) scan.problem = HopProblem::ExtraCoreWithXrayFullConfig;
        else if (fullConfigs > 0 && xrayHops > 0) scan.problem = HopProblem::XrayFullConfigWithXray;
        else if (notFinal(HopKind::ExtraCore)) scan.problem = HopProblem::ExtraCoreNotFinal;
        else if (notFinal(HopKind::XrayFullConfig)) scan.problem = HopProblem::XrayFullConfigNotFinal;
        else if (switches > 2) scan.problem = HopProblem::TooManySwitches;
        else if (notFinal(HopKind::Direct)) scan.problem = HopProblem::DirectNotFinal;
        return scan;
    }

    QString HopProblemText(HopProblem problem)
    {
        switch (problem)
        {
            case HopProblem::None: return {};
            case HopProblem::Missing: return QObject::tr("A proxy in the chain can no longer be found.");
            case HopProblem::Chain: return EditChainTr::tr("A chain cannot be a hop of another chain.");
            case HopProblem::AutoSelector: return EditChainTr::tr("An auto selector cannot be used as a hop; it is not a fixed server.");
            case HopProblem::SingBoxFullConfig: return EditChainTr::tr("A custom %1 config cannot be a hop; only custom outbounds can.").arg(software_core_name);
            case HopProblem::TwoExtraCores: return EditChainTr::tr("Only one Extra Core profile can be in a chain.");
            case HopProblem::TwoXrayFullConfigs: return EditChainTr::tr("Only one custom Xray config can be in a chain.");
            case HopProblem::ExtraCoreWithXrayFullConfig: return EditChainTr::tr("An Extra Core profile and a custom Xray config cannot be in the same chain.");
            case HopProblem::XrayFullConfigWithXray: return EditChainTr::tr("A custom Xray config cannot share a chain with other Xray profiles.");
            case HopProblem::ExtraCoreNotFinal: return EditChainTr::tr("An Extra Core profile can only be the final hop; move it to the top of the list.");
            case HopProblem::XrayFullConfigNotFinal: return EditChainTr::tr("A custom Xray config can only be the final hop; move it to the top of the list.");
            case HopProblem::TooManySwitches:
                return EditChainTr::tr("The chain switches between %1 and Xray too often; keep the Xray hops together, between %1 hops.").arg(software_core_name);
            case HopProblem::DirectNotFinal: return EditChainTr::tr("A Direct profile can only be the final hop; move it to the top of the list.");
        }
        return {};
    }

    bool CanBeGroupProxy(HopKind kind, HopRole role)
    {
        const auto path = role == HopRole::Front ? QList<HopKind>{HopKind::SingBox, kind} : QList<HopKind>{kind, HopKind::SingBox};
        return ScanHops(path).problem == HopProblem::None;
    }

    QSet<int> UnusableGroupProxies(HopRole role)
    {
        auto &repo = *dataManager->profilesRepo;
        QList<int> unusable;
        if (!CanBeGroupProxy(HopKind::Chain, role)) unusable << repo.GetProfileIdsByType("chain");
        if (!CanBeGroupProxy(HopKind::AutoSelector, role)) unusable << repo.GetProfileIdsByType("autoselector");
        if (!CanBeGroupProxy(HopKind::ExtraCore, role)) unusable << repo.GetProfileIdsByType("extracore");
        if (!CanBeGroupProxy(HopKind::Direct, role)) unusable << repo.GetProfileIdsByType("direct");
        for (const auto &profile : repo.GetProfileBatch(repo.GetProfileIdsByType("custom")))
            if (!CanBeGroupProxy(HopKindOf(profile), role)) unusable << profile->id;
        return {unusable.cbegin(), unusable.cend()};
    }

    QList<int> OwnHops(const std::shared_ptr<Profile> &ent)
    {
        if (ent == nullptr) return {};
        if (ent->type != "chain") return {ent->id};
        const auto *chain = ent->Chain();
        if (chain == nullptr) return {};
        return {chain->list.crbegin(), chain->list.crend()};
    }

    QList<int> WithGroupHops(QList<int> exitFirst, const std::shared_ptr<Group> &group)
    {
        if (group == nullptr) return exitFirst;
        // A group can hold its own proxies, and one next to itself would run through itself.
        if (group->landing_proxy_id >= 0 && !exitFirst.startsWith(group->landing_proxy_id)) exitFirst.prepend(group->landing_proxy_id);
        if (group->front_proxy_id >= 0 && !exitFirst.endsWith(group->front_proxy_id)) exitFirst.append(group->front_proxy_id);
        return exitFirst;
    }

    QByteArray PathKey(const std::shared_ptr<Profile> &ent, QHash<int, QByteArray> *otherHops)
    {
        QHash<int, QByteArray> local;
        auto &others = otherHops != nullptr ? *otherHops : local;
        QCryptographicHash key(QCryptographicHash::Sha256);
        for (const int id : WithGroupHops(OwnHops(ent), dataManager->groupsRepo->GetGroup(ent->gid)))
        {
            if (id != ent->id && !others.contains(id)) others.insert(id, hopPathSettings(dataManager->profilesRepo->GetProfile(id)));
            key.addData(id == ent->id ? hopPathSettings(ent) : others.value(id));
        }
        return key.result();
    }

    QString GroupProxyProblem(const Group &group, const ProfileGetter &getProfile)
    {
        for (const auto role : {HopRole::Landing, HopRole::Front})
        {
            const bool front = role == HopRole::Front;
            const int id = front ? group.front_proxy_id : group.landing_proxy_id;
            if (id < 0) continue;
            const auto proxy = getProfile(id);
            const auto kind = HopKindOf(proxy);
            if (kind == HopKind::Missing)
                return (front ? QObject::tr("Group \"%1\" has a front proxy that has been deleted.")
                              : QObject::tr("Group \"%1\" has a landing proxy that has been deleted.")).arg(group.name);
            if (!CanBeGroupProxy(kind, role))
                return (front ? QObject::tr("Group \"%1\" cannot use \"%2\" as its front proxy; pick another one in the group's settings.")
                              : QObject::tr("Group \"%1\" cannot use \"%2\" as its landing proxy; pick another one in the group's settings."))
                    .arg(group.name, proxy->outbound->DisplayName());
        }
        return {};
    }

    QString GroupPathProblem(const std::shared_ptr<Profile> &ent, const ProfileGetter &getProfile)
    {
        const auto group = dataManager->groupsRepo->GetGroup(ent->gid);
        if (group == nullptr) return {};
        if (auto problem = GroupProxyProblem(*group, getProfile); !problem.isEmpty()) return problem;
        return GroupHopsProblem(ent->outbound->DisplayName(), OwnHops(ent), WithGroupHops(OwnHops(ent), group), *group, getProfile);
    }

    QString GroupHopsProblem(const QString &name, const QList<int> &own, const QList<int> &inGroup, const Group &group, const ProfileGetter &getProfile)
    {
        if (own.isEmpty() || ScanHops(hopPathKinds(own, getProfile)).problem != HopProblem::None) return {};
        const auto path = hopPathKinds(inGroup, getProfile);
        const auto problem = ScanHops(path).problem;
        return problem == HopProblem::None ? QString() : hopPathGroupClash(name, path, group, problem);
    }

    int HandshakeCarrier(const Profile &profile)
    {
        const auto *masque = profile.Masque();
        // HTTP/2 runs over TCP, which cannot move to another path.
        const bool movable = profile.Wireguard() != nullptr || (masque != nullptr && masque->http_version != 2);
        return movable ? profile.handshake_via : -1;
    }

    QString HandshakeProblem(const std::shared_ptr<Profile> &hop, const ProfileGetter &getProfile)
    {
        const int id = HandshakeCarrier(*hop);
        if (id < 0) return {};
        const auto name = hop->outbound->DisplayName();
        const auto carrier = getProfile(id);
        const auto kind = HopKindOf(carrier);
        if (kind == HopKind::Missing)
            return QCoreApplication::translate("Validation", "The profile that carries the handshake of \"%1\" has been deleted; pick another one.").arg(name);
        bool looped = false;
        hopPathHandshakeHops(hop, getProfile, &looped);
        if (looped)
            return QCoreApplication::translate("Validation", "\"%1\" cannot carry the handshake of \"%2\", because it runs through that profile itself.").arg(carrier->outbound->DisplayName(), name);
        if (kind == HopKind::Direct || kind == HopKind::AutoSelector || !RouteOutboundProblem(carrier, getProfile).text.isEmpty())
            return QCoreApplication::translate("Validation", "\"%1\" cannot carry the handshake of \"%2\"; pick another profile.").arg(carrier->outbound->DisplayName(), name);
        const auto path = WithGroupHops(OwnHops(carrier), dataManager->groupsRepo->GetGroup(carrier->gid));
        if (const auto exit = getProfile(path.first()); exit != nullptr && !hopPathCarriesUdp(*exit))
            return QCoreApplication::translate("Validation", "\"%1\" cannot carry the handshake of \"%2\", because it does not support UDP.").arg(carrier->outbound->DisplayName(), name);
        return HandshakeProblem(getProfile(path.last()), getProfile);
    }

    RouteOutboundIssue RouteOutboundProblem(const std::shared_ptr<Profile> &ent, const ProfileGetter &getProfile)
    {
        const auto kind = HopKindOf(ent);
        if (kind == HopKind::Missing)
            return {QCoreApplication::translate("Validation", "The outbound profile no longer exists; pick another one.")};
        const auto name = ent->outbound->DisplayName();
        if (kind == HopKind::ExtraCore || kind == HopKind::SingBoxFullConfig)
            return {QCoreApplication::translate("Validation", "Routing rules cannot use \"%1\": extra core profiles and full configs are not supported. Pick another outbound.").arg(name)};
        const auto group = dataManager->groupsRepo->GetGroup(ent->gid);
        if (kind == HopKind::AutoSelector)
        {
            // Its members bring their own paths, so only the proxies that go around all of them count.
            if (group == nullptr) return {};
            auto text = GroupProxyProblem(*group, getProfile);
            if (text.isEmpty() && group->front_proxy_id >= 0 && hopPathEndsOutside(HopKindOf(getProfile(group->front_proxy_id))))
                text = hopPathRuleFrontProblem(*group);
            return {text, !text.isEmpty()};
        }

        const auto own = hopPathKinds(OwnHops(ent), getProfile);
        if (kind == HopKind::Chain)
        {
            if (own.isEmpty())
                return {QCoreApplication::translate("Validation", "The chain \"%1\" has no hops; pick another outbound.").arg(name)};
            if (own.contains(HopKind::AutoSelector))
                return {QCoreApplication::translate("Validation", "Routing rules cannot use the chain \"%1\": it holds an auto selector, so it can only be started. Pick another outbound.").arg(name)};
            if (!std::all_of(own.cbegin(), own.cend(), [](HopKind hop) { return hop == HopKind::SingBox || hop == HopKind::Direct || hop == HopKind::Xray; }))
                return {QCoreApplication::translate("Validation", "Routing rules cannot use the chain \"%1\": a hop of it is missing, another chain, an extra core profile or a full config. Pick another outbound.").arg(name)};
            if (const auto problem = ScanHops(own).problem; problem != HopProblem::None)
                return {QCoreApplication::translate("Validation", "Routing rules cannot use the chain \"%1\". %2").arg(name, HopProblemText(problem))};
        }

        // Built inside its own group's landing and front, as when it is started on its own.
        if (group == nullptr) return {};
        const auto text = hopPathRouteGroupProblem(name, own, hopPathKinds(WithGroupHops(OwnHops(ent), group), getProfile), *group, getProfile);
        return {text, !text.isEmpty()};
    }

    QSet<int> UnroutableProfiles()
    {
        auto &repo = *dataManager->profilesRepo;
        QHash<int, std::shared_ptr<Profile>> loaded;
        const auto load = [&](const QList<int> &ids) {
            for (const auto &profile : repo.GetProfileBatch(ids)) loaded.insert(profile->id, profile);
        };
        const auto getLoaded = [&loaded](int id) { return loaded.value(id); };

        QList<std::shared_ptr<Group>> groups;
        QList<int> hopIDs;
        for (const int gid : dataManager->groupsRepo->GetAllGroupIds())
        {
            const auto group = dataManager->groupsRepo->GetGroup(gid);
            const auto proxies = WithGroupHops({}, group);
            if (proxies.isEmpty()) continue;
            groups << group;
            hopIDs << proxies;
        }
        const auto judged = repo.GetProfileIdsByType("custom") + repo.GetProfileIdsByType("chain") + repo.GetProfileIdsByType("direct")
                            + repo.GetProfileIdsByType("autoselector");
        load(judged);
        for (const auto &profile : std::as_const(loaded))
            if (const auto *chain = profile->Chain(); chain != nullptr) hopIDs << chain->list;
        load(hopIDs);

        const auto extraCores = repo.GetProfileIdsByType("extracore");
        QSet<int> unroutable(extraCores.cbegin(), extraCores.cend());
        for (const int id : judged)
            if (!RouteOutboundProblem(getLoaded(id), getLoaded).text.isEmpty()) unroutable.insert(id);

        // The rest differ only in the core they run on, so a big subscription is judged without loading it.
        const QSet<int> judgedSet(judged.cbegin(), judged.cend());
        const auto xrayIDs = groups.isEmpty() ? QList<int>() : repo.GetProfileIdsByType("xrayvless");
        const QSet<int> onXray(xrayIDs.cbegin(), xrayIDs.cend());
        for (const auto &group : std::as_const(groups))
        {
            const auto fits = [&](HopKind kind) {
                return hopPathRouteGroupProblem({}, {kind}, hopPathInGroup({kind}, *group, getLoaded), *group, getLoaded).isEmpty();
            };
            const bool singBoxFits = fits(HopKind::SingBox), xrayFits = fits(HopKind::Xray);
            for (const int id : group->Profiles())
                if (!judgedSet.contains(id) && !(onXray.contains(id) ? xrayFits : singBoxFits)) unroutable.insert(id);
        }
        return unroutable;
    }

    bool ResolveTcpingEndpoint(const std::shared_ptr<Profile> &profile, QString *host, int *port)
    {
        if (profile == nullptr || profile->outbound == nullptr) return false;

        const auto group = dataManager->groupsRepo->GetGroup(profile->gid);
        const auto path = WithGroupHops(OwnHops(profile), group);
        if (path.isEmpty()) return false;

        const int entryId = path.last();
        const auto entry = entryId == profile->id ? profile : dataManager->profilesRepo->GetProfile(entryId);
        if (entry == nullptr || entry->outbound == nullptr) return false;

        if (Protocols::Is(entry->type, Protocols::Serverless) || Protocols::Is(entry->type, Protocols::UdpOnly)) return false;
        if (entry->outbound->IsExtraCore() || entry->outbound->IsXrayFullConfig()) return false;

        QString addr = entry->outbound->server.trimmed();
        int p = entry->outbound->server_port;

        if (const auto *ovpn = entry->OpenVPN(); ovpn != nullptr)
        {
            if (!addr.isEmpty() && p > 0)
            {
                if (!ovpn->network.startsWith(QLatin1String("tcp"), Qt::CaseInsensitive)) return false;
            }
            else
            {
                bool found = false;
                for (const auto &remote : ovpn->servers)
                {
                    if (remote == nullptr) continue;
                    const QString &net = !remote->network.isEmpty() ? remote->network : ovpn->network;
                    if (!net.startsWith(QLatin1String("tcp"), Qt::CaseInsensitive)) continue;
                    const QString remoteHost = remote->server.trimmed();
                    if (remoteHost.isEmpty() || remote->server_port <= 0 || remote->server_port > 65535) continue;
                    addr = remoteHost;
                    p = remote->server_port;
                    found = true;
                    break;
                }
                if (!found) return false;
            }
        }
        else
        {
            if (!entry->outbound->HasServerEndpoint()) return false;
            if (const auto *socks = entry->Socks(); socks != nullptr && socks->use_gateway) return false;
            if (const auto *naive = entry->Naive(); naive != nullptr && naive->quic) return false;
            if (const auto *tt = entry->TrustTunnel(); tt != nullptr && tt->quic) return false;
            if (const auto *mieru = entry->Mieru(); mieru != nullptr && mieru->transport.compare(QLatin1String("UDP"), Qt::CaseInsensitive) == 0)
                return false;
            if (entry->outbound->HasTransport())
            {
                const auto transport = entry->outbound->GetTransport();
                if (transport != nullptr && SingBoxTransportType(transport->type) == QLatin1String("quic")) return false;
            }
            if (entry->outbound->HasXrayStream())
            {
                const auto stream = entry->outbound->GetXrayStream();
                if (stream != nullptr)
                {
                    const auto net = NormalizeXrayNetwork(stream->network);
                    if (net == QLatin1String("kcp") || net == QLatin1String("xdrive")) return false;
                }
            }
        }

        const auto overrideRes = ResolveEndpointSource(entry->endpoint);
        if (!overrideRes.address.isEmpty())
        {
            addr = overrideRes.address.trimmed();
            if (overrideRes.port > 0) p = overrideRes.port;
        }

        if (addr.isEmpty() || p <= 0 || p > 65535) return false;
        if (host != nullptr) *host = addr;
        if (port != nullptr) *port = p;
        return true;
    }
}
