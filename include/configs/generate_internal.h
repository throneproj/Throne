#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/generate.h"
#include "include/configs/common/ResolverSource.h"
#include "include/configs/common/xrayStreamSetting.h"
#include "include/database/entities/Profile.h"
#include "include/database/entities/RouteProfile.h"
#include "include/global/Utils.hpp"

namespace Configs {
    namespace gen {

        // ------------------------------------------------------------- tags
        namespace tags {
            constexpr auto proxy = "proxy";
            constexpr auto direct = "direct";
            constexpr auto warpBypass = "warp-bypass";
            // Not bridgePrefix below, which names the unrelated sing-box <-> Xray socks bridges.
            constexpr auto l3Direct = "l3-direct";

            constexpr auto dnsRemote = "dns-remote";
            constexpr auto dnsDirect = "dns-direct";
            constexpr auto dnsLocal = "dns-local";
            constexpr auto dnsFake = "dns-fake";
            constexpr auto dnsTailscale = "dns-tailscale";
            constexpr auto dnsHosts = "dns-hosts";
            constexpr auto dnsVpnPrefix = "dns-vpn";
            constexpr auto dnsEchPrefix = "dns-ech";
            constexpr auto dnsGroupPrefix = "dns-group";

            constexpr auto dnsIn = "dns-in";
            constexpr auto dnsSystem = "dns-system";
            constexpr auto mixedIn = "mixed-in";
            constexpr auto tunIn = "tun-in";
            constexpr auto xrayFullConfigIn = XrayFullConfigBridgeTag;

            constexpr auto adblockRuleSet = adblockRuleSetTag;
            constexpr auto privateRangesRuleSet = "throne-private-ranges";

            constexpr auto httpDefault = "http-default";

            constexpr auto mainChainPrefix = "config";
            constexpr auto routeChainPrefix = "route";
            constexpr auto auxEndpointPrefix = "aux";
            constexpr auto poolChainPrefix = "pool";
            constexpr auto selectorUpstreamPrefix = "upstream";
            constexpr auto handshakePrefix = "handshake";
            constexpr auto chainSelector = "auto-selector";
            constexpr auto testChainPrefix = "proxy";
            constexpr auto bridgePrefix = "bridge";
        }

        // -------------------------------------------------- prefixed selectors

        struct DomainSelectors {
            QJsonArray ruleSets;
            QJsonArray domains;
            QJsonArray suffixes;
            QJsonArray keywords;
            QJsonArray regexes;

            [[nodiscard]] bool hasInlineConditions() const {
                return !domains.isEmpty() || !suffixes.isEmpty() || !keywords.isEmpty() || !regexes.isEmpty();
            }
        };

        // ---------------------------------------------------------- build state

        struct DNSDeps {
            // The routing profile's sites in rule order; neighbours with the same server and conditions share an entry.
            struct Sites {
                bool direct;
                QJsonObject conditions;
                DomainSelectors selectors;
            };
            QList<Sites> sites;
            // The default DNS server "auto" stands for.
            bool autoDirect = false;
        };

        struct TunDeps {
            QJsonArray directIPSets;
            QJsonArray directIPCIDRs;
            QStringList bypassedPrivateRanges;
            bool privateRangesAsRuleSet = false;
        };

        struct RoutingDeps {
            // tag -> download URL, in first-use order; the core refuses a repeated tag.
            QList<QPair<QString, QString>> ruleSets;
            std::map<int, QString> outboundMap;
            struct RouteOutboundGroup {
                QList<int> hopIDs;
                std::shared_ptr<Profile> chainWrapper;
                std::shared_ptr<Profile> profile;
                // Of its first tag; the hops take one each.
                int suffix = 0;
            };
            QList<RouteOutboundGroup> routeOutboundGroups;
            struct AuxEndpointGroup {
                QList<int> hopIDs;
                QList<int> innerHopIndexes;
                std::shared_ptr<Profile> endpoint;
            };
            QList<AuxEndpointGroup> auxEndpointGroups;
            QList<QString> endpointRuleTags;
            // AdBlock is on and the route section defines its rule-set, so DNS rules may name it too.
            bool adblock = false;
        };

