#pragma once
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

#include "include/configs/HopPath.h"
#include "include/configs/RouteRuleOrigin.h"
#include "include/database/entities/Profile.h"

namespace Configs
{
    class ExtraCoreData
    {
        public:
        QString path;
        QString args;
        QString config;
        bool noLog = false;
    };

    enum class TrafficChainKind { Main, Route, Aux };

    struct TrafficChainGroup {
        QString watchTag;
        QList<std::shared_ptr<Profile>> profiles;
        TrafficChainKind kind = TrafficChainKind::Main;
        int profileId = -1;
        QString name;
        // Another tag that counts this traffic once more: the tunnel an Xray part leaves through.
        QString passesTag;
    };

    struct AutoSelectorBuildInfo {
        QString groupTag;
        std::shared_ptr<Profile> profile;
        QList<QPair<QString, std::shared_ptr<Profile>>> members;
        // Of the settings the core runs the members with; candidates that are no members have one too.
        PathKeys pathKeys;
        // Members whose stored result goes to the core, which counts it as their first check.
        QSet<int> warmed;
        // Candidates that are no members, as the members already run through them.
        QList<int> carriers;
        // Members dial through chain hops in front of the selector.
        bool upstream = false;
    };

    class BuildConfigResult {
    public:
        QString error;
        QJsonObject coreConfig;
        QString tunIPv4CIDR;
        bool isXrayNeeded = false;
        // Generated, or the started profile's custom Xray full config with the generated parts merged in.
        QJsonObject xrayConfig;
        // Opaque full configs, one instance each; never merged into xrayConfig.
        QStringList xrayFullConfigs;
        std::shared_ptr<ExtraCoreData> extraCoreData = std::make_shared<ExtraCoreData>();

        QList<TrafficChainGroup> chainGroups;
        QList<AutoSelectorBuildInfo> autoSelectors;
        // There was no core to ask about some of the selector's members, so one it rejects may be among them.
        bool membersUnchecked = false;
        // Endpoint hop tag -> profile id, so a live status can be named after its profile.
        QMap<QString, int> vpnEndpointProfiles;
        // The tag of the VPN the path ends in; not "proxy" when WARP or a landing proxy wraps it.
        QString vpnExitTag = "proxy";
        // Rule-addressable outbound tag -> the profile it stands for, so connections are named after it.
        QHash<QString, QString> outboundNames;
        // Every profile the config was built from, chain hops and route members included.
        QSet<int> involvedProfiles;
        // The routing profile it was built with; -1 for a custom full config.
        int routeId = -1;
        // The Xray sidecar's outbound resolution, read under the build's routing profile; empty without Xray.
        QString xrayDnsStrategy;
        // One per route.rules entry; empty for a custom full config.
        QList<RouteRuleOrigin> routeRuleOrigins;
        // Directly addressable Defguard endpoints in a structured start build.
        // The peer's current AllowedIPs arrive with the session, after the build.
        QStringList defguardRouteTags;
        // Only endpoints representing a complete, unwrapped Defguard profile.
        QHash<int, QString> defguardTestTags;
    };

    // RPC deadlines cover the slowest possible tag; the core applies this floor per finalmask route.
    inline constexpr int kFinalMaskTestMinTimeoutMs = 10000;

    class BuildTestConfigResult {
    public:
        QString error;
        QMap<int, QString> fullConfigs;
        QStringList xrayFullConfigs;
        QMap<QString, int> tag2entID;
        QJsonObject coreConfig;
        QJsonObject xrayConfig;
        bool isXrayNeeded = false;
        QStringList outboundTags;
        // The tags whose exit is a VPN, wherever in the path it comes from.
        QStringList vpnExitTags;
        QString xrayDnsStrategy;
        // Left out for their own config, not for their group's proxies, a start-only verdict, a global setting or a silent core.
        QSet<int> rejected;
    };

