#pragma once

#include "include/database/entities/RouteRule.h"
#include <QUrl>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <optional>

namespace Configs {
    const int INVALID_ID = -99999;

    // The DNS settings a routing profile can take over; local override, hosts, predefined answers and the advanced settings stay global.
    struct RouteDns {
        QString remote_dns = "https://8.8.8.8/dns-query";
        bool remote_dns_disable_ipv6 = false;
        QString direct_dns = "localhost";
        bool direct_dns_disable_ipv6 = false;
        QString dns_final_out = "auto";
        bool enable_dns_routing = true;
        bool fake_dns = false;
        bool fakeip_disable_ipv6 = false;

        static RouteDns Global();

        // OfRoute(ActiveRouteId()): the routing profile in effect, the one being built on this thread included.
        static RouteDns Current(bool* own = nullptr);

        // That routing profile's own DNS, else the global one; *own tells which.
        static RouteDns OfRoute(int routeId, bool* own = nullptr);

        [[nodiscard]] QJsonObject ToJson() const;

        // Absent keys keep their defaults.
        static RouteDns FromJson(const QJsonObject& obj);

        // Why the core could not use it; empty when it can.
        [[nodiscard]] QString Problem() const;

        bool operator==(const RouteDns&) const = default;
    };

    inline QString simpleActionToString(simpleAction action)
    {
        if (action == bypass) return {"direct"};
        if (action == block) return {"block"};
        if (action == proxy) return {"proxy"};
        if (action == warpBypass) return {"warp-bypass"};
        return {"invalid"};
    }

    // Where a simple "prefix:value" line goes: one of the simple lists, or, with serverID set, that server's own rules.
    struct SimpleTarget {
        simpleAction action = proxy;
        int serverID = INVALID_ID;
        [[nodiscard]] bool isServer() const { return serverID >= 0; }
        bool operator==(const SimpleTarget&) const = default;
    };

    class RouteProfile {
    public:
        int id = -1;
        QString name = "";
        QList<std::shared_ptr<RouteRule>> Rules;
        int defaultOutboundID = proxyID;

        // rawRoute is a whole sing-box `route` JSON object; preventModifications uses it verbatim, otherwise Throne still injects its plumbing.
        bool isRaw = false;
        QString rawRoute = "";
        bool preventModifications = false;

        // Remote profiles stay structured and user-editable; an update re-fetches remoteURL and replaces the remote rules, keeping local ones and the local name.
        bool isRemote = false;
        QString remoteURL = "";
        bool autoUpdate = false;
        qint64 remoteLastUpdate = 0; // epoch seconds

        // The subscription group whose updates replace the remote rules (Group::import_sub_route); -1 for none. Local only.
        int source_gid = -1;

        // Profile ids of openvpn/openconnect profiles run alongside this routing profile.
        QList<int> endpointProfileIDs;

        // Subset of endpointProfileIDs whose inner endpoint hops are routable too.
        QList<int> innerHopEndpointIDs;

        // Picks between the global DNS settings and dns, which is kept either way once set.
        bool customDns = false;
        std::optional<RouteDns> dns;

        // The DNS this profile imposes; nullopt while the global settings apply.
        [[nodiscard]] std::optional<RouteDns> ActiveDns() const { return customDns ? dns : std::nullopt; }

        RouteProfile() = default;

        RouteProfile(const RouteProfile& other);

        // Whether other holds the same rules, default outbound, raw route, endpoints and DNS.
        [[nodiscard]] bool SameRouting(const RouteProfile& other) const;

        // A rule with a key the desktop cannot store is dropped into *warnings; an array left with no rule fails.
        static QList<std::shared_ptr<RouteRule>> parseJsonArray(const QJsonArray& arr, QString* parseError, QString* warnings = nullptr);

        // sourceIndexes gets each returned rule's index in Rules, -1 for the injected adblock rule.
        QJsonArray get_route_rules(bool forView = false, std::map<int, QString> outboundMap = {}, QList<int>* sourceIndexes = nullptr) const;

        // Endpoints travel as whole configs with credentials cleared; one that cannot is skipped into *warnings.
        QJsonObject ToShareObject(QString* warnings = nullptr) const;
        // ToShareObject() compacted, base64url-encoded, wrapped as throne://route/<...>
        QString ToShareLink(QString* warnings = nullptr) const;
        // *wasOldArray: a bare rule array. New profiles for shared endpoints go to endpointGroup; with -1 endpoints are skipped, or only counted in newEndpointProfiles.
        static std::shared_ptr<RouteProfile> FromShareInput(const QString& input, QString* fatalError, QString* warnings, bool* wasOldArray,
                                                            int endpointGroup = -1, int* newEndpointProfiles = nullptr);

        // *wasRemoteRouteLink is true even when the payload is invalid; a non-remoteRoute input returns {} with it false so callers can fall through.
        static QList<std::shared_ptr<RouteProfile>> FromRemoteRoutesLink(const QString& input, bool* wasRemoteRouteLink, QString* error);

        static QList<int> CollectRawOutboundIds(const QJsonObject& route);
        static QJsonObject TranslateRawOutbounds(const QJsonObject& route, const std::map<int, QString>& outboundMap);

        static std::shared_ptr<RouteProfile> GetDefaultChain();