        struct BuildPrerequisites {
            DNSDeps dns;
            TunDeps tun;
            RoutingDeps routing;
        };

        struct BridgeEndpoint {
            int port = -1;
            QString auth;
            QString host = "127.0.0.1";
        };

        struct Bridge {
            enum class Kind { SingToXray, XrayToSing, XrayFullConfig };
            Kind kind;
            BridgeEndpoint endpoint;
            // SingToXray: the Xray outbound it feeds; XrayToSing: the sing-box outbound it routes into; unused for XrayFullConfig.
            QString target;
        };

        // ByPort is the test build's: ConfigDump masks its bridge-<port> tags.
        enum class BridgeTagScheme { ByIngress, ByPort };

        class BridgeSet {
        public:
            void add(Bridge bridge) { items_.append(std::move(bridge)); }

            [[nodiscard]] QJsonArray singInbounds(BridgeTagScheme scheme) const;
            [[nodiscard]] QJsonArray singRouteRules(BridgeTagScheme scheme) const;
            [[nodiscard]] QJsonArray xrayInbounds() const;
            [[nodiscard]] QJsonArray xrayRouteRules() const;

        private:
            QList<Bridge> items_;
        };

        // A probe frees its port before the core binds it, so a later probe can be dealt the same one.
        class BridgePorts {
        public:
            // Never the same port twice; 0 when none can be reserved.
            int take();

        private:
            QSet<int> taken_;
        };

        enum class BuildPurpose { Run, Test };
        // What a test build leaves out or does differently; the bean-facing environment (OTP, VPN challenge) is not here.
        struct BuildPolicy { bool listeners, controlPlane, fullRouting, fullDns, dnsAsIfTun, reportBadDns, ntpViaProxy; };

        constexpr BuildPolicy PolicyFor(BuildPurpose purpose) {
            const bool run = purpose == BuildPurpose::Run;
            return {run, run, run, run, !run, run, run};
        }

        static_assert(PolicyFor(BuildPurpose::Run).listeners && !PolicyFor(BuildPurpose::Test).listeners);
        static_assert(PolicyFor(BuildPurpose::Run).controlPlane && !PolicyFor(BuildPurpose::Test).controlPlane);
        static_assert(PolicyFor(BuildPurpose::Run).fullRouting && !PolicyFor(BuildPurpose::Test).fullRouting);
        static_assert(PolicyFor(BuildPurpose::Run).fullDns && !PolicyFor(BuildPurpose::Test).fullDns);
        static_assert(!PolicyFor(BuildPurpose::Run).dnsAsIfTun && PolicyFor(BuildPurpose::Test).dnsAsIfTun);
        static_assert(PolicyFor(BuildPurpose::Run).reportBadDns && !PolicyFor(BuildPurpose::Test).reportBadDns);
        static_assert(PolicyFor(BuildPurpose::Run).ntpViaProxy && !PolicyFor(BuildPurpose::Test).ntpViaProxy);

        // What a chain's hops ask of DNS and route; merge() keeps the order the hops wrote them in.
        struct HopNeeds {
            // DNS server tag -> resolver used by a hop for ECH or its proxy server address.
            QMap<QString, QString> hopResolvers;     // insert; a tag always names one resolver
            // DNS tunnel domains; a loopback stub resolver forwarding them back through the Tun must not reach dns-remote.
            QStringList dnsTunnelDomains;            // append-unique
            // tag -> "openvpn" | "openconnect" | "ikev2" | "sstp" | "tailscale" | "netbird", which is also its DNS server type.
            QMap<QString, QString> vpnEndpointTags;  // insert, last wins
            // The main-profile tunnel set to Strict tunnel DNS; its resolvers take every remote query.
            QString vpnStrictTag;                    // last non-empty writer wins
            QList<QString> vpnGateTags;              // append, duplicates kept
            void merge(const HopNeeds &later);
        };

