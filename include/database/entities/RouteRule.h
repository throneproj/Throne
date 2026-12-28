#pragma once
#include <QUrl>
#include <QJsonObject>

#include <variant>

#include "include/global/Validation.hpp"

namespace Configs {
    struct RuleIssue {
        Validation::Severity severity = Validation::Severity::Error;
        QString attr;
        QString message;
        // The offending list item; empty when the message is about the attribute as a whole.
        QString value;
        // The other attribute of a cross-field problem.
        QString related;
    };

    enum inputType {trufalse, select, text};

    // -4 is reserved internally for dns hijack (see get_rule_json), so warp-bypass is -5.
    enum outboundID {proxyID=-1, directID=-2, blockID=-3, warpBypassID=-5};
    inline QString outboundIDToString(int id)
    {
        if (id == proxyID) return {"proxy"};
        if (id == directID) return {"direct"};
        if (id == blockID) return {"block"};
        if (id == warpBypassID) return {"warp-bypass"};
        return {"unknown"};
    }
    inline outboundID stringToOutboundID(const QString& out)
    {
        if (out == "proxy") return proxyID;
        if (out == "direct") return directID;
        if (out == "block") return blockID;
        if (out == "warp-bypass") return warpBypassID;
        return proxyID;
    }

    // New rule types MUST be appended: RouteRule::type is persisted as the raw int.
    enum ruleType {custom, simpleAddressProxy, simpleAddressBypass, simpleAddressBlock, simpleProcessNameProxy, simpleProcessNameBypass, simpleProcessNameBlock, simpleProcessPathProxy, simpleProcessPathBypass, simpleProcessPathBlock, simpleAddressWarpBypass, simpleProcessNameWarpBypass, simpleProcessPathWarpBypass, endpointPreferredBy};

    // Fixed underlying type so headers that only pass it around (mainwindow.h) can forward-declare it.
    enum simpleAction : int {bypass, block, proxy, warpBypass};

    enum class SimpleKind { Address, ProcessName, ProcessPath };

    // A quick list keeps one rule type per kind. The token is the share schema's and the name is stored with the rule: change neither.
    struct SimpleType {
        ruleType type;
        simpleAction action;
        SimpleKind kind;
        const char* token;
        const char* name;
    };

    inline constexpr SimpleType simpleTypes[] = {
        {simpleAddressProxy, proxy, SimpleKind::Address, "simple_address_proxy", "Simple Address Proxy"},
        {simpleAddressBypass, bypass, SimpleKind::Address, "simple_address_bypass", "Simple Address Bypass"},
        {simpleAddressBlock, block, SimpleKind::Address, "simple_address_block", "Simple Address Block"},
        {simpleProcessNameProxy, proxy, SimpleKind::ProcessName, "simple_process_name_proxy", "Simple Process Name Proxy"},
        {simpleProcessNameBypass, bypass, SimpleKind::ProcessName, "simple_process_name_bypass", "Simple Process Name Bypass"},
        {simpleProcessNameBlock, block, SimpleKind::ProcessName, "simple_process_name_block", "Simple Process Name Block"},
        {simpleProcessPathProxy, proxy, SimpleKind::ProcessPath, "simple_process_path_proxy", "Simple Process Path Proxy"},
        {simpleProcessPathBypass, bypass, SimpleKind::ProcessPath, "simple_process_path_bypass", "Simple Process Path Bypass"},
        {simpleProcessPathBlock, block, SimpleKind::ProcessPath, "simple_process_path_block", "Simple Process Path Block"},
        {simpleAddressWarpBypass, warpBypass, SimpleKind::Address, "simple_address_warp_bypass", "Simple Address Warp-bypass"},
        {simpleProcessNameWarpBypass, warpBypass, SimpleKind::ProcessName, "simple_process_name_warp_bypass", "Simple Process Name Warp-bypass"},
        {simpleProcessPathWarpBypass, warpBypass, SimpleKind::ProcessPath, "simple_process_path_warp_bypass", "Simple Process Path Warp-bypass"},
    };

    // Null for a custom or endpoint rule.
    constexpr const SimpleType* simpleTypeOf(int type)
    {
        for (const auto& row : simpleTypes) {
            if (row.type == type) return &row;
        }
        return nullptr;
    }

    constexpr ruleType simpleTypeFor(simpleAction action, SimpleKind kind)
    {
        for (const auto& row : simpleTypes) {
            if (row.action == action && row.kind == kind) return row.type;
        }
        return custom;
    }