        // The positional placeholder paired with an endpoint, correlated by type + outboundID.
        static std::shared_ptr<RouteRule> MakeEndpointRule(int endpointProfileID);

        // An empty simple rule of that type; nullptr for a type that is not simple.
        static std::shared_ptr<RouteRule> NewSimpleRule(ruleType type);

        // Each listed endpoint, followed by its opened-up inner hops.
        QList<int> endpointRuleTargets() const;

        // One endpointPreferredBy rule per endpointRuleTargets() entry; prunes orphans, appends missing. Raw: no-op.
        void SyncEndpointRules();

        std::shared_ptr<QList<int>> get_used_outbounds() const;

        // A rule's name in messages: its own, else "#" and its 1-based place in Rules.
        [[nodiscard]] QString RuleLabel(qsizetype index) const;

        // A route rule's sites and where they go; conditions holds its Wi-Fi and gateway MAC keys, which a DNS rule takes too.
        struct RoutedSites {
            bool direct;
            QJsonObject conditions;
            QStringList sites;
            // The rule's target outbound id: proxyID, directID or a profile id.
            int outboundID = proxyID;
        };

        // In rule order. Inverted rules and rules limited to some apps are left out: a DNS rule cannot tell when they hold.
        QList<RoutedSites> get_routed_sites() const;

        // Everything but listed sites and addresses goes direct, and get_routed_sites() names every one of those sites.
        [[nodiscard]] bool ProxiesOnlyListedSites() const;

        // From rules that send all traffic to those addresses directly, down to the first rule that may want part of any range:
        // a Tun route holds for every app, port and network. Empty for a raw profile.
        QStringList get_direct_ips() const;

        // CIDRs the Tun must carry although their range is left out; rule-set files aren't resolvable at build time and are left out.
        struct TunRanges {
            // Pulled away from a direct exit: the whole range around one enters the Tun.
            QStringList hijacked;
            // Only these addresses enter, for route options and split-tunnel destinations.
            QStringList specific;
        };
        TunRanges get_tun_ranges(const QSet<int>& splitOutbounds = {}) const;

        QString GetSimpleRules(simpleAction action) const;

        // The list then holds exactly these lines, also while it is off; a line it had stays in its rule unchecked. label: its name in the returned reasons.
        QString UpdateSimpleRules(const QString& content, simpleAction action, const QString& label = {});

        static RuleIssue CheckSimpleRule(const QString& line);

        // A server's own rules are custom route rules to it with nothing but address lists, process names or process paths,
        // so the editor shows them as ordinary rules. One the user built that way counts too.

        // Adds a "prefix:value" line to the target's rule or to a new one; false, with nothing changed, for a bad line or a list that IsSimpleListOff.
        bool AppendSimpleRule(const QString& rawRule, const SimpleTarget& target);

        // Whether the target is a quick list that has rules, all of them switched off. Never true for a server.
        bool IsSimpleListOff(const SimpleTarget& target) const;

        // Whether the next update from the profile's URL or subscription drops this rule.
        [[nodiscard]] bool IsReplacedByUpdates(const RouteRule& rule) const;

        // Whether a new line may join this rule of its target: updates leave it alone, and a quick-list rule does just what its list says.
        [[nodiscard]] bool TakesNewLines(const RouteRule& rule) const;

        // base, else "base 2", "base 3" and so on, whichever no rule has yet.
        [[nodiscard]] QString UniqueRuleName(const QString& base) const;

        // base, else "base (2)", "base (3)" and so on, whichever is not taken yet.
        [[nodiscard]] static QString NumberedRuleName(const QString& base, const QSet<QString>& taken);

        // Numbers the repeated names of the downloaded rules, whatever the own rules are called: an update finds a rule again only by its name.
        void NumberDownloadedNames();

        // Whether that "prefix:value" line already sits in the target's rules.
        bool HasSimpleRule(const QString& rawRule, const SimpleTarget& target) const;

        // Drops that "prefix:value" line from the target's rules, and a rule it leaves empty along with it.
        bool RemoveSimpleRule(const QString& rawRule, const SimpleTarget& target);

        // The servers whose own rules hold that "prefix:value" line.
        QList<int> ServersHoldingSimpleRule(const QString& rawRule) const;

        // A line from another target's rules that already catches every host a suffix: or keyword: rawRule would,
        // and sits in a rule matched before the target's own, so rawRule there would never apply. Empty when there is none.
        QString CoveringSimpleRule(const QString& rawRule, const SimpleTarget& target, SimpleTarget* coveringTarget) const;
    private:
        // Whether rule is a server rule of that kind.
        static bool is_server_rule_for(const RouteRule& rule, SimpleKind kind);

        // The rules of target a line of that kind goes in, in list order.
        QList<std::shared_ptr<RouteRule>> rules_for(SimpleKind kind, const SimpleTarget& target) const;

        // Which of a target's rules a new line joins: one that TakesNewLines, and switched on unless the whole list is off.
        std::shared_ptr<RouteRule> rule_to_extend(const QList<std::shared_ptr<RouteRule>>& own, bool listOff) const;

        // rule_to_extend, else a new rule beside the target's others, for the caller to fill; null when its server is gone.
        std::shared_ptr<RouteRule> rule_for_new_line(SimpleKind kind, const SimpleTarget& target);
    };
} // namespace Configs