        // Profile id and the outbound it dials through -> tag and profile, of tunnels that paths dial first.
        using FirstTunnels = QHash<std::pair<int, QString>, std::pair<QString, std::shared_ptr<Profile>>>;

        struct BuildContext {
            BuildPolicy policy = PolicyFor(BuildPurpose::Run);
            bool tunEnabled = false;
            bool l3Bridge = false;
            bool isResolvedUsed = false;
            bool proxyUsesXray = false;
            std::shared_ptr<Profile> ent = std::make_shared<Profile>(nullptr, nullptr);
            // The routing profile this build uses (BuildSingBoxConfig only).
            int routeId = -1;
            // That routing profile's DNS; routeOwnsDns also overrides the global DNS object.
            RouteDns dns;
            bool routeOwnsDns = false;
            BuildPrerequisites prerequisites;
            osType os = getOS();

            QString error;
            QJsonArray outbounds;
            QJsonArray endpoints;
            QJsonArray xrayOutbounds;
            // The outbounds stage's accumulators; DNS and route take them as arguments.
            HopNeeds needs;
            QList<QString> vpnAuxTags;
            // The DNS server of the Tailscale node the path ends in, empty when it ends elsewhere.
            QJsonObject tailscaleDns;
            BridgeSet bridges;
            // Mutable: a chain only reads the context, but takes its ports from here.
            mutable BridgePorts ports;
            // For later paths to share.
            FirstTunnels tunnels;
            // Profile id -> tag, of the outbounds that carry handshakes.
            QHash<int, QString> carriers;
            // Filled by selectorPlan(): a selector is planned once per build and use, so the prerequisites and its group agree on members.
            QHash<std::pair<int, bool>, AutoSelectorPlan> selectorPlans;
            std::shared_ptr<BuildConfigResult> result = std::make_shared<BuildConfigResult>();
        };

        extern thread_local QSet<int> *buildProfileSink;
        extern thread_local const QHash<int, std::shared_ptr<Profile>> *buildProfileOverrides;

        struct GenerateEndpointEntry {
            std::shared_ptr<Profile> live;
            // nullptr: the live profile is built as it is.
            std::shared_ptr<Profile> clone;
        };

        struct GenerateEndpointCache {
            QHash<int, EndpointResolution> lists;
            QHash<int, GenerateEndpointEntry> profiles;
            QSet<int> loggedLists;
        };

        extern thread_local GenerateEndpointCache *generateEndpointCache;

        // Nested builds on one thread share the outermost cache.
        class GenerateEndpointScope {
        public:
            GenerateEndpointScope() : previous_(generateEndpointCache) {
                if (previous_ == nullptr) generateEndpointCache = &cache_;
            }

            ~GenerateEndpointScope() { generateEndpointCache = previous_; }

            GenerateEndpointScope(const GenerateEndpointScope &) = delete;
            GenerateEndpointScope &operator=(const GenerateEndpointScope &) = delete;

        private:
            GenerateEndpointCache cache_;
            GenerateEndpointCache *previous_;
            const ResolverSourceScope resolvers_;
        };

        enum class GenerateServerless { None, Missing, NoServer, Realm, Gateway };

        struct ChainBuildRequest {
            QList<int> hopIDs;
            QString prefix;
            bool includeProxy = false;
            bool link = true;
            int startSuffix = 0;
            // Built for its error alone: takes no ports.
            bool trial = false;
            // A custom Xray full config runs isolated in an instance of its own instead of taking the build's one Xray slot.
            bool sideXrayInstance = false;
            bool warpWrap = false;
            bool auxiliary = false;
            QSet<QString> addressableTags;
            // The directly dialed hop detours here instead; an Xray one is bridged back into sing-box for it.
            QString tailDetour;
            bool tailResolvesViaDns = false;
        };

