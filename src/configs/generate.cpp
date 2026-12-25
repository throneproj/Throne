#include "include/configs/generate.h"
#include "include/configs/generate_internal.h"
#include "include/api/RPC.h"
#include "include/configs/AutoSelectorPlan.h"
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
#include <atomic>
#include <optional>
#include <string_view>

namespace Configs {
    using namespace gen;

    namespace {

        thread_local int offlineValidationDepth = 0;

    } // namespace

    namespace gen {

        // ------------------------------------------------------- small sections

        void buildLogSection(BuildContext &ctx) {
            ctx.result->coreConfig.insert("log", QJsonObject{{"level", dataManager->settingsRepo->log_level}});
        }

        void buildNTPSection(BuildContext &ctx) {
            const auto &settings = *dataManager->settingsRepo;
            if (!settings.enable_ntp) return;
            const bool viaProxy = settings.ntp_outbound == tags::proxy;
            if (viaProxy && !ctx.policy.ntpViaProxy) return;
            const auto server = settings.ntp_server_address.trimmed();
            QJsonObject ntp{
                {"enabled", true},
                {"server", server.isEmpty() ? QStringLiteral("time.apple.com") : server},
                {"server_port", settings.ntp_server_port},
            };
            // The core refuses a detour to the plain direct outbound.
            if (viaProxy) ntp["detour"] = tags::proxy;
            // The core refuses an empty or malformed interval; without one it uses 30m.
            if (const auto interval = settings.ntp_interval.trimmed(); IsValidDuration(interval)) ntp["interval"] = interval;
            ctx.result->coreConfig["ntp"] = ntp;
        }

        void buildCertificateSection(BuildContext &ctx) {
            ctx.result->coreConfig.insert("certificate",
                QJsonObject{{"store", dataManager->settingsRepo->use_mozilla_certs ? "mozilla" : "system"}});
        }

    } // namespace gen

    namespace {

        // -------------------------------------------------------- experimental

        void buildExperimentalSection(BuildContext &ctx) {
            if (!ctx.policy.controlPlane) return;
            const auto &settings = *dataManager->settingsRepo;

            QJsonObject experimentalObj;
            // Only the yacd listener now; the stats tracker comes from buildServicesSection.
            if (settings.core_box_clash_api > 0) {
                // An empty host would listen on every interface.
                QString listenHost = settings.core_box_clash_listen_addr.trimmed();
                if (listenHost.isEmpty()) listenHost = "127.0.0.1";
                else if (isIPv6Literal(listenHost, true)) listenHost = "[" + listenHost + "]";
                experimentalObj["clash_api"] = QJsonObject{
                    {"external_controller", listenHost + ":" + Int2String(settings.core_box_clash_api)},
                    {"secret", settings.core_box_clash_api_secret},
                    {"external_ui", "dashboard"},
                };
            }

            // enabled is unconditional: the same file backs the remote rule-set cache and the auto-selector's last pick.
            experimentalObj["cache_file"] = QJsonObject{
                {"enabled", true},
                {"store_fakeip", settings.dns_persist_cache},
                {"store_dns", settings.dns_persist_cache}
            };

            ctx.result->coreConfig["experimental"] = experimentalObj;
        }

        // ------------------------------------------------------------- services

        // The core builds the traffic tracker from the mere presence of an api service.
        void buildServicesSection(BuildContext &ctx) {
            if (!ctx.policy.controlPlane) return;
            const auto &settings = *dataManager->settingsRepo;

            const bool dashboard = settings.core_box_api_port > 0;
            if (!dashboard && !settings.enable_stats) return;

            QJsonObject api = {
                {"type", "api"},
                {"listen", "127.0.0.1"},
                {"listen_port", dashboard ? settings.core_box_api_port : 0},
                {"secret", settings.core_box_api_secret},
            };
            if (dashboard) {
                // Defaults to "*", i.e. any page the user visits could reach loopback.
                api["access_control_allow_origin"] = QJsonArray{
                    "http://127.0.0.1:" + Int2String(settings.core_box_api_port)
                };
                api["dashboard"] = QJsonObject{
                    {"enabled", true},
                    {"path", apiDashboardDir},
                };
            }

            ctx.result->coreConfig["services"] = QJsonArray{api};
        }

    } // namespace