    inline QString ruleTypeToToken(int type)
    {
        if (type == endpointPreferredBy) return {"endpoint_preferred_by"};
        const auto* simple = simpleTypeOf(type);
        return simple != nullptr ? simple->token : "custom";
    }

    inline ruleType tokenToRuleType(const QString& token)
    {
        for (const auto& row : simpleTypes) {
            if (token == QLatin1String(row.token)) return row.type;
        }
        return token == "endpoint_preferred_by" ? endpointPreferredBy : custom;
    }

    // Defined by the build while adblock is on; a rule may name it too.
    // Upstream publishes to the dist branch; main/rules/ stopped updating on 2026-10-29.
    inline constexpr auto adblockRuleSetTag = "throne-adblocksingbox";
    inline constexpr auto adblockRuleSetUrl = "https://raw.githubusercontent.com/217heidai/adblockfilters/dist/adblocksingbox.srs";

    // The sing-box format of a rule-set entry's file: "binary" (.srs), "source" (.json), else empty.
    QString rule_set_url_format(const QString &entry);

    // An http(s) URL naming a .srs or .json file; any other entry is a built-in rule-set name.
    bool is_rule_set_url(const QString &entry);

    // The tag of a rule_set entry: a name as is, a URL "<file name, .srs -> -srs, .json -> -json>-<CRC-32 hex of the URL>".
    QString get_rule_set_name(const QString &entry);

    // The download URL of a built-in rule-set name, before the mirror; empty when there is no such name.
    QString rule_set_list_url(const QString &name);

    struct RouteRuleAttribute;

    class RouteRule {
    public:
        bool operator==(const RouteRule& other) const = default;

        QString name = "";
        int type = custom;
        // Kept in the profile but left out of the generated config.
        bool disabled = false;
        // Came from the profile's remote source, so the next update replaces it. Local state, never shared.
        bool remote = false;
        QString ip_version;
        QString network;
        QString protocol;
        QList<QString> inbound;
        QList<QString> domain;
        QList<QString> domain_suffix;
        QList<QString> domain_keyword;
        QList<QString> domain_regex;
        QList<QString> source_ip_cidr;
        bool source_ip_is_private = false;
        QList<QString> ip_cidr;
        bool ip_is_private = false;
        QList<QString> source_port;
        QList<QString> source_port_range;
        QList<QString> port;
        QList<QString> port_range;
        QList<QString> process_name;
        QList<QString> process_path;
        QList<QString> process_path_regex;
        QList<QString> package_name;
        QList<QString> wifi_ssid;
        QList<QString> wifi_bssid;
        // since sing-box 1.15.0
        QList<QString> gateway_mac_address;
        QList<QString> rule_set;
        bool invert = false;
        int outboundID = directID; // -1 is proxy -2 is direct -3 is block -4 is dns_out
        // since sing-box 1.11.0
        QString action = "route";

        QString rejectMethod;
        bool no_drop = false;

        QString override_address;
        QString override_port;
        // since sing-box 1.12.0; a method name since 1.15.0, empty when off
        QString tls_fragment;
        QString tls_fragment_fallback_delay;
        // since sing-box 1.14.0
        QString tls_spoof;
        QString tls_spoof_method;
        // TODO maybe add some of dial fields?

        QStringList sniffers;
        bool sniffOverrideDest = false;

        QString strategy;
        // since sing-box 1.15.0
        bool resolveRouteOnly = false;

        [[nodiscard]] QJsonObject get_rule_json(bool forView = false, const QString& outboundTag = "") const;
        [[nodiscard]] QJsonObject to_share_json() const;
        // Every attribute, in get_attributes() order, whatever the OS.
        static const QList<RouteRuleAttribute>& attribute_table();
        static QStringList get_attributes();
        [[nodiscard]] static bool is_attribute_at_default(const RouteRule& rule, const QString& attr);
        void clear_attribute_value(const QString& attr);
        static inputType get_input_type(const QString& fieldName);
        static QStringList get_values_for_field(const QString& fieldName);
        [[nodiscard]] QStringList get_current_value_string(const QString& fieldName) const;
        [[nodiscard]] QString get_current_value_bool(const QString& fieldName) const;
        void set_field_value(const QString& fieldName, const QStringList& value);
        [[nodiscard]] bool isEmpty() const;
        // A custom rule the build leaves out: one without match conditions would catch all traffic.
        [[nodiscard]] bool build_skips() const;
        [[nodiscard]] bool canEditAttr(const QString &attr) const;