        struct ChainOutput {
            QString ingressTag;
            QJsonArray outbounds, endpoints, xrayOutbounds;
            QList<Bridge> bridges;
            // The user's Xray full config, when the chain exits through one.
            QJsonObject xrayFullConfig;
            bool sideXrayInstance = false;
            std::optional<TrafficChainGroup> traffic;
            // VPN and Tailscale hops with their tags, exit first.
            QList<std::pair<QString, std::shared_ptr<Profile>>> vpnHops;
            FirstTunnels tunnels;
            QHash<int, QString> carriers;
            HopNeeds needs;
            QString error;
        };

        void buildLogSection(BuildContext &ctx);
        void buildNTPSection(BuildContext &ctx);
        void buildCertificateSection(BuildContext &ctx);

        QString hopTag(const QString &prefix, int index);
        std::shared_ptr<Profile> generateEndpointLive(const std::shared_ptr<Profile> &ent);
        QString profileDisplayName(const std::shared_ptr<Profile> &ent);
        std::shared_ptr<Profile> getProfile(int id);
        bool isCustomFullConfig(const std::shared_ptr<Profile> &profile);
        bool isXrayFullConfig(const std::shared_ptr<Profile> &profile);
        bool usesXrayCore(const std::shared_ptr<Profile> &profile);
        ExitThrough activeExit();
        bool exitWrapperOn();
        // Wraps the selected profile under the "proxy" tag; nullptr, with *error saying why, when the active exit cannot be built.
        std::shared_ptr<Profile> exitProfile(QString *error = nullptr);
        QString exitError();
        std::shared_ptr<Profile> resolveExtraCoreProfile(const std::shared_ptr<Profile> &ent);
        QString scanCloneBlocker(const std::shared_ptr<Profile> &profile);
        std::shared_ptr<Profile> scanDeepClone(const std::shared_ptr<Profile> &base);

        // A ScopedOfflineValidation is alive on this thread.
        bool offlineValidation();
        AutoSelectorPlan selectorPlan(BuildContext &ctx, const std::shared_ptr<Profile> &selectorEnt, bool forRule = false);
        void calculatePrerequisites(BuildContext &ctx);

        bool isCanonicalDecimal(const QString &text, int maxDigits);
        bool isCanonicalIPv4(const QString &text);
        bool isIPv6Literal(const QString &text, bool allowZone);
        QJsonArray extraCoreProcessPaths(const QString &corePath);
        QJsonObject directDomainResolver();
        // The user's DNS object stands in for the whole section, so none of the servers hops name exist (run builds only).
        bool customDnsObject(const BuildContext &ctx);
        void buildDNSSection(BuildContext &ctx, const HopNeeds &needs, const QList<QString> &vpnAuxTags);

        QString missingHopError(const BuildContext &ctx, int id);
        bool resolvesHostnamesViaDnsRules(const Profile &hop);
        QString echResolverTag(const QString &resolver);
        ChainOutput buildOutboundChain(const BuildContext &ctx, ChainBuildRequest req);
        // Never touches traffic: each caller decides about that.
        void absorbChain(BuildContext &ctx, const ChainOutput &out);

        void buildOutboundsSection(BuildContext &ctx);

        QString routeExcludePrefix(const QString &range);
        // The ranges with the holes cut out, as sing-tun cannot take an address back from an excluded range. One that no hole touches stays as written.
        QStringList rangesWithout(const QStringList &ranges, const QStringList &holes);
        void buildInboundSection(BuildContext &ctx);
        void buildRouteSection(BuildContext &ctx, const HopNeeds &needs, const QList<QString> &vpnAuxTags);

        // Drops what would clash with another Xray instance or outlive the config in the core's process; routing, balancers and observatories stay.
        void isolateXrayConfig(QJsonObject &config);
        QJsonObject xraySocksInbound(const QString &tag, const BridgeEndpoint &bridge);
        QJsonObject socksBridgeOutbound(const BridgeEndpoint &bridge);
        void buildXrayConfig(BuildContext &ctx);

    } // namespace gen
}