    std::shared_ptr<BuildConfigResult> BuildSingBoxConfig(const std::shared_ptr<Profile>& ent, std::optional<int> routeId) {
        if (ent->type == "custom")
        {
            auto res = std::make_shared<BuildConfigResult>();
            res->involvedProfiles = {ent->id};
            auto custom = ent->Custom();
            if (custom == nullptr)
            {
                res->error = "Corrupted data, needed custom ent, got nullptr";
                return res;
            }
            if (custom->type == Custom::CustomFullConfig)
            {
                res->coreConfig = custom->Build().object;
                // macOS points the system DNS at the TUN address once the core starts; a custom config
                // brings its own tun inbound, so read the address from there like the generated one.
                for (const auto item : res->coreConfig["inbounds"].toArray()) {
                    const auto inbound = item.toObject();
                    if (inbound["type"].toString() != "tun") continue;
                    const auto address = inbound["address"];
                    QStringList addresses;
                    if (address.isString()) addresses << address.toString();
                    else for (const auto entry : address.toArray()) addresses << entry.toString();
                    for (const auto &cidr : addresses) {
                        if (cidr.contains(':')) continue;
                        res->tunIPv4CIDR = cidr;
                        break;
                    }
                    if (!res->tunIPv4CIDR.isEmpty()) break;
                }
                return res;
            }
        }

        const GenerateEndpointScope endpointScope;
        BuildContext ctx;
        ctx.ent = ent;
        ctx.routeId = routeId ? *routeId : RouteIdFor(ent->gid);
        ctx.result->routeId = ctx.routeId;
        const ScopedBuildRoute routeScope(ctx.routeId);
        ctx.result->involvedProfiles = {ent->id};
        buildProfileSink = &ctx.result->involvedProfiles;
        const auto clearProfileSink = qScopeGuard([] { buildProfileSink = nullptr; });

        auto failed = [&ctx] {
            if (ctx.error.isEmpty()) return false;
            MW_show_log("Config build error:" + ctx.error);
            ctx.result->error = ctx.error;
            return true;
        };

        calculatePrerequisites(ctx);
        if (failed()) return ctx.result;

        buildLogSection(ctx);
        buildNTPSection(ctx);
        buildCertificateSection(ctx);
        buildInboundSection(ctx);
        if (failed()) return ctx.result;

        buildOutboundsSection(ctx);
        if (failed()) return ctx.result;

        // Ordered after the outbounds: it needs the tags the VPN endpoint hops landed on.
        buildDNSSection(ctx, ctx.needs, ctx.vpnAuxTags);
        if (failed()) return ctx.result;

        buildRouteSection(ctx, ctx.needs, ctx.vpnAuxTags);
        if (failed()) return ctx.result;

        buildExperimentalSection(ctx);
        if (failed()) return ctx.result;

        buildServicesSection(ctx);
        if (failed()) return ctx.result;

        buildXrayConfig(ctx);
        if (failed()) return ctx.result;

        if (!ctx.result->xrayConfig.isEmpty() || !ctx.result->xrayFullConfigs.isEmpty())
            ctx.result->xrayDnsStrategy = getXrayOutboundDomainStrategy();

        return ctx.result;
    }