    // routeId overrides the routing profile, which otherwise follows ent's group (RouteIdFor).
    std::shared_ptr<BuildConfigResult> BuildSingBoxConfig(const std::shared_ptr<Profile> &ent, std::optional<int> routeId = std::nullopt);

    struct RuleTestBuild {
        QString error;
        std::shared_ptr<BuildConfigResult> build;
        int profileId = -1;
    };

    // UI thread. Offline and consumes no OTP code; built from preferredProfileId when it can build routes, else from another profile.
    RuleTestBuild BuildRuleTestConfig(int routeId, int preferredProfileId);

    // Unanswered: the core did not answer, which says nothing about the profile.
    // StartOnly: refused for what is not the profile's fault, its dropped env section or a missing geo file; a start of the profile itself may work.
    enum class Validity { Valid, Invalid, Unanswered, StartOnly };

    // Consumes no OTP code. Logs why a profile is invalid or start-only.
    Validity CheckProfile(const std::shared_ptr<Profile> &ent);

    struct ProfileChecks {
        QSet<int> invalid;
        QSet<int> unanswered;
        QSet<int> startOnly;
    };

    // Missing profiles end up in none of the sets. stopWhenUnanswered leaves the rest unchecked after the first unanswered one.
    ProfileChecks CheckProfiles(const QList<int> &ids, bool stopWhenUnanswered);

    // While alive, CheckProfile() on this thread runs only its local checks and counts the core's CheckConfig as passed.
    class ScopedOfflineValidation {
    public:
        ScopedOfflineValidation();
        ~ScopedOfflineValidation();
        ScopedOfflineValidation(const ScopedOfflineValidation &) = delete;
        ScopedOfflineValidation &operator=(const ScopedOfflineValidation &) = delete;
    };

    // Eligible: an openvpn/openconnect profile, or a chain whose exit hop is one, never the reverse.
    bool CanBeAuxEndpoint(const std::shared_ptr<Profile> &ent);

    // Hops behind the exit of a chain endpoint that are endpoints themselves, exit-first.
    QList<int> AuxEndpointInnerHops(int endpointProfileID);

    // Shared by the batches of one test run: what is not a profile's own fault is looked up and logged once.
    struct TestBuildRun {
        // Asked before each profile; once true, the rest of the batch is left out.
        std::function<bool()> stopped;
        // Group id -> whether its front and landing proxies can be used.
        QHash<int, bool> usableGroups;
        bool settingLogged = false;
    };

    // Leaves out the profiles that cannot be tested; an error stands for the whole batch.
    std::shared_ptr<BuildTestConfigResult> BuildTestConfig(const QList<std::shared_ptr<Profile> > &profiles, TestBuildRun *run = nullptr);

    struct ScanTestTarget {
        QString address;
        // 0 = keep the profile's port.
        int port = 0;
    };

    struct ScanTestBuild {
        QString error;
        std::shared_ptr<BuildTestConfigResult> build;
        QHash<QString, int> tag2target;
        QList<int> unsupported;
    };

    // Checks a throwaway copy; empty = valid.
    QString ValidateScanBase(const std::shared_ptr<Profile> &base);

    // Worker thread only; group landing/front hops are not applied.
    ScanTestBuild BuildScanTestConfig(const std::shared_ptr<Profile> &base, const QList<ScanTestTarget> &targets);

    struct ChainStepProbe {
        // Index into the top-to-bottom hop list; hops.size() stands for the group's landing proxy.
        int hop = -1;
        // The hop dialed by itself rather than through every hop above it.
        bool alone = false;
    };

    struct ChainStepTestBuild {
        QString error;
        std::shared_ptr<BuildTestConfigResult> build;
        QHash<QString, ChainStepProbe> tag2probe;
        QSet<int> invalidHops;
        bool hasLanding = false;
    };

    // Worker thread only. Unsaved hops, top first; the group's front proxy leads every probe.
    ChainStepTestBuild BuildChainStepTestConfig(const QList<int> &hops, int gid);
}