        [[nodiscard]] static bool is_list_attribute(const QString& attr);
        [[nodiscard]] static bool is_match_attribute(const QString& attr);
        // The actions get_rule_json emits attr for; empty when it applies to every action.
        [[nodiscard]] static QStringList action_scope(const QString& attr);
        // The action get_rule_json emits: a route rule to block or dns_out is a reject or hijack-dns rule.
        [[nodiscard]] QString effective_action() const;
        [[nodiscard]] bool has_match_conditions() const;
        // The conditions sing-box ORs together; every other one has to match as well.
        static const QStringList& destination_attributes();
        [[nodiscard]] bool names_destination() const;
        // Names a rule-set from a link, so nothing here can tell what it holds.
        [[nodiscard]] bool has_downloaded_list() const;
        // Changes the traffic it lets through: another target, TLS fragment or TLS spoof. The core refuses a route-options rule without one.
        [[nodiscard]] bool sets_route_option() const;
        // Takes all traffic to the destinations it names and leaves it as it is: no other condition, no route option, no downloaded list, and not inverted.
        [[nodiscard]] bool matches_by_destination_only() const;
        // One list item or scalar value of attr, on its own; the outbound and cross-field rules are validate()'s.
        [[nodiscard]] static RuleIssue check_value(const QString& attr, const QString& value);
        // Every problem the core would refuse at start, or that leaves the rule not doing what it says.
        [[nodiscard]] QList<RuleIssue> validate() const;
        // The (attr, related, severity) shapes validate() reports cross-field problems in.
        [[nodiscard]] static QList<RuleIssue> cross_checks();
    };

    // action and outbound have no member: their values are read and written by hand.
    struct RouteRuleAttribute {
        enum Flag { Match = 1, NotOnDarwin = 4 };
        // How get_rule_json writes a set value; Plain writes a flag as true, text trimmed and a list's non-blank items.
        enum class Json { Plain, Number, PositiveNumber, Numbers, RuleSets, ByHand };

        QString name;
        std::variant<std::monostate, QString RouteRule::*, QStringList RouteRule::*, bool RouteRule::*> member;
        inputType input = text;
        int flags = 0;
        QStringList scope;
        // Holds text, a JSON array or 0/1, by the member's type; null when not persisted.
        const char* column = nullptr;
        Json json = Json::Plain;
        // get_rule_json writes it only alongside this key.
        QString needs;
        // When a text value is at its default; isEmpty() when null.
        bool (*unset)(const QString& value) = nullptr;
        QStringList (*values)() = nullptr;
        // Null accepts just the values, or anything without those.
        QString (*check)(const QString& value, Validation::Severity* severity) = nullptr;

        template<typename T>
        [[nodiscard]] T* field(RouteRule& rule) const {
            const auto ptr = std::get_if<T RouteRule::*>(&member);
            return ptr != nullptr ? &(rule.*(*ptr)) : nullptr;
        }
        template<typename T>
        [[nodiscard]] const T* field(const RouteRule& rule) const {
            const auto ptr = std::get_if<T RouteRule::*>(&member);
            return ptr != nullptr ? &(rule.*(*ptr)) : nullptr;
        }
    };

    // One "prefix:value" line type of the quick lists.
    struct SimplePrefix {
        const char* prefix;
        const char* attr;
        QList<QString> RouteRule::* values;
        SimpleKind kind = SimpleKind::Address;
        // sing-box lowercases the host before matching but takes these values as written, so a capital letter would never match.
        bool lowercase = false;
    };

    inline constexpr SimplePrefix simplePrefixes[] = {
        {"domain", "domain", &RouteRule::domain, SimpleKind::Address, true},
        {"suffix", "domain_suffix", &RouteRule::domain_suffix, SimpleKind::Address, true},
        {"keyword", "domain_keyword", &RouteRule::domain_keyword, SimpleKind::Address, true},
        // Left as written: lowercasing a pattern can change it (\D is not \d).
        {"regex", "domain_regex", &RouteRule::domain_regex},
        {"ruleset", "rule_set", &RouteRule::rule_set},
        {"ip", "ip_cidr", &RouteRule::ip_cidr},
        {"processName", "process_name", &RouteRule::process_name, SimpleKind::ProcessName},
        {"processPath", "process_path", &RouteRule::process_path, SimpleKind::ProcessPath},
    };

    // A "prefix:value" line with the value as its rule stores it; prefix is null when the line starts with none.
    struct SimpleLine {
        const SimplePrefix* prefix = nullptr;
        QString value;
        [[nodiscard]] QString text() const { return prefix != nullptr ? QString::fromLatin1(prefix->prefix) + QLatin1Char(':') + value : QString(); }
    };
    SimpleLine parseSimpleLine(const QString& line);
} // namespace Configs