    RuleTestBuild BuildRuleTestConfig(int routeId, int preferredProfileId) {
        RuleTestBuild res;
        if (!dataManager->routesRepo->HasRouteProfile(routeId)) {
            res.error = QObject::tr("The routing profile no longer exists.");
            return res;
        }
        auto canBuildRoutes = [](const std::shared_ptr<Profile> &ent) {
            if (ent == nullptr || ent->outbound == nullptr || ent->type == "autoselector") return false;
            if (ent->type != "custom") return true;
            const auto custom = ent->Custom();
            return custom != nullptr && custom->type != Custom::CustomFullConfig;
        };

        QList<int> candidates{preferredProfileId, dataManager->settingsRepo->remember_id};
        auto ids = dataManager->profilesRepo->GetAllProfileIds();
        std::sort(ids.begin(), ids.end());
        candidates.append(ids);

        const ScopedOfflineValidation offlineValidation;
        const ScopedOtpSuppression otpSuppression;
        constexpr int maxAttempts = 4;
        int attempts = 0;
        QSet<int> tried;
        for (const int id : candidates) {
            if (id < 0 || tried.contains(id)) continue;
            tried.insert(id);
            const auto ent = dataManager->profilesRepo->GetProfile(id);
            if (!canBuildRoutes(ent)) continue;
            auto build = BuildSingBoxConfig(ent, routeId);
            if (build->error.isEmpty()) return {{}, build, id};
            if (res.error.isEmpty()) res.error = build->error;
            if (++attempts >= maxAttempts) break;
        }
        if (res.error.isEmpty()) res.error = QObject::tr("No profile can be used to build the routing configuration: add a proxy profile first.");
        return res;
    }

    ScopedOfflineValidation::ScopedOfflineValidation() { offlineValidationDepth++; }

    ScopedOfflineValidation::~ScopedOfflineValidation() { offlineValidationDepth--; }

