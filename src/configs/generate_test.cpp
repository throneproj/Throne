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

    namespace {

        // ------------------------------------------------------- test candidates

        // The log line for a profile no test can build; nullptr for the others.
        const char *untestableProfile(const std::shared_ptr<Profile> &profile)
        {
            if (profile->outbound != nullptr && profile->outbound->IsExtraCore())
                return "Skipping extra-core conf";
            if (profile->type == "chain")
            {
                if (auto chain = profile->Chain(); chain != nullptr) {
                    for (int hopID : chain->list) {
                        auto hopEnt = getProfile(hopID);
                        if (hopEnt != nullptr && hopEnt->outbound != nullptr &&
                            (hopEnt->outbound->IsExtraCore() || hopEnt->outbound->IsXrayFullConfig()))
                            return "Skipping chain with terminal (extra-core or Xray full config) hop (cannot test)";
                        if (hopEnt != nullptr && hopEnt->type == "autoselector")
                            return "Skipping chain with an auto selector hop (test its members instead)";
                    }
                }
                return nullptr;
            }
            if (profile->type == "tailscale")
                return "Skipping Tailscale conf";
            if (profile->type == "autoselector")
                return "Skipping auto selector conf (test its members instead)";
            return nullptr;
        }

        // ---------------------------------------------------------- scan clones

        // Far below every sentinel id (-1, warpProfileID), so a clone never resolves to one.
        constexpr int kScanSyntheticIdBase = -1000000;
        constexpr int kChainStepSyntheticIdBase = -2000000;

        QString scanBaseBlocker(const std::shared_ptr<Profile> &base) {
            if (base == nullptr || base->outbound == nullptr) return QObject::tr("The profile no longer exists");
            return scanCloneBlocker(base);
        }

        struct TestBuildOptions {
            QString chainPrefix = tags::testChainPrefix;
            bool validate = true;
            bool groupHops = true;
            bool timeSync = true;
            TestBuildRun *run = nullptr;
        };

        class ScopedProfileOverrides {
        public:
            explicit ScopedProfileOverrides(const QHash<int, std::shared_ptr<Profile>> *overrides)
                : previous_(buildProfileOverrides) {
                buildProfileOverrides = overrides;
            }

            ~ScopedProfileOverrides() { buildProfileOverrides = previous_; }

            ScopedProfileOverrides(const ScopedProfileOverrides &) = delete;
            ScopedProfileOverrides &operator=(const ScopedProfileOverrides &) = delete;

        private:
            const QHash<int, std::shared_ptr<Profile>> *previous_;
        };

        // -------------------------------------------------------- failed builds

        QString trialBuildError(const QList<int> &hopIDs)
        {
            const ScopedOtpSuppression otpSuppression;
            return buildOutboundChain(BuildContext(), {.hopIDs = hopIDs, .prefix = tags::testChainPrefix, .trial = true}).error;
        }

        // Why no profile of the group can be tested; empty when its front and landing proxies are usable.
        QString untestableGroup(const Group &group)
        {
            if (auto problem = GroupProxyProblem(group, getProfile); !problem.isEmpty()) return problem;
            for (const int id : {group.front_proxy_id, group.landing_proxy_id})
            {
                if (id < 0) continue;
                const auto proxy = getProfile(id);
                // A test starts no extra program.
                if (HopKindOf(proxy) == HopKind::ExtraCore)
                    return QObject::tr("Chains with an extra-core or Xray full config hop cannot be tested");
                if (const auto validity = CheckProfile(proxy); validity == Validity::Invalid || validity == Validity::StartOnly)
                    return QObject::tr("The group's front or landing proxy is not valid; the log has the details");
                if (const auto error = trialBuildError({id}); !error.isEmpty())
                    return proxy->outbound->DisplayTypeAndName() + ": " + error;
            }
            return {};
        }

    } // namespace

    namespace {
    std::shared_ptr<BuildTestConfigResult> buildTestConfigImpl(const QList<std::shared_ptr<Profile> > &profiles,
                                                               const TestBuildOptions &options)
    {
        auto res = std::make_shared<BuildTestConfigResult>();
        const GenerateEndpointScope endpointScope;
        // outbound::Build() cannot see the BuildContext.
        SetBuildingTestConfig(true);
        const auto clearTestBuildFlag = qScopeGuard([] { SetBuildingTestConfig(false); });
        BuildContext ctx;
        ctx.policy = PolicyFor(BuildPurpose::Test);
#ifdef Q_OS_LINUX
        ctx.isResolvedUsed = isSystemdResolvedDefaultResolver();
#endif
        // Tests mix groups, so they keep the global routing profile's DNS.
        const ScopedBuildRoute routeScope(dataManager->settingsRepo->current_route_id);
        ctx.dns = RouteDns::Current(&ctx.routeOwnsDns);

        buildLogSection(ctx);
        buildCertificateSection(ctx);
        if (options.timeSync) buildNTPSection(ctx);
        int suffix = 1;

        TestBuildRun ownRun;
        auto &run = options.run != nullptr ? *options.run : ownRun;
        const auto logSkipped = [](const QString &name, const QString &reason) {
            MW_show_log(QObject::tr("Skipped testing %1: %2").arg(name, reason));
        };

        const auto addTested = [&res](const QString &tag, int id, int exitID) {
            res->outboundTags << tag;
            res->tag2entID.insert(tag, id);
            if (const auto exit = getProfile(exitID); exit != nullptr && Protocols::Is(exit->type, Protocols::VpnEndpoint)) res->vpnExitTags << tag;
        };

        for (const auto& item : profiles)
        {
            if (run.stopped && run.stopped()) break;
            if (const auto *reason = untestableProfile(item); reason != nullptr)
            {
                MW_show_log(reason);
                continue;
            }
            const auto ownHops = OwnHops(item);
            if (ownHops.isEmpty())
            {
                logSkipped(item->outbound->DisplayTypeAndName(), QObject::tr("The chain has no hops"));
                continue;
            }
            const auto validity = options.validate ? CheckProfile(item) : Validity::Valid;
            if (validity == Validity::Unanswered)
            {
                const auto unreachable = QObject::tr("The profile could not be checked: core unreachable");
                if (!API::defaultClient->IsConnected()) {
                    res->error = unreachable;
                    return res;
                }
                logSkipped(item->outbound->DisplayTypeAndName(), unreachable);
                continue;
            }
            if (validity == Validity::Invalid)
            {
                MW_show_log("Skipping invalid config: " + item->outbound->name);
                res->rejected.insert(item->id);
                continue;
            }
            // Logged by the check, and no verdict: a start may well work.
            if (validity == Validity::StartOnly) continue;
            if (item->type == "custom")
            {
                auto custom = item->Custom();
                if (custom == nullptr)
                {
                    MW_show_log("Corrupted data in build test config");
                    res->error = "Corrupted data in build test config";
                    return res;
                }
                if (custom->type == Custom::CustomFullConfig)
                {
                    auto obj = QString2QJsonObject(custom->config);
                    obj["inbounds"] = QJsonArray();
                    res->fullConfigs[item->id] = QJsonObject2QString(obj, true);
                    continue;
                }
            }
            ChainBuildRequest request{.hopIDs = ownHops, .sideXrayInstance = true};
            if (options.groupHops) {
                const auto group = dataManager->groupsRepo->GetGroup(item->gid);
                if (group == nullptr) {
                    res->error = "Null group on profile, data is corrupted";
                    return res;
                }
                if (!run.usableGroups.contains(group->id)) {
                    const auto problem = untestableGroup(*group);
                    if (!problem.isEmpty()) logSkipped(group->name, problem);
                    run.usableGroups.insert(group->id, problem.isEmpty());
                }
                if (!run.usableGroups.value(group->id)) continue;
                request.hopIDs = WithGroupHops(ownHops, group);
            }
            request.prefix = hopTag(options.chainPrefix, suffix++);
            // A tunnel on its own shares its copy as well: no traffic is counted here.
            const bool alone = request.hopIDs.size() == 1;
            const std::pair ownTunnel{request.hopIDs.last(), QString()};
            if (const auto tunnel = ctx.tunnels.value(ownTunnel).first; alone && !tunnel.isEmpty() && !res->tag2entID.contains(tunnel)) {
                addTested(tunnel, item->id, request.hopIDs.first());
                continue;
            }
            const auto out = buildOutboundChain(ctx, request);
            if (!out.error.isEmpty()) {
                if (!options.validate) {
                    res->error = out.error;
                    return res;
                }
                if (const auto setting = FragmentSettingsError(); !setting.isEmpty() && out.error.contains(setting)) {
                    if (!run.settingLogged) MW_show_log(setting);
                    run.settingLogged = true;
                    continue;
                }
                const auto problem = GroupPathProblem(item, getProfile);
                logSkipped(item->outbound->DisplayTypeAndName(), problem.isEmpty() ? out.error : problem);
                // One that builds without its group's proxies and without ports is not at fault itself, nor for the profile that carries its handshakes.
                const auto dialed = getProfile(request.hopIDs.last());
                if (dialed != nullptr && !HandshakeProblem(dialed, getProfile).isEmpty()) continue;
                if (!trialBuildError(ownHops).isEmpty()) res->rejected.insert(item->id);
                continue;
            }
            // The first box to run a node locks its state folder, so a second one fails to start.
            if (std::any_of(out.vpnHops.cbegin(), out.vpnHops.cend(), [](const auto &hop) { return hop.second->Tailscale() != nullptr || hop.second->NetBird() != nullptr; }))
            {
                logSkipped(item->outbound->DisplayTypeAndName(), QObject::tr("Tailscale and NetBird profiles cannot be tested"));
                continue;
            }
            absorbChain(ctx, out);
            if (alone && !out.endpoints.isEmpty() && !ctx.tunnels.contains(ownTunnel))
                ctx.tunnels.insert(ownTunnel, {out.ingressTag, getProfile(ownTunnel.first)});
            addTested(out.ingressTag, item->id, request.hopIDs.first());
        }
        buildXrayConfig(ctx);
        if (!ctx.error.isEmpty()) {
            res->error = ctx.error;
            return res;
        }
        // After the chains: their hops name the dns-ech servers it writes.
        buildDNSSection(ctx, ctx.needs, {});
        ctx.outbounds << QJsonObject{{"type", "direct"}, {"tag", tags::direct}};
        ctx.result->coreConfig["outbounds"] = ctx.outbounds;
        ctx.result->coreConfig["endpoints"] = ctx.endpoints;
        const auto inboundArr = ctx.bridges.singInbounds(BridgeTagScheme::ByPort);
        // There is no route.final here, so an unrouted bridge would exit through the batch's first outbound.
        const auto routeRules = ctx.bridges.singRouteRules(BridgeTagScheme::ByPort);
        // A running Tun owns the OS resolver, so the sidecar resolves against the probe box's dns-direct instead.
        if (ctx.result->isXrayNeeded || !ctx.result->xrayFullConfigs.isEmpty()) {
            res->xrayDnsStrategy = getXrayOutboundDomainStrategy();
        }
        QJsonObject routeObj{
                {"auto_detect_interface", true},
                {"default_domain_resolver", directDomainResolver()},
        };
        if (!routeRules.isEmpty()) routeObj["rules"] = routeRules;
        ctx.result->coreConfig["route"] = routeObj;
        ctx.result->coreConfig["inbounds"] = inboundArr;
        res->coreConfig = ctx.result->coreConfig;
        res->xrayConfig = ctx.result->xrayConfig;
        res->xrayFullConfigs = ctx.result->xrayFullConfigs;
        res->isXrayNeeded = ctx.result->isXrayNeeded;

        return res;
    }
    } // namespace

    std::shared_ptr<BuildTestConfigResult> BuildTestConfig(const QList<std::shared_ptr<Profile> > &profiles, TestBuildRun *run)
    {
        return buildTestConfigImpl(profiles, {.run = run});
    }

    QString ValidateScanBase(const std::shared_ptr<Profile> &base)
    {
        if (auto blocker = scanBaseBlocker(base); !blocker.isEmpty()) return blocker;
        auto clone = scanDeepClone(base);
        if (clone == nullptr) return QObject::tr("The profile could not be copied for the scan");
        clone->id = kScanSyntheticIdBase;
        const QHash<int, std::shared_ptr<Profile>> overrides{{clone->id, clone}};
        const ScopedProfileOverrides scoped(&overrides);
        SetBuildingTestConfig(true);
        const auto clearTestBuildFlag = qScopeGuard([] { SetBuildingTestConfig(false); });
        switch (CheckProfile(clone)) {
            case Validity::Valid: return {};
            case Validity::Unanswered: return QObject::tr("The profile could not be checked: core unreachable");
            case Validity::Invalid:
            case Validity::StartOnly: break;
        }
        return QObject::tr("The profile is not valid; the log has the details");
    }

    ScanTestBuild BuildScanTestConfig(const std::shared_ptr<Profile> &base, const QList<ScanTestTarget> &targets)
    {
        const GenerateEndpointScope endpointScope;
        ScanTestBuild out;
        if (auto blocker = scanBaseBlocker(base); !blocker.isEmpty()) {
            out.error = blocker;
            return out;
        }

        QHash<int, std::shared_ptr<Profile>> overrides;
        QHash<int, int> synth2target;
        QList<std::shared_ptr<Profile>> items;
        int nextId = kScanSyntheticIdBase;
        for (int i = 0; i < targets.size(); ++i) {
            const auto &target = targets[i];
            auto item = CloneProfileWithServer(base, target.address, target.port);
            if (item == nullptr) {
                out.unsupported << i;
                continue;
            }
            item->id = nextId--;
            overrides.insert(item->id, item);
            synth2target.insert(item->id, i);
            items << item;
        }
        if (items.isEmpty()) {
            if (!targets.isEmpty()) out.error = QObject::tr("The profile cannot be pointed at the scanned addresses");
            return out;
        }

        {
            const ScopedProfileOverrides scoped(&overrides);
            out.build = buildTestConfigImpl(items, {.chainPrefix = QStringLiteral("scan"), .validate = false, .groupHops = false, .timeSync = false});
        }
        if (!out.build->error.isEmpty()) {
            out.error = out.build->error;
            return out;
        }
        for (auto it = out.build->tag2entID.cbegin(); it != out.build->tag2entID.cend(); ++it)
            out.tag2target.insert(it.key(), synth2target.value(it.value(), -1));
        return out;
    }

    ChainStepTestBuild BuildChainStepTestConfig(const QList<int> &hops, int gid)
    {
        const GenerateEndpointScope endpointScope;
        ChainStepTestBuild out;
        if (hops.isEmpty()) {
            out.error = QObject::tr("The chain has no hops");
            return out;
        }
        int front = -1;
        int landing = -1;
        const auto group = dataManager->groupsRepo->GetGroup(gid);
        if (group != nullptr) {
            if (out.error = untestableGroup(*group); !out.error.isEmpty()) return out;
            front = group->front_proxy_id;
            landing = group->landing_proxy_id;
        }
        QList<int> involved = hops;
        if (front >= 0) involved << front;
        for (const int id : involved) {
            const auto hop = getProfile(id);
            if (hop == nullptr || hop->outbound == nullptr) {
                out.error = QObject::tr("A hop of the chain no longer exists");
                return out;
            }
            if (hop->outbound->IsExtraCore() || hop->outbound->IsXrayFullConfig()) {
                out.error = QObject::tr("Chains with an extra-core or Xray full config hop cannot be tested");
                return out;
            }
            if (hop->type == "autoselector") {
                out.error = QObject::tr("Chains with an auto selector cannot be tested hop by hop; test its members instead");
                return out;
            }
        }

        const auto checks = CheckProfiles(QSet<int>(hops.cbegin(), hops.cend()).values(), true);
        if (!checks.unanswered.isEmpty()) {
            out.error = QObject::tr("The profile could not be checked: core unreachable");
            return out;
        }
        for (int i = 0; i < hops.size(); ++i) {
            if (checks.invalid.contains(hops[i]) || checks.startOnly.contains(hops[i])) out.invalidHops << i;
        }

        QHash<int, std::shared_ptr<Profile>> overrides;
        QHash<int, ChainStepProbe> synth2probe;
        QList<std::shared_ptr<Profile>> items;
        int nextId = kChainStepSyntheticIdBase;
        const auto addProbe = [&](QList<int> list, const ChainStepProbe &probe) {
            if (front >= 0 && !list.startsWith(front)) list.prepend(front);
            auto item = ProfilesRepo::NewProfile("chain");
            if (item == nullptr || item->Chain() == nullptr) return;
            item->Chain()->list = list;
            item->gid = gid;
            item->id = nextId--;
            overrides.insert(item->id, item);
            synth2probe.insert(item->id, probe);
            items << item;
        };
        bool pathValid = true;
        for (int i = 0; i < hops.size(); ++i) {
            if (out.invalidHops.contains(i)) {
                pathValid = false;
                continue;
            }
            if (i > 0) addProbe({hops[i]}, {i, true});
            if (pathValid) addProbe(hops.mid(0, i + 1), {i, false});
        }
        if (landing >= 0 && !hops.endsWith(landing)) {
            out.hasLanding = true;
            addProbe({landing}, {static_cast<int>(hops.size()), true});
            if (pathValid) addProbe(QList<int>(hops) << landing, {static_cast<int>(hops.size()), false});
        }
        if (items.isEmpty()) return out;

        {
            const ScopedProfileOverrides scoped(&overrides);
            out.build = buildTestConfigImpl(items, {.chainPrefix = QStringLiteral("step"), .validate = false, .groupHops = false});
        }
        if (!out.build->error.isEmpty()) {
            // The probe chains hold the group's proxies as hops of their own, so the build cannot name the group.
            const QList<int> own(hops.crbegin(), hops.crend());
            if (const auto top = getProfile(hops.first()); top != nullptr && group != nullptr)
                out.error = GroupHopsProblem(top->outbound->DisplayName(), own, WithGroupHops(own, group), *group, getProfile);
            if (out.error.isEmpty()) out.error = out.build->error;
            return out;
        }
        for (auto it = out.build->tag2entID.cbegin(); it != out.build->tag2entID.cend(); ++it)
            out.tag2probe.insert(it.key(), synth2probe.value(it.value()));
        return out;
    }
}