    Validity CheckProfile(const std::shared_ptr<Profile>& ent)
    {
        if (ent->type == "defguard") return Validity::StartOnly;
        const ScopedOtpSuppression otpSuppression;
        if (ent->type == "autoselector")
        {
            const auto plan = PlanAutoSelector(ent);
            if (plan.error.isEmpty() || plan.noMembers) return Validity::Valid;
            MW_show_log("Invalid auto selector: " + plan.error);
            return Validity::Invalid;
        }
        if (ent->type == "chain")
        {
            auto chain = ent->Chain();
            if (chain == nullptr)
            {
                MW_show_log("Corrupted data, needed chain ent, got nullptr");
                return Validity::Invalid;
            }
            // A copy: the core is asked between the hops, and OK in the chain's editor frees the list meanwhile.
            const QList<int> hops = chain->list;
            for (int eId : hops)
            {
                auto e = getProfile(eId);
                if (e == nullptr)
                {
                    MW_show_log("Null ent in validator");
                    return Validity::Invalid;
                }
                if (const auto hop = CheckProfile(e); hop != Validity::Valid)
                {
                    if (hop == Validity::Invalid) MW_show_log("Invalid ent in chain: ID=" + QString::number(eId));
                    return hop;
                }
            }
            return Validity::Valid;
        }
        const auto *custom = ent->type == "custom" ? ent->Custom() : nullptr;
        if (ent->type == "custom" && custom == nullptr)
        {
            MW_show_log("Corrupted data, needed custom ent, got nullptr");
            return Validity::Invalid;
        }
        const bool singFullConfig = custom != nullptr && custom->type == Custom::CustomFullConfig;
        const bool xrayFullConfig = custom != nullptr && custom->type == Custom::CustomXrayFullConfig;
        // Xray outbounds carry only a dummy sing-box Build(); validate the real one via the Xray core.
        const bool viaXray = xrayFullConfig || (!singFullConfig && ent->outbound->IsXray());
        const auto invalid = [&](const QString &reason) {
            MW_show_log((viaXray ? "Invalid Xray ent " : "Invalid ent ") + ent->outbound->name + ": " + reason);
            return Validity::Invalid;
        };

        QJsonObject conf;
        bool envDropped = false;
        if (singFullConfig)
        {
            conf = QString2QJsonObject(custom->config);
        }
        else if (xrayFullConfig)
        {
            conf = QString2QJsonObject(custom->config);
            if (conf.isEmpty())
            {
                MW_show_log("Custom Xray full config is not valid JSON");
                return Validity::Invalid;
            }
            // The core builds it in its own process, where an env section would stay in force.
            envDropped = conf.keys().contains("env", Qt::CaseInsensitive);
            isolateXrayConfig(conf);
            // Checked as buildOutboundChain runs it: Xray now refuses the legacy shapes this rewrites.
            UpgradeXrayConfig(conf);
        }
        else if (viaXray)
        {
            auto [out, err] = ent->outbound->BuildXray();
            if (!err.isEmpty()) return invalid(err);
            conf = {{"outbounds", QJsonArray{out}}};
        }
        else
        {
            auto out = ent->outbound->Build();
            if (!out.error.isEmpty())
            {
                // A bad global fragment setting fails every fragmenting profile alike; "invalid" here would delete them all.
                return out.error == FragmentSettingsError() ? Validity::Valid : invalid(out.error);
            }
            conf = {{ent->outbound->IsEndpoint() ? "endpoints" : "outbounds", QJsonArray{out.object}}};
        }
        if (offlineValidationDepth > 0) return Validity::Valid;
        // Without a core the call would only log a line for every profile.
        if (!API::defaultClient->IsConnected()) return Validity::Unanswered;

        if (!viaXray) conf.insert("log", QJsonObject{{"level", dataManager->settingsRepo->log_level}});
        bool ok = false;
        const auto refusal = API::defaultClient->CheckConfig(&ok, QJsonObject2QString(conf, true), viaXray);
        if (!ok) return Validity::Unanswered;
        if (refusal.isEmpty()) return Validity::Valid;
        // The env section may name the folder of a file that the core did not find.
        if (envDropped)
        {
            MW_show_log(QObject::tr("%1 is left out because the core refuses it without its env section, which is used only when the profile itself is started: %2")
                            .arg(ent->outbound->DisplayTypeAndName(), refusal));
            return Validity::StartOnly;
        }
        if (viaXray && (refusal.contains("geoip.dat") || refusal.contains("geosite.dat")))
        {
            // Left to fail in its own test, where HandleXrayGeoError() names the missing file or category.
            if (xrayFullConfig) return Validity::Valid;
            // An outbound would take the other profiles of the shared Xray instance down with it.
            MW_show_log(QObject::tr("%1 is left out because a geo file or category it names is missing: %2")
                            .arg(ent->outbound->DisplayTypeAndName(), refusal));
            return Validity::StartOnly;
        }
        return invalid(refusal);
    }

    // Concurrent because the RPC channel multiplexes by request id and the core answers each in its own goroutine.
    ProfileChecks CheckProfiles(const QList<int> &ids, bool stopWhenUnanswered)
    {
        ProfileChecks checks;
        QMutex mu;
        std::atomic<bool> stopped = false;
        QThreadPool pool;
        pool.setMaxThreadCount(10);
        // The offline scope is thread-local; carry it into the pool threads.
        const bool offline = offlineValidationDepth > 0;
        for (int id : ids)
        {
            pool.start([&, id] {
                if (stopped) return;
                std::optional<ScopedOfflineValidation> offlineScope;
                if (offline) offlineScope.emplace();
                const auto ent = getProfile(id);
                if (ent == nullptr) return;
                const auto validity = CheckProfile(ent);
                if (validity == Validity::Valid) return;
                if (validity == Validity::Unanswered && stopWhenUnanswered) stopped = true;
                QMutexLocker lock(&mu);
                if (validity == Validity::Invalid) checks.invalid.insert(id);
                else if (validity == Validity::StartOnly) checks.startOnly.insert(id);
                else checks.unanswered.insert(id);
            });
        }
        pool.waitForDone();
        // CheckProfile() passes the profiles that only this setting fails.
        if (const auto setting = FragmentSettingsError(); !setting.isEmpty()) MW_show_log(setting);
        return checks;
    }
}
