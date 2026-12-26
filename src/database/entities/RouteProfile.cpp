#include <QCoreApplication>
#include <QHash>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrlQuery>
#include "include/database/entities/RouteProfile.h"
#include <iostream>
#include <limits>
#include <optional>

#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/OutboundFactory.h"
#include "include/configs/common/utils.h"
#include "include/configs/generate.h"
#include "include/global/Configs.hpp"
#include "include/global/RunningProfiles.hpp"

#include <algorithm>

namespace Configs {
    bool isOutboundIDValid(int id) {
        switch (id) {
            case -1:
            case -2:
                return true;
            default:
                return Configs::dataManager->profilesRepo->GetProfile(id) != nullptr;
        }
    }

    int getOutboundID(const QString& name) {
        if (name == "proxy") return -1;
        if (name == "direct") return -2;
        if (name == "block") return blockID;
        if (name == "warp-bypass") return warpBypassID;
        if (const auto &profile = Configs::dataManager->profilesRepo->GetProfileByName(name)) return profile->id;

        return INVALID_ID;
    }

    // A numeric tag is a reference in object form, {"tag": 5, "exit_node": ...}; sing-box's own tags are strings.
    static bool isRawOutboundId(const QString& key, const QJsonValue& value) {
        return value.isDouble() && (key == "outbound" || key == "final" || key == "tag");
    }

    static void collectRawOutboundIdsRec(const QJsonValue& node, QList<int>& out) {
        if (node.isObject()) {
            const QJsonObject o = node.toObject();
            for (auto it = o.begin(); it != o.end(); ++it) {
                if (isRawOutboundId(it.key(), it.value())) {
                    const int id = it.value().toInt();
                    if (!out.contains(id)) out.append(id);
                } else {
                    collectRawOutboundIdsRec(it.value(), out);
                }
            }
        } else if (node.isArray()) {
            for (const auto& e : node.toArray()) collectRawOutboundIdsRec(e, out);
        }
    }

    QList<int> RouteProfile::CollectRawOutboundIds(const QJsonObject& route) {
        QList<int> out;
        collectRawOutboundIdsRec(route, out);
        return out;
    }

    static QJsonValue translateRawOutboundsRec(const QJsonValue& node, const std::map<int, QString>& outboundMap) {
        if (node.isObject()) {
            const QJsonObject o = node.toObject();
            QJsonObject res;
            for (auto it = o.begin(); it != o.end(); ++it) {
                if (isRawOutboundId(it.key(), it.value())) {
                    const int id = it.value().toInt();
                    auto found = outboundMap.find(id);
                    res[it.key()] = found != outboundMap.end() ? QJsonValue(found->second) : QJsonValue("proxy");
                } else {
                    res[it.key()] = translateRawOutboundsRec(it.value(), outboundMap);
                }
            }
            return res;
        }
        if (node.isArray()) {
            QJsonArray res;
            for (const auto& e : node.toArray()) res.append(translateRawOutboundsRec(e, outboundMap));
            return res;
        }
        return node;
    }

    QJsonObject RouteProfile::TranslateRawOutbounds(const QJsonObject& route, const std::map<int, QString>& outboundMap) {
        return translateRawOutboundsRec(route, outboundMap).toObject();
    }

    static QJsonValue remapRawOutboundsByNameRec(const QJsonValue& node, const QJsonObject& names, QString* warnings) {
        if (node.isObject()) {
            const QJsonObject o = node.toObject();
            QJsonObject res;
            for (auto it = o.begin(); it != o.end(); ++it) {
                if (isRawOutboundId(it.key(), it.value())) {
                    const int id = it.value().toInt();
                    if (id < 0) { res[it.key()] = id; continue; }
                    const QString nm = names.value(QString::number(id)).toString();
                    std::shared_ptr<Profile> local;
                    if (!nm.isEmpty()) local = Configs::dataManager->profilesRepo->GetProfileByName(nm);
                    if (local) {
                        res[it.key()] = local->id;
                    } else {
                        res[it.key()] = static_cast<int>(proxyID);
                        if (warnings) warnings->append(QString("outbound \"%1\" not found, using proxy\n").arg(nm.isEmpty() ? QString::number(id) : nm));
                    }
                } else {
                    res[it.key()] = remapRawOutboundsByNameRec(it.value(), names, warnings);
                }
            }
            return res;
        }
        if (node.isArray()) {
            QJsonArray res;
            for (const auto& e : node.toArray()) res.append(remapRawOutboundsByNameRec(e, names, warnings));
            return res;
        }
        return node;
    }

    static QJsonObject remapRawOutboundsByName(const QJsonObject& route, const QJsonObject& names, QString* warnings) {
        return remapRawOutboundsByNameRec(route, names, warnings).toObject();
    }

    std::shared_ptr<RouteRule> RouteProfile::NewSimpleRule(ruleType type) {
        const auto* simple = simpleTypeOf(type);
        if (simple == nullptr) return nullptr;
        auto rule = std::make_shared<RouteRule>();
        rule->type = type;
        rule->name = simple->name;
        if (simple->action == block) rule->action = "reject";
        else if (simple->action == proxy) rule->outboundID = proxyID;
        else if (simple->action == warpBypass) rule->outboundID = warpBypassID;
        return rule;
    }

    RouteProfile::RouteProfile(const RouteProfile& other) {
        id = other.id;
        name = QString(other.name);
        for (const auto& item: other.Rules) {
            Rules.push_back(std::make_shared<RouteRule>(*item));
        }
        defaultOutboundID = other.defaultOutboundID;
        isRaw = other.isRaw;
        rawRoute = other.rawRoute;
        preventModifications = other.preventModifications;
        isRemote = other.isRemote;
        remoteURL = other.remoteURL;
        autoUpdate = other.autoUpdate;
        remoteLastUpdate = other.remoteLastUpdate;
        source_gid = other.source_gid;
        endpointProfileIDs = other.endpointProfileIDs;
        innerHopEndpointIDs = other.innerHopEndpointIDs;
        customDns = other.customDns;
        dns = other.dns;
    }

    bool RouteProfile::SameRouting(const RouteProfile& other) const {
        // Older versions stored a route to block or dns_out as the reject or hijack-dns rule it is built as.
        const auto sameRule = [](const std::shared_ptr<RouteRule>& mine, const std::shared_ptr<RouteRule>& theirs) {
            auto a = *mine;
            auto b = *theirs;
            a.action = a.effective_action();
            b.action = b.effective_action();
            return a == b;
        };
        return defaultOutboundID == other.defaultOutboundID && isRaw == other.isRaw && rawRoute == other.rawRoute &&
               preventModifications == other.preventModifications && endpointProfileIDs == other.endpointProfileIDs &&
               innerHopEndpointIDs == other.innerHopEndpointIDs && ActiveDns() == other.ActiveDns() &&
               std::equal(Rules.cbegin(), Rules.cend(), other.Rules.cbegin(), other.Rules.cend(), sameRule);
    }

    RouteDns RouteDns::Global() {
        const auto& settings = *Configs::dataManager->settingsRepo;
        RouteDns res;
        res.remote_dns = settings.remote_dns;
        res.remote_dns_disable_ipv6 = settings.remote_dns_disable_ipv6;
        res.direct_dns = settings.direct_dns;
        res.direct_dns_disable_ipv6 = settings.direct_dns_disable_ipv6;
        res.dns_final_out = settings.dns_final_out;
        res.enable_dns_routing = settings.enable_dns_routing;
        res.fake_dns = settings.fake_dns;
        res.fakeip_disable_ipv6 = settings.fakeip_disable_ipv6;
        return res;
    }

    RouteDns RouteDns::Current(bool* own) {
        return OfRoute(ActiveRouteId(), own);
    }

    RouteDns RouteDns::OfRoute(int routeId, bool* own) {
        const auto custom = Configs::dataManager->routesRepo->GetCustomDns(routeId);
        if (own) *own = custom.has_value();
        return custom ? *custom : Global();
    }

    QJsonObject RouteDns::ToJson() const {
        QJsonObject res{
            {"remote_dns", remote_dns},
            {"remote_dns_disable_ipv6", remote_dns_disable_ipv6},
            {"direct_dns", direct_dns},
            {"direct_dns_disable_ipv6", direct_dns_disable_ipv6},
            {"enable_dns_routing", enable_dns_routing},
            {"fake_dns", fake_dns},
            {"fakeip_disable_ipv6", fakeip_disable_ipv6},
        };
        // Older versions refuse "auto" but read a missing key as remote.
        if (dns_final_out != "auto") res["dns_final_out"] = dns_final_out;
        return res;
    }

    RouteDns RouteDns::FromJson(const QJsonObject& obj) {
        RouteDns res;
        res.remote_dns = obj.value("remote_dns").toString(res.remote_dns).trimmed();
        res.remote_dns_disable_ipv6 = obj.value("remote_dns_disable_ipv6").toBool(res.remote_dns_disable_ipv6);
        res.direct_dns = obj.value("direct_dns").toString(res.direct_dns).trimmed();
        res.direct_dns_disable_ipv6 = obj.value("direct_dns_disable_ipv6").toBool(res.direct_dns_disable_ipv6);
        res.dns_final_out = obj.value("dns_final_out").toString(res.dns_final_out);
        res.enable_dns_routing = obj.value("enable_dns_routing").toBool(res.enable_dns_routing);
        res.fake_dns = obj.value("fake_dns").toBool(res.fake_dns);
        res.fakeip_disable_ipv6 = obj.value("fakeip_disable_ipv6").toBool(res.fakeip_disable_ipv6);
        return res;
    }

    QString RouteDns::Problem() const {
        if (const auto why = DnsAddressListProblem(remote_dns); !why.isEmpty())
            return QCoreApplication::translate("Validation", "Remote DNS \"%1\": %2").arg(remote_dns, why);
        if (const auto why = DnsAddressListProblem(direct_dns); !why.isEmpty())
            return QCoreApplication::translate("Validation", "Direct DNS \"%1\": %2").arg(direct_dns, why);
        if (dns_final_out != "auto" && dns_final_out != "remote" && dns_final_out != "direct")
            return QCoreApplication::translate("Validation", "The default DNS server must be auto, remote or direct, not \"%1\".").arg(dns_final_out);
        return {};
    }

    static void appendWarning(QString* warnings, const QString& msg) {
        if (warnings) warnings->append(msg + "\n");
    }

    static void routeProfileAdoptDns(RouteProfile& profile, const QJsonObject& root, QString* warnings) {
        if (!root.value("dns").isObject()) return;
        const auto dns = RouteDns::FromJson(root.value("dns").toObject());
        if (const auto problem = dns.Problem(); !problem.isEmpty()) {
            appendWarning(warnings, QCoreApplication::translate("Validation", "The profile's own DNS settings were dropped, so it uses the global ones: %1").arg(problem));
            return;
        }
        profile.customDns = true;
        profile.dns = dns;
    }

    // toString() is "" for a number, and the writer emits ports, ip_version and override_port as numbers.
    static QString jsonScalarText(const QJsonValue& val) {
        if (!val.isDouble()) return val.toString();
        const qint64 whole = val.toInteger();
        return static_cast<double>(whole) == val.toDouble() ? QString::number(whole) : QString::number(val.toDouble());
    }

    // Every attribute whatever the OS, the rule's own fields, and the older names RouteRule::set_field_value still stores.
    static bool isStorableRuleKey(const QString& key) {
        static const QSet<QString> keys = [] {
            QSet<QString> all = {"name", "type", "disabled", "sniffers", "reject_method", "tls_record_fragment"};
            for (const auto& attr: RouteRule::attribute_table()) all << attr.name;
            return all;
        }();
        return keys.contains(key);
    }

    // Objects and null carry no value a rule field can hold.
    static std::optional<QString> routeProfileScalarText(const QJsonValue& val) {
        if (val.isBool()) return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (val.isString() || val.isDouble()) return jsonScalarText(val);
        return std::nullopt;
    }

    static QString routeProfileIssueText(const RuleIssue& issue) {
        if (issue.value.isEmpty()) return QCoreApplication::translate("Validation", "%1: %2").arg(issue.attr, issue.message);
        const QString value = issue.value.size() > 60 ? issue.value.left(59) + QChar(0x2026) : issue.value;
        return QCoreApplication::translate("Validation", "%1 (\"%2\"): %3").arg(issue.attr, value, issue.message);
    }

    // A bad condition drops the rule, which would otherwise match more; a bad option is cleared to the core's default.
    static bool routeProfileCheckImportedRule(RouteRule& rule, const QString& label, QString* warnings) {
        // Each pass repairs one error, and every repair removes it.
        for (int pass = 0; pass < 64; ++pass) {
            const auto issues = rule.validate();
            const auto error = std::find_if(issues.cbegin(), issues.cend(),
                                            [](const RuleIssue& issue) { return issue.severity == Validation::Severity::Error; });
            if (error == issues.cend()) {
                for (const auto& issue: issues)
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": %2").arg(label, routeProfileIssueText(issue)));
                return true;
            }
            // Without invert one item less only narrows the rule; a custom rule whose condition loses every item would match more.
            if (!rule.invert && RouteRule::is_list_attribute(error->attr) && !error->value.isEmpty()) {
                QStringList kept;
                QList<RuleIssue> removed;
                for (const auto& item: rule.get_current_value_string(error->attr)) {
                    const auto issue = RouteRule::check_value(error->attr, item);
                    if (issue.message.isEmpty() || issue.severity != Validation::Severity::Error) kept << item;
                    else removed << issue;
                }
                if (kept.isEmpty() && rule.type == custom && RouteRule::is_match_attribute(error->attr)) {
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\" was dropped: %2").arg(label, routeProfileIssueText(*error)));
                    return false;
                }
                for (const auto& issue: removed)
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": removed the item %2").arg(label, routeProfileIssueText(issue)));
                rule.set_field_value(error->attr, kept);
                continue;
            }
            if (error->attr == "action" || RouteRule::is_match_attribute(error->attr)) {
                appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\" was dropped: %2").arg(label, routeProfileIssueText(*error)));
                return false;
            }
            if (error->attr == "outbound") {
                rule.outboundID = proxyID;
                appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\" now uses the proxy outbound: %2").arg(label, error->message));
            } else {
                rule.clear_attribute_value(error->attr);
                appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": %2 was cleared: %3").arg(label, error->attr, error->message));
            }
        }
        return false;
    }

    // name/type are schema-only keys: skipped here, applied by the caller.
    // A key that cannot be stored drops the whole rule (nullptr): without that condition it would match more.
    // position is the rule's 1-based place in its array, naming a rule that has no name.
    static std::shared_ptr<RouteRule> parse_rule_object(const QJsonObject& obj, int position, QString* warnings) {
        const QString nm = obj.value("name").toString();
        const QString label = nm.isEmpty() ? QString("#%1").arg(position) : nm;
        for (const auto& key: obj.keys()) {
            if (isStorableRuleKey(key)) continue;
            appendWarning(warnings, QString("rule \"%1\" dropped: unsupported field \"%2\"").arg(label, key));
            return nullptr;
        }
        const auto type = tokenToRuleType(obj.value("type").toString());
        auto rule = std::make_shared<RouteRule>();
        rule->type = type;
        // A quick-list rule that names no outbound does what its list says, unless it names another action.
        const auto list = obj.contains("outbound") ? nullptr : RouteProfile::NewSimpleRule(type);
        if (list != nullptr) rule->action = list->action;
        if (obj.value("tls_fragment").toBool() && obj.value("tls_record_fragment").toBool()) {
            appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": tls_fragment and tls_record_fragment cannot both be on, so tls_record_fragment was ignored.").arg(label));
        }
        for (const auto& key: obj.keys()) {
            if (key == "name" || key == "type") continue;
            auto val = obj.value(key);
            if (key == "disabled") {
                rule->disabled = val.toBool();
                continue;
            }
            if (key == "outbound") {
                if (val.isDouble()) {
                    const int id = val.toInt();
                    if (isOutboundIDValid(id)) {
                        rule->outboundID = id;
                    } else {
                        appendWarning(warnings, QString("outbound id %1 not found, using proxy").arg(id));
                        rule->outboundID = proxyID;
                    }
                } else if (val.isString()) {
                    const int id = getOutboundID(val.toString());
                    if (id != INVALID_ID) {
                        rule->outboundID = id;
                    } else {
                        appendWarning(warnings, QString("outbound \"%1\" not found, using proxy").arg(val.toString()));
                        rule->outboundID = proxyID;
                    }
                } else {
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": the outbound is neither a profile name nor an id, so it uses proxy.").arg(label));
                    rule->outboundID = proxyID;
                }
                continue;
            }
            QStringList items;
            bool unusable = false;
            if (val.isArray()) {
                for (const auto& item: val.toArray()) {
                    const auto text = routeProfileScalarText(item);
                    if (!text) {
                        unusable = true;
                        break;
                    }
                    items << *text;
                }
            } else if (const auto text = routeProfileScalarText(val)) {
                items << *text;
            } else {
                unusable = true;
            }
            if (unusable) {
                if (RouteRule::is_match_attribute(key)) {
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\" was dropped: %2 holds something other than text, numbers or booleans.").arg(label, key));
                    return nullptr;
                }
                appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": %2 holds something other than text, numbers or booleans, so it was ignored.").arg(label, key));
                continue;
            }
            if (items.size() > 1 && !RouteRule::is_list_attribute(key)) {
                appendWarning(warnings, QCoreApplication::translate("Validation", "Rule \"%1\": %2 takes one value, so only \"%3\" was kept.").arg(label, key, items.first()));
            }
            rule->set_field_value(key, items);
        }
        if (list != nullptr && RouteRule::action_scope("outbound").contains(rule->action)) rule->outboundID = list->outboundID;
        if (rule->type == endpointPreferredBy) return rule;
        if (!routeProfileCheckImportedRule(*rule, label, warnings)) return nullptr;
        return rule;
    }

    QList<std::shared_ptr<RouteRule>> RouteProfile::parseJsonArray(const QJsonArray& arr, QString* parseError, QString* warnings) {
        if (arr.empty()) {
            parseError->append("Input is not a valid json array");
            return {};
        }

        auto rules = QList<std::shared_ptr<RouteRule>>();
        QString ruleWarnings;
        auto ruleID = 1;
        int position = 0;
        for (const auto& item: arr) {
            if (!item.isObject()) {
                parseError->append(QString("expected array of json objects but have member of type '%1'").arg(item.type()));
                return {};
            }
            const QJsonObject ro = item.toObject();
            auto rule = parse_rule_object(ro, ++position, &ruleWarnings);
            if (!rule) continue;
            const QString nm = ro.value("name").toString();
            rule->name = nm.isEmpty() ? ("imported rule #" + Int2String(ruleID++)) : nm;
            rules << rule;
        }
        // An array is nothing but its rules, so losing them all fails like an empty one (ruleWarnings then holds only drops).
        if (rules.isEmpty()) {
            parseError->append("No rule in the array can be imported:\n" + ruleWarnings.trimmed());
            return {};
        }
        if (warnings) warnings->append(ruleWarnings);

        return rules;
    }

    // The repo hands back the live profile, so strip a round-tripped clone of it instead.
    static QJsonObject routeProfileStrippedConfig(const std::shared_ptr<Profile>& ent) {
        const std::shared_ptr<outbound> clone(NewOutboundByType(ent->type));
        if (clone->invalid) return {};
        clone->ParseFromJson(ent->outbound->ExportToJson());
        clone->StripCredentials();
        return clone->ExportToJson();
    }

    // A chain also carries its hops in `list` order, so hops[i] describes config["list"][i].
    static QJsonObject routeProfileEndpointToJson(int id, bool innerHops, QString* warnings) {
        const auto ent = Configs::dataManager->profilesRepo->GetProfile(id);
        if (ent == nullptr || ent->outbound == nullptr) {
            appendWarning(warnings, QString("endpoint profile id %1 no longer exists, not shared").arg(id));
            return {};
        }
        const QString label = ent->outbound->DisplayTypeAndName();
        QList<std::shared_ptr<Profile>> hops;
        if (const auto ch = ent->Chain(); ch != nullptr) {
            for (const int hopID: ch->list) {
                if (auto hop = Configs::dataManager->profilesRepo->GetProfile(hopID);
                    hop != nullptr && hop->outbound != nullptr) hops << hop;
            }
            if (hops.isEmpty() || hops.size() != ch->list.size()) {
                appendWarning(warnings, QString("endpoint %1 has missing hops, not shared").arg(label));
                return {};
            }
        }
        auto strippable = [](const std::shared_ptr<Profile>& p) {
            return p->outbound->SupportsCredentialStrip();
        };
        if (!strippable(ent) || !std::all_of(hops.begin(), hops.end(), strippable)) {
            appendWarning(warnings, QString("endpoint %1 uses a protocol whose credentials cannot be cleared, not shared").arg(label));
            return {};
        }

        QJsonObject entry;
        entry["id"] = id;
        entry["config"] = routeProfileStrippedConfig(ent);
        if (!hops.isEmpty()) {
            QJsonArray hopArr;
            for (const auto& hop: hops) {
                hopArr.append(QJsonObject{{"id", hop->id}, {"config", routeProfileStrippedConfig(hop)}});
            }
            entry["hops"] = hopArr;
            if (innerHops) entry["inner_hops"] = true;
        }
        return entry;
    }

    static QJsonArray routeProfileEndpointsToJson(const QList<int>& ids, const QList<int>& innerHopIDs, QString* warnings) {
        QJsonArray arr;
        for (const int id: ids) {
            if (auto entry = routeProfileEndpointToJson(id, innerHopIDs.contains(id), warnings); !entry.isEmpty()) arr.append(entry);
        }
        return arr;
    }

    // A shared endpoint arrives without its credentials, so none count here, and neither does the name.
    static QByteArray routeProfileIdentityKey(const std::shared_ptr<Profile>& ent) {
        if (!ent->outbound->SupportsCredentialStrip()) return ent->IdentityKey();
        auto config = routeProfileStrippedConfig(ent);
        config.remove("tag");
        const auto bare = ProfilesRepo::NewProfile(ent->type);
        bare->outbound->ParseFromJson(config);
        return bare->IdentityKey();
    }

    static int routeProfileMatchLocal(const std::shared_ptr<Profile>& candidate) {
        const auto key = routeProfileIdentityKey(candidate);
        for (const int id: Configs::dataManager->profilesRepo->GetProfileIdsByType(candidate->type)) {
            const auto ent = Configs::dataManager->profilesRepo->GetProfile(id);
            if (ent == nullptr || ent->outbound == nullptr) continue;
            if (routeProfileIdentityKey(ent) == key) return id;
        }
        return -1;
    }

    // Without a group it creates none: a config it would create gets a placeholder id above any real one, and a repeat the same id, as materializing would match it to the first.
    struct RouteProfileAdoption {
        int gid = -1;
        int created = 0;
        QHash<QByteArray, int> placeholders;

        int placeholderFor(const QByteArray& identityKey) {
            if (!placeholders.contains(identityKey)) {
                placeholders.insert(identityKey, std::numeric_limits<int>::max() - created);
                ++created;
            }
            return placeholders.value(identityKey);
        }

        [[nodiscard]] bool isPlaceholder(int id) const {
            return gid < 0 && id > std::numeric_limits<int>::max() - created;
        }
    };

    // Errors that StripCredentials causes on the sharer's side: the material it cleared is missing, so these ask to re-enter it.
    static bool routeProfileStrippedSecret(const QString& type, const Validation::Issue& issue) {
        if (type == "openvpn") {
            // The wrap type's own enum check reports on this field too, and that one is a real error.
            if (issue.field == "tls.control_wrap.type") return Validation::OneOf(issue.value, {"tls_auth", "tls_crypt", "tls_crypt_v2"}).isEmpty();
            return issue.field == "static_key" || issue.field == "tls.certificate" || issue.field == "tls.client_certificate";
        }
        if (type == "openconnect") return issue.field == "tls.client_certificate" || issue.field == "tls.mca_certificate";
        if (type == "ikev2") {
            static const QStringList stripped = {"pre_shared_key", "username", "password", "client_key", "eap_tls.client_key"};
            return stripped.contains(issue.field);
        }
        if (type == "sstp") {
            // auth_methods: a restricted list can need the credentials that were cleared.
            static const QStringList stripped = {"username", "password", "auth_methods", "eap_tls.client_key", "tls.client_key"};
            return stripped.contains(issue.field);
        }
        return false;
    }

    // hopMap rewrites a chain's machine-local hop ids onto the ones created here.
    static int routeProfileAdoptConfig(const QJsonObject& config, QString* warnings, const QMap<int, int>* hopMap, RouteProfileAdoption& adoption) {
        const auto type = config.value("type").toString();
        // Only a top-level chain gets its hop ids remapped onto profiles created here.
        if (const auto refusal = RefusedForeignType(type); !refusal.isEmpty() && (type != "chain" || hopMap == nullptr)) {
            appendWarning(warnings, refusal);
            return -1;
        }
        auto ent = ProfilesRepo::NewProfile(type);
        if (ent == nullptr || ent->outbound == nullptr || ent->outbound->invalid) {
            appendWarning(warnings, QString("shared endpoint uses unknown protocol \"%1\", dropped").arg(type));
            return -1;
        }
        Validation::Issues issues;
        bool parsed = false;
        {
            Configs::ParseDiag::Scope scope;
            parsed = ent->outbound->ParseFromJson(config);
            issues << scope.take();
        }
        if (!parsed) {
            if (!Validation::HasError(issues))
                issues << Validation::Issue{Validation::Severity::Error, {}, QCoreApplication::translate("Validation", "Could not be parsed."), {}};
        } else {
            ent->outbound->StripForeignState(issues);
            Validation::Issues model;
            ent->outbound->Validate(model);
            for (auto& issue: model) {
                if (issue.severity == Validation::Severity::Error && routeProfileStrippedSecret(type, issue)) {
                    issue.severity = Validation::Severity::Warning;
                    issue.message = QCoreApplication::translate("Validation", "%1 Shared endpoints arrive without their keys and passwords.").arg(issue.message);
                }
                issues << issue;
            }
        }
        const bool refused = Validation::HasError(issues);
        if (const auto ch = ent->Chain(); ch != nullptr && !refused) {
            QList<int> mapped;
            for (const int hopID: ch->list) {
                if (hopMap == nullptr || !hopMap->contains(hopID)) return -1;
                mapped << hopMap->value(hopID);
            }
            ch->list = mapped;
        }
        if (const int existing = refused ? -1 : routeProfileMatchLocal(ent); existing >= 0) return existing;
        for (const auto& issue: issues) {
            const auto message = issue.severity == Validation::Severity::Error
                ? QCoreApplication::translate("Validation", "The shared endpoint %1 was not imported: %2")
                : QCoreApplication::translate("Validation", "The shared endpoint %1 was imported with a warning: %2");
            const auto text = issue.field.isEmpty() ? issue.message : QCoreApplication::translate("Validation", "%1: %2").arg(issue.field, issue.message);
            appendWarning(warnings, message.arg(ent->outbound->DisplayTypeAndName(), text));
        }
        if (refused) return -1;
        if (adoption.gid < 0) return adoption.placeholderFor(routeProfileIdentityKey(ent));
        if (!Configs::dataManager->profilesRepo->AddProfile(ent, adoption.gid)) {
            appendWarning(warnings, QString("could not create endpoint profile \"%1\"").arg(ent->outbound->DisplayName()));
            return -1;
        }
        ++adoption.created;
        appendWarning(warnings, QString("created endpoint profile %1").arg(ent->outbound->DisplayTypeAndName()));
        return ent->id;
    }

    static int routeProfileAdoptEndpoint(const QJsonObject& entry, QString* warnings, RouteProfileAdoption& adoption, QMap<int, int>* outHopMap = nullptr) {
        QMap<int, int> hopMap;
        for (const auto& item: entry.value("hops").toArray()) {
            const QJsonObject hop = item.toObject();
            const int original = hop.value("id").toInt(INVALID_ID);
            const int local = original == INVALID_ID ? -1 : routeProfileAdoptConfig(hop.value("config").toObject(), warnings, nullptr, adoption);
            if (local < 0) {
                appendWarning(warnings, "a shared endpoint chain has an unusable hop, dropped");
                return -1;
            }
            hopMap[original] = local;
        }
        if (outHopMap != nullptr) *outHopMap = hopMap;
        return routeProfileAdoptConfig(entry.value("config").toObject(), warnings, &hopMap, adoption);
    }

    // *idMap is original id -> local id, hops included, so the paired rules can be remapped. Without adoption, shared endpoints are left out.
    static QList<int> routeProfileEndpointsFromJson(const QJsonArray& arr, QString* warnings, RouteProfileAdoption* adoption,
                                                   QMap<int, int>* idMap, QList<int>* innerHopIDs) {
        QList<int> ids;
        for (const auto& item: arr) {
            int originalID = INVALID_ID;
            int localID = -1;
            bool innerHops = false;
            QMap<int, int> hopMap;
            if (item.isDouble()) {
                originalID = item.toInt(INVALID_ID);
                localID = originalID;
            } else if (item.isObject()) {
                const QJsonObject entry = item.toObject();
                originalID = entry.value("id").toInt(INVALID_ID);
                innerHops = entry.value("inner_hops").toBool();
                if (adoption == nullptr) continue;
                if (originalID != INVALID_ID) localID = routeProfileAdoptEndpoint(entry, warnings, *adoption, &hopMap);
                if (adoption->isPlaceholder(localID)) continue;
            }
            if (originalID == INVALID_ID || localID < 0 || ids.contains(localID)) continue;
            const auto profile = Configs::dataManager->profilesRepo->GetProfile(localID);
            if (!CanBeAuxEndpoint(profile)) {
                appendWarning(warnings, QString("endpoint profile id %1 not usable here, dropped").arg(originalID));
                continue;
            }
            ids << localID;
            if (innerHops && innerHopIDs != nullptr) *innerHopIDs << localID;
            if (idMap) {
                (*idMap)[originalID] = localID;
                for (auto it = hopMap.cbegin(); it != hopMap.cend(); ++it) (*idMap)[it.key()] = it.value();
            }
        }
        return ids;
    }

    QJsonObject RouteProfile::ToShareObject(QString* warnings) const {
        QJsonObject root;
        root["kind"] = "throne-route-profile";
        root["v"] = 1;
        root["name"] = name;
        if (const auto active = ActiveDns()) root["dns"] = active->ToJson();
        QJsonArray endpointsArr;
        if (!endpointProfileIDs.isEmpty()) {
            endpointsArr = routeProfileEndpointsToJson(endpointProfileIDs, innerHopEndpointIDs, warnings);
            if (!endpointsArr.isEmpty()) root["endpoints"] = endpointsArr;
        }
        if (isRaw) {
            root["raw"] = true;
            root["prevent_modifications"] = preventModifications;
            const auto routeObj = QString2QJsonObject(rawRoute);
            root["route"] = routeObj;
            // id -> name of the referenced server profiles, so the importer can re-resolve them on another machine.
            QJsonObject names;
            for (const int oid : CollectRawOutboundIds(routeObj)) {
                if (oid < 0) continue; // predefined outbounds (proxy/direct/warp-bypass) are stable
                if (auto p = Configs::dataManager->profilesRepo->GetProfile(oid))
                    names[QString::number(oid)] = p->name;
            }
            root["outbound_names"] = names;
            return root;
        }
        root["default_outbound"] = outboundIDToString(defaultOutboundID);
        QSet<int> sharedEndpoints;
        for (const auto& entry: endpointsArr) {
            const QJsonObject obj = entry.toObject();
            sharedEndpoints << obj.value("id").toInt(INVALID_ID);
            // The inner hops travel with the entry, so their rules may travel too.
            if (!obj.value("inner_hops").toBool()) continue;
            for (const auto& hop: obj.value("hops").toArray()) sharedEndpoints << hop.toObject().value("id").toInt(INVALID_ID);
        }
        QJsonArray rulesArr;
        for (const auto& rule: Rules) {
            if (rule->type != custom && rule->isEmpty()) continue;
            // a rule and its endpoint drop or survive together
            if (rule->type == endpointPreferredBy && !sharedEndpoints.contains(rule->outboundID)) continue;
            auto obj = rule->to_share_json();
            if (obj.isEmpty()) continue;
            rulesArr.append(obj);
        }
        root["rules"] = rulesArr;
        return root;
    }

    QString RouteProfile::ToShareLink(QString* warnings) const {
        const auto json = QJsonDocument(ToShareObject(warnings)).toJson(QJsonDocument::Compact);
        const auto b64 = json.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        return QStringLiteral("throne://route/") + QString::fromLatin1(b64);
    }

    std::shared_ptr<RouteProfile> RouteProfile::FromShareInput(const QString& input, QString* fatalError, QString* warnings, bool* wasOldArray,
                                                               int endpointGroup, int* newEndpointProfiles) {
        if (wasOldArray) *wasOldArray = false;
        if (newEndpointProfiles) *newEndpointProfiles = 0;
        QString text = input.trimmed();
        if (text.isEmpty()) {
            fatalError->append("Empty input");
            return nullptr;
        }

        if (text.startsWith("throne://route/", Qt::CaseInsensitive)) {
            const QUrl u(text);
            if (!u.isValid()) {
                fatalError->append("Deep link is invalid");
                return nullptr;
            }
            text = u.path().mid(1);
            if (text.isEmpty()) {
                fatalError->append("Deep link has no data");
                return nullptr;
            }
        }

        QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
        if (doc.isNull()) {
            doc = QJsonDocument::fromJson(QByteArray::fromBase64(text.toUtf8(), QByteArray::Base64UrlEncoding));
            if (doc.isNull())
                doc = QJsonDocument::fromJson(QByteArray::fromBase64(text.toUtf8()));
        }
        if (doc.isNull()) {
            fatalError->append("Input is not valid JSON, base64, or a Throne route link");
            return nullptr;
        }

        if (doc.isObject()) {
            const QJsonObject root = doc.object();
            if (root.value("kind").toString() != QStringLiteral("throne-route-profile")) {
                fatalError->append("Unrecognized route object");
                return nullptr;
            }
            RouteProfileAdoption adoption{.gid = endpointGroup};
            RouteProfileAdoption* const endpointAdoption = endpointGroup >= 0 || newEndpointProfiles != nullptr ? &adoption : nullptr;
            if (root.value("raw").toBool()) {
                auto profile = std::make_shared<RouteProfile>();
                profile->id = -1;
                profile->isRaw = true;
                profile->name = root.value("name").toString();
                profile->preventModifications = root.value("prevent_modifications").toBool();
                profile->endpointProfileIDs = routeProfileEndpointsFromJson(root.value("endpoints").toArray(), warnings, endpointAdoption, nullptr, &profile->innerHopEndpointIDs);
                if (newEndpointProfiles) *newEndpointProfiles = adoption.created;
                QJsonObject routeObj = root.value("route").toObject();
                routeObj = remapRawOutboundsByName(routeObj, root.value("outbound_names").toObject(), warnings);
                profile->rawRoute = QJsonObject2QString(routeObj, false);
                routeProfileAdoptDns(*profile, root, warnings);
                return profile;
            }
            auto profile = std::make_shared<RouteProfile>();
            profile->id = -1;
            profile->name = root.value("name").toString();
            const QString defaultOutbound = root.value("default_outbound").toString();
            profile->defaultOutboundID = stringToOutboundID(defaultOutbound);
            if (!defaultOutbound.isEmpty() && outboundIDToString(profile->defaultOutboundID) != defaultOutbound) {
                appendWarning(warnings, QCoreApplication::translate("Validation", "The default outbound \"%1\" is unknown, so proxy is used.").arg(defaultOutbound));
            }
            QMap<int, int> endpointIDMap;
            profile->endpointProfileIDs = routeProfileEndpointsFromJson(root.value("endpoints").toArray(), warnings, endpointAdoption, &endpointIDMap, &profile->innerHopEndpointIDs);
            if (newEndpointProfiles) *newEndpointProfiles = adoption.created;
            int fallbackNum = 1;
            int position = 0;
            for (const auto& v: root.value("rules").toArray()) {
                ++position;
                if (!v.isObject()) {
                    appendWarning(warnings, QCoreApplication::translate("Validation", "Rule #%1 is not a JSON object and was skipped.").arg(position));
                    continue;
                }
                const QJsonObject ro = v.toObject();
                const ruleType type = tokenToRuleType(ro.value("type").toString());
                // an endpoint rule's outbound is the sharer's profile id; it must survive the proxy fallback.
                // Shared as {name, type, outbound} it is never dropped, and SyncEndpointRules re-pairs one that is.
                auto rule = parse_rule_object(ro, position, type == endpointPreferredBy ? nullptr : warnings);
                if (!rule) continue;
                if (type == endpointPreferredBy) {
                    rule->outboundID = endpointIDMap.value(ro.value("outbound").toInt(INVALID_ID), INVALID_ID);
                }
                rule->name = ro.value("name").toString();
                if (rule->name.isEmpty()) rule->name = "rule_" + Int2String(fallbackNum++);
                profile->Rules << rule;
            }
            profile->SyncEndpointRules();
            routeProfileAdoptDns(*profile, root, warnings);
            return profile;
        }

        if (doc.isArray()) {
            QString fe;
            auto rules = parseJsonArray(doc.array(), &fe, warnings);
            if (!fe.isEmpty()) {
                fatalError->append(fe);
                return nullptr;
            }
            auto profile = std::make_shared<RouteProfile>();
            profile->id = -1;
            profile->Rules = rules;
            if (wasOldArray) *wasOldArray = true;
            return profile;
        }

        fatalError->append("Unsupported input");
        return nullptr;
    }

    QList<std::shared_ptr<RouteProfile>> RouteProfile::FromRemoteRoutesLink(const QString& input, bool* wasRemoteRouteLink, QString* error) {
        if (wasRemoteRouteLink) *wasRemoteRouteLink = false;
        const QString text = input.trimmed();
        if (!text.startsWith("throne://remoteroute/", Qt::CaseInsensitive)) return {};
        if (wasRemoteRouteLink) *wasRemoteRouteLink = true;

        const QUrl u(text);
        if (!u.isValid()) {
            if (error) *error = "Deep link is invalid";
            return {};
        }
        QString base64 = u.path().mid(1);
        if (base64.isEmpty()) {
            if (error) *error = "Deep link has no data";
            return {};
        }
        QString data = DecodeB64IfValid(base64);
        if (data.isEmpty()) data = DecodeB64IfValid(base64, QByteArray::Base64UrlEncoding);
        if (data.isEmpty()) {
            if (error) *error = "Base64 is invalid.";
            return {};
        }

        QList<std::shared_ptr<RouteProfile>> res;
        for (const auto& v : data.split('\n', Qt::SkipEmptyParts)) {
            const QString eurl = v.trimmed();
            if (!eurl.startsWith("http://", Qt::CaseInsensitive) && !eurl.startsWith("https://", Qt::CaseInsensitive)) continue;
            const QUrl link(eurl);
            if (!link.isValid()) continue;

            auto profile = std::make_shared<RouteProfile>();
            profile->id = -1;
            profile->isRemote = true;
            profile->remoteURL = link.toString(QUrl::RemoveFragment);
            profile->name = link.fragment();
            if (profile->name.isEmpty()) profile->name = QUrl(eurl).host();
            res << profile;
        }
        if (res.isEmpty() && error) *error = "The link did not contain any valid http(s) routing profile URLs.";
        return res;
    }

    QJsonArray RouteProfile::get_route_rules(bool forView, std::map<int, QString> outboundMap, QList<int>* sourceIndexes) const {
        QJsonArray res;
        if (sourceIndexes) sourceIndexes->clear();
        bool added_adblock = false;
        auto createAdblockRule = []() -> QJsonObject {
            QJsonObject obj;
            obj["action"] = "reject";
            // Past 50 rejects in 30 s the core would silently drop instead, stalling ad-heavy pages on SYN retries.
            obj["no_drop"] = true;
            QJsonArray jarray;
            jarray.append(adblockRuleSetTag);
            obj["rule_set"] = jarray;
            return obj;
        };
        for (qsizetype index = 0; index < Rules.size(); index++) {
            const auto &item = Rules.at(index);
            if (item->disabled || (item->type != custom && item->isEmpty())) continue;
            if (item->build_skips()) {
                MW_show_log("Skipping rule \"" + RuleLabel(index) + "\" of routing profile \"" + name + "\": it has no match conditions");
                continue;
            }
            auto outboundTag = QString();
            if (outboundMap.contains(item->outboundID)) outboundTag = outboundMap[item->outboundID];
            // an endpoint that left the list has no tag to gate on; skip instead of aborting the build
            if (!forView && item->type == endpointPreferredBy && outboundTag.isEmpty()) {
                MW_show_log("Skipping an endpoint rule whose endpoint is no longer in the routing profile");
                continue;
            }
            auto rule_json = item->get_rule_json(forView, outboundTag);
            if (rule_json.empty()) {
                MW_show_log("Aborted generating routing section, an error has occurred");
                if (sourceIndexes) sourceIndexes->clear();
                return {};
            }
            if (!added_adblock && Configs::dataManager->settingsRepo->adblock_enable && rule_json["action"] == "route") {
                res += createAdblockRule();
                if (sourceIndexes) sourceIndexes->append(-1);
                added_adblock = true;
            }
            res += rule_json;
            if (sourceIndexes) sourceIndexes->append(static_cast<int>(index));
        }
        if (!added_adblock && Configs::dataManager->settingsRepo->adblock_enable) {
            res += createAdblockRule();
            if (sourceIndexes) sourceIndexes->append(-1);
        }

        return res;
    }

    std::shared_ptr<RouteRule> RouteProfile::MakeEndpointRule(int endpointProfileID) {
        auto rule = std::make_shared<RouteRule>();
        rule->type = endpointPreferredBy;
        rule->outboundID = endpointProfileID;
        rule->name = QObject::tr("Endpoint");
        if (const auto prof = Configs::dataManager->profilesRepo->GetProfile(endpointProfileID);
            prof != nullptr && prof->outbound != nullptr)
            rule->name = QObject::tr("%1 route prefer").arg(prof->outbound->DisplayName());
        return rule;
    }

    QList<int> RouteProfile::endpointRuleTargets() const {
        QList<int> targets;
        for (const int id: endpointProfileIDs) {
            if (targets.contains(id)) continue;
            targets << id;
            if (!innerHopEndpointIDs.contains(id)) continue;
            for (const int hopID: AuxEndpointInnerHops(id)) {
                if (!targets.contains(hopID)) targets << hopID;
            }
        }
        return targets;
    }

    void RouteProfile::SyncEndpointRules() {
        if (isRaw) return;
        const auto targets = endpointRuleTargets();
        QList<std::shared_ptr<RouteRule>> kept;
        QSet<int> paired;
        for (const auto& rule: Rules) {
            if (rule->type == endpointPreferredBy) {
                if (!targets.contains(rule->outboundID) || paired.contains(rule->outboundID)) continue;
                paired << rule->outboundID;
            }
            kept << rule;
        }
        for (const int id: targets) {
            if (!paired.contains(id)) kept << MakeEndpointRule(id);
        }
        Rules = kept;
    }

    std::shared_ptr<RouteProfile> RouteProfile::GetDefaultChain() {
        auto defaultChain = std::make_shared<RouteProfile>();
        defaultChain->name = "Default";
        return defaultChain;
    }

    std::shared_ptr<QList<int>> RouteProfile::get_used_outbounds() const {
        auto res = std::make_shared<QList<int>>();
        if (isRaw) {
            // Raw ids must be collected too, so their servers get built and their domains added to direct DNS.
            *res = CollectRawOutboundIds(QString2QJsonObject(rawRoute));
            return res;
        }
        for (const auto& item: Rules) {
            // its id names an endpoint built from endpointProfileIDs, not a routing outbound
            if (item->disabled || item->type == endpointPreferredBy) continue;
            // Only these emit their outbound; a stale id left on another action must not fail the build.
            if (const auto action = item->effective_action(); action != "route" && action != "bypass") continue;
            res->push_back(item->outboundID);
        }
        return res;
    }

    QString RouteProfile::RuleLabel(qsizetype index) const {
        const QString& ruleName = Rules.at(index)->name;
        return ruleName.trimmed().isEmpty() ? "#" + QString::number(index + 1) : ruleName;
    }

    static void addPrefixedSites(QStringList& out, const QString& prefix, const QStringList& values) {
        for (const auto& value: values) {
            if (const QString v = value.trimmed(); !v.isEmpty()) out << prefix + v;
        }
    }

    static QStringList routeRuleSites(const RouteRule& rule) {
        QStringList res;
        for (const auto& entry: rule.rule_set) {
            if (const QString e = entry.trimmed(); e.startsWith("geosite-")) res << "ruleset:" + e;
        }
        addPrefixedSites(res, "domain:", rule.domain);
        addPrefixedSites(res, "suffix:", rule.domain_suffix);
        addPrefixedSites(res, "keyword:", rule.domain_keyword);
        addPrefixedSites(res, "regex:", rule.domain_regex);
        return res;
    }

    // The local network keys of a rule, which a DNS rule takes too.
    static QJsonObject routeRuleNetworkConditions(const RouteRule& rule) {
        QJsonObject obj;
        const auto put = [&obj](const QString& key, const QStringList& values) {
            QJsonArray arr;
            for (const auto& value: values) {
                if (const QString v = value.trimmed(); !v.isEmpty()) arr << v;
            }
            if (!arr.isEmpty()) obj[key] = arr;
        };
        put("wifi_ssid", rule.wifi_ssid);
        put("wifi_bssid", rule.wifi_bssid);
        put("gateway_mac_address", rule.gateway_mac_address);
        return obj;
    }

    static bool routeRuleMatchesByApp(const RouteRule& rule) {
        const auto any = [](const QStringList& values) {
            return std::any_of(values.cbegin(), values.cend(), [](const QString& v) { return !v.trimmed().isEmpty(); });
        };
        return any(rule.process_name) || any(rule.process_path) || any(rule.process_path_regex) || any(rule.package_name);
    }

    QList<RouteProfile::RoutedSites> RouteProfile::get_routed_sites() const {
        QList<RoutedSites> res;
        for (const auto& item: Rules) {
            if (item->disabled || item->type == endpointPreferredBy || item->effective_action() != "route") continue;
            if (item->invert || routeRuleMatchesByApp(*item)) continue;
            if (const auto sites = routeRuleSites(*item); !sites.isEmpty())
                res << RoutedSites{item->outboundID == directID, routeRuleNetworkConditions(*item), sites, item->outboundID};
        }
        return res;
    }

    bool RouteProfile::ProxiesOnlyListedSites() const {
        if (isRaw || defaultOutboundID != directID) return false;
        return std::all_of(Rules.cbegin(), Rules.cend(), [](const std::shared_ptr<RouteRule>& item) {
            if (item->disabled || item->type == endpointPreferredBy) return true;
            const auto action = item->effective_action();
            if ((action != "route" && action != "bypass") || item->outboundID == directID) return true;
            if (action != "route" || item->invert || routeRuleMatchesByApp(*item)) return false;
            // A downloaded list may hold names the DNS rules never see.
            if (item->has_downloaded_list()) return false;
            return !routeRuleSites(*item).isEmpty() || !item->rule_set.isEmpty() || !item->ip_cidr.isEmpty() || item->ip_is_private;
        });
    }

    // Traffic outside the Tun goes direct whatever a rule says, which is what a bypass asks for.
    static bool routeActionNeedsTun(const QString& action, bool direct) {
        return action.isEmpty() || action == "route" ? !direct : action == "reject" || action == "hijack-dns";
    }

    QStringList RouteProfile::get_direct_ips() const
    {
        auto res = QStringList();
        // The structured rules of a raw profile are stale copies.
        if (isRaw) return res;
        for (const auto& item: Rules) {
            if (item->disabled || item->type == endpointPreferredBy || item->build_skips() || (item->type != custom && item->isEmpty())) continue;
            const auto action = item->effective_action();
            const bool direct = item->outboundID == directID;
            if (direct && action == "route" && item->matches_by_destination_only()) {
                for (const auto& entry: item->rule_set) {
                    if (const QString e = entry.trimmed(); e.startsWith("geoip-")) res << "ruleset:" + e;
                }
                addPrefixedSites(res, "ip:", item->ip_cidr);
            } else if (action != "hijack-dns" && (routeActionNeedsTun(action, direct) || item->sets_route_option()) &&
                       (item->invert || !item->names_destination())) {
                // It may want part of any range below, by a condition that a Tun route cannot follow.
                break;
            }
        }
        return res;
    }

    // Logical rules and inline rule-sets hold their addresses in rules of their own. Under an invert they are the ones left alone.
    static void addRawRuleIps(QStringList& out, const QJsonObject& rule, const QJsonArray& sets, bool inverted = false) {
        const auto list = [](const QJsonValue& value) { return value.isString() ? QStringList{value.toString()} : QJsonArray2QListString(value.toArray()); };
        inverted = inverted != rule["invert"].toBool();
        if (!inverted) {
            if (rule["ip_is_private"].toBool()) addPrefixedSites(out, {}, dataManager->settingsRepo->vpn_private_ranges);
            addPrefixedSites(out, {}, list(rule["ip_cidr"]));
        }
        for (const auto& part: rule["rules"].toArray()) addRawRuleIps(out, part.toObject(), sets, inverted);
        const auto tags = rule["rule_set_ip_cidr_match_source"].toBool() ? QStringList{} : list(rule["rule_set"]);
        for (const auto& value: sets) {
            if (const auto set = value.toObject(); tags.contains(list(set["tag"]).value(0))) addRawRuleIps(out, set, {}, inverted);
        }
    }

    static bool rawRuleSetsRouteOption(const QJsonObject& rule) {
        return !rule["override_address"].toString().trimmed().isEmpty() || rule["override_port"].toInt() > 0 ||
               rule["tls_fragment"].toBool() || !rule["tls_fragment"].toString().isEmpty() || rule["tls_record_fragment"].toBool() ||
               !rule["tls_spoof"].toString().trimmed().isEmpty();
    }

    RouteProfile::TunRanges RouteProfile::get_tun_ranges(const QSet<int>& splitOutbounds) const
    {
        TunRanges res;
        const auto listFor = [&res](const QString& action, bool direct, bool setsOption) -> QStringList* {
            return routeActionNeedsTun(action, direct) ? &res.hijacked : setsOption ? &res.specific : nullptr;
        };
        if (isRaw) {
            const auto route = TranslateRawOutbounds(QString2QJsonObject(rawRoute), {{directID, "direct"}});
            for (const auto& value: route["rules"].toArray()) {
                const auto rule = value.toObject();
                const bool direct = OutboundReferenceTag(rule["outbound"]) == "direct";
                if (auto* out = listFor(rule["action"].toString(), direct, rawRuleSetsRouteOption(rule))) addRawRuleIps(*out, rule, route["rule_set"].toArray());
            }
            return res;
        }
        for (const auto& item: Rules) {
            if (item->disabled || item->invert) continue;
            const auto action = item->effective_action();
            auto* out = listFor(action, item->outboundID == directID, item->sets_route_option());
            if (out == nullptr) continue;
            // ip_is_private covers every range the Tun bypass carves out, so it brings in all of them at once.
            if (item->ip_is_private) addPrefixedSites(*out, {}, dataManager->settingsRepo->vpn_private_ranges);
            // A saved Defguard CIDR should reclaim the same slice of a LAN as
            // the automatic route. Preserve explicit full-tunnel rules as written.
            if (action == "route" && splitOutbounds.contains(item->outboundID)) {
                for (const auto &value : item->ip_cidr) {
                    const auto cidr = value.trimmed();
                    if (!cidr.isEmpty()) (cidr.endsWith("/0") ? res.hijacked : res.specific) << cidr;
                }
            } else {
                addPrefixedSites(*out, {}, item->ip_cidr);
            }
        }
        return res;
    }

    QString RouteProfile::GetSimpleRules(simpleAction action) const
    {
        QString res;
        for (const auto& rule : Rules) {
            const auto* simple = simpleTypeOf(rule->type);
            if (simple == nullptr || simple->action != action) continue;
            for (const auto& prefix : simplePrefixes) {
                for (const auto& value : std::as_const((*rule).*prefix.values)) res += SimpleLine{&prefix, value}.text() + "\n";
            }
        }
        return res;
    }

    QString RouteProfile::UpdateSimpleRules(const QString& content, simpleAction action, const QString& label)
    {
        // A stored value can carry capitals or blanks, so entries compare as the lines they make.
        const auto stored = [](const SimplePrefix& prefix, const QString& value) { return parseSimpleLine(SimpleLine{&prefix, value}.text()); };

        QList<std::shared_ptr<RouteRule>> own;
        QSet<QString> held;
        for (const auto& rule : std::as_const(Rules)) {
            const auto* simple = simpleTypeOf(rule->type);
            if (simple == nullptr || simple->action != action) continue;
            own << rule;
            for (const auto& prefix : simplePrefixes) {
                // A process entry in an address rule, or the other way round, is not held: it moves to a rule of its own kind.
                if (prefix.kind != simple->kind) continue;
                for (const auto& value : std::as_const((*rule).*prefix.values)) held << stored(prefix, value).text();
            }
        }

        QString res;
        QSet<QString> wanted;
        QList<SimpleLine> added;
        const auto items = content.split("\n");
        for (qsizetype i = 0; i < items.size(); ++i) {
            const auto line = parseSimpleLine(items[i]);
            const QString text = line.text();
            if (!held.contains(text) && !wanted.contains(text)) {
                if (const auto issue = CheckSimpleRule(items[i]); issue.severity == Validation::Severity::Error && !issue.message.isEmpty()) {
                    res += QCoreApplication::translate("Validation", "Line %1 of the %2 rules (\"%3\"): %4")
                               .arg(QString::number(i + 1), label.isEmpty() ? simpleActionToString(action) : label, items[i].trimmed(), issue.message) + "\n";
                    continue;
                }
                if (line.prefix == nullptr) continue;
                added << line;
            }
            wanted << text;
        }

        for (const auto& rule : std::as_const(own)) {
            const auto* simple = simpleTypeOf(rule->type);
            // An imported rule can hold another target than its list's.
            const auto clean = NewSimpleRule(simple->type);
            rule->action = clean->action;
            rule->outboundID = clean->outboundID;
            for (const auto& prefix : simplePrefixes) {
                QStringList kept;
                for (const auto& value : std::as_const((*rule).*prefix.values)) {
                    const auto line = stored(prefix, value);
                    if (prefix.kind == simple->kind && wanted.contains(line.text())) kept << line.value;
                }
                kept.removeDuplicates();
                (*rule).*prefix.values = kept;
            }
        }
        for (const auto kind : {SimpleKind::Address, SimpleKind::ProcessName, SimpleKind::ProcessPath}) {
            std::shared_ptr<RouteRule> rule;
            for (const auto& line : std::as_const(added)) {
                if (line.prefix->kind != kind) continue;
                if (rule == nullptr) rule = rule_for_new_line(kind, {action});
                ((*rule).*line.prefix->values).append(line.value);
            }
        }
        Rules.removeIf([&own](const auto& rule) { return rule->isEmpty() && own.contains(rule); });
        return res;
    }

    RuleIssue RouteProfile::CheckSimpleRule(const QString& rawLine) {
        if (rawLine.trimmed().isEmpty()) return {};
        const auto line = parseSimpleLine(rawLine);
        if (line.prefix == nullptr) {
            return {Validation::Severity::Error, {},
                    QCoreApplication::translate("Validation", "Start the line with domain:, suffix:, keyword:, regex:, ruleset:, ip:, processName: or processPath:."),
                    {}, {}};
        }
        const QString attr = line.prefix->attr;
        if (line.value.isEmpty())
            return {Validation::Severity::Error, attr, QCoreApplication::translate("Validation", "Add a value after \"%1:\".").arg(line.prefix->prefix), {}, {}};
        return RouteRule::check_value(attr, line.value);
    }

    bool RouteProfile::AppendSimpleRule(const QString& rawRule, const SimpleTarget& target) {
        const auto line = parseSimpleLine(rawRule);
        if (line.prefix == nullptr || IsSimpleListOff(target)) return false;
        if (const auto issue = CheckSimpleRule(rawRule); issue.severity == Validation::Severity::Error && !issue.message.isEmpty()) return false;
        const auto rule = rule_for_new_line(line.prefix->kind, target);
        if (rule == nullptr) return false;
        if (auto& values = (*rule).*line.prefix->values; !values.contains(line.value)) values.append(line.value);
        return true;
    }

    bool RouteProfile::IsSimpleListOff(const SimpleTarget& target) const {
        if (target.isServer()) return false;
        bool found = false;
        for (const auto& rule : Rules) {
            const auto* simple = simpleTypeOf(rule->type);
            if (simple == nullptr || simple->action != target.action) continue;
            if (!rule->disabled) return false;
            found = true;
        }
        return found;
    }

    bool RouteProfile::IsReplacedByUpdates(const RouteRule& rule) const {
        return rule.remote && (isRemote || source_gid >= 0);
    }

    // Address, process name and process path conditions in one rule must all match, so each kind keeps a rule of its own.
    static bool routeRuleHoldsOnly(const RouteRule& rule, SimpleKind kind) {
        const auto own = [kind](const QString& attr) {
            return std::ranges::any_of(simplePrefixes, [&](const SimplePrefix& prefix) { return prefix.kind == kind && attr == QLatin1String(prefix.attr); });
        };
        return std::ranges::all_of(RouteRule::attribute_table(), [&](const RouteRuleAttribute& attr) {
            return attr.name == "outbound" || own(attr.name) || RouteRule::is_attribute_at_default(rule, attr.name);
        });
    }

    bool RouteProfile::TakesNewLines(const RouteRule& rule) const {
        if (IsReplacedByUpdates(rule)) return false;
        const auto* simple = simpleTypeOf(rule.type);
        if (simple == nullptr) return true;
        const auto clean = NewSimpleRule(simple->type);
        const bool sameTarget = rule.effective_action() == clean->action && (clean->action != "route" || rule.outboundID == clean->outboundID);
        return sameTarget && routeRuleHoldsOnly(rule, simple->kind);
    }

    QString RouteProfile::UniqueRuleName(const QString& base) const {
        QString ruleName = base;
        for (int n = 2; std::any_of(Rules.cbegin(), Rules.cend(), [&ruleName](const auto& rule) { return rule->name == ruleName; }); ++n)
            ruleName = base + QLatin1Char(' ') + QString::number(n);
        return ruleName;
    }

    QString RouteProfile::NumberedRuleName(const QString& base, const QSet<QString>& taken) {
        QString ruleName = base;
        for (int n = 2; taken.contains(ruleName); ++n) ruleName = base + " (" + Int2String(n) + ")";
        return ruleName;
    }

    void RouteProfile::NumberDownloadedNames() {
        QSet<QString> taken;
        for (const auto& rule: Rules) {
            if (!rule->remote || rule->name.trimmed().isEmpty()) continue;
            rule->name = NumberedRuleName(rule->name, taken);
            taken.insert(rule->name);
        }
    }

    bool RouteProfile::HasSimpleRule(const QString& rawRule, const SimpleTarget& target) const {
        const auto line = parseSimpleLine(rawRule);
        if (line.prefix == nullptr || line.value.isEmpty()) return false;
        const auto rules = rules_for(line.prefix->kind, target);
        return std::any_of(rules.cbegin(), rules.cend(), [&line](const auto& rule) { return ((*rule).*line.prefix->values).contains(line.value); });
    }

    bool RouteProfile::RemoveSimpleRule(const QString& rawRule, const SimpleTarget& target) {
        const auto line = parseSimpleLine(rawRule);
        if (line.prefix == nullptr || line.value.isEmpty()) return false;

        // Every rule of the target, not just the first: an imported profile may carry duplicates, and a toggle must really switch off.
        bool removed = false;
        for (const auto& rule : rules_for(line.prefix->kind, target)) {
            if (((*rule).*line.prefix->values).removeAll(line.value) == 0) continue;
            removed = true;
            // A server rule's outbound makes isEmpty() see it as set, but with no condition left it would catch all traffic.
            if (target.isServer() ? !rule->has_match_conditions() : rule->isEmpty()) Rules.removeOne(rule);
        }
        return removed;
    }

    QList<int> RouteProfile::ServersHoldingSimpleRule(const QString& rawRule) const {
        const auto line = parseSimpleLine(rawRule);
        QList<int> servers;
        if (line.prefix == nullptr || line.value.isEmpty()) return servers;
        for (const auto& rule : Rules) {
            if (servers.contains(rule->outboundID) || !is_server_rule_for(*rule, line.prefix->kind)) continue;
            if (((*rule).*line.prefix->values).contains(line.value)) servers << rule->outboundID;
        }
        return servers;
    }

    QString RouteProfile::CoveringSimpleRule(const QString& rawRule, const SimpleTarget& target, SimpleTarget* coveringTarget) const {
        const auto line = parseSimpleLine(rawRule);
        if (line.prefix == nullptr || line.value.isEmpty()) return {};
        const QString prefix = line.prefix->prefix;
        const QString& value = line.value;
        if (prefix != "suffix" && prefix != "keyword") return {};

        const auto addressTarget = [](const RouteRule& rule) -> std::optional<SimpleTarget> {
            if (const auto* simple = simpleTypeOf(rule.type); simple != nullptr && simple->kind == SimpleKind::Address) return SimpleTarget{simple->action};
            if (is_server_rule_for(rule, SimpleKind::Address)) return SimpleTarget{proxy, rule.outboundID};
            return std::nullopt;
        };

        // Rules match in list order, so the line counts at the rule that applies it, else where a new one would go.
        const auto own = rules_for(line.prefix->kind, target);
        const auto holder = std::find_if(own.cbegin(), own.cend(), [&](const auto& rule) {
            return !rule->disabled && ((*rule).*line.prefix->values).contains(value);
        });
        auto place = holder != own.cend() ? *holder : rule_to_extend(own, IsSimpleListOff(target));
        if (place == nullptr && !own.isEmpty()) place = own.last();
        for (const auto& rule : Rules) {
            if (rule == place) break;
            const auto other = addressTarget(*rule);
            if (!other || *other == target || rule->disabled) continue;

            // Every host a suffix or keyword matches contains the value, so an earlier keyword inside it catches them all.
            // The same line elsewhere does not count: adding rawRule moves it out of that list.
            for (const auto& keyword : rule->domain_keyword) {
                const QString k = keyword.toLower();
                if (!k.isEmpty() && value.contains(k) && !(prefix == "keyword" && k == value)) {
                    *coveringTarget = *other;
                    return "keyword:" + keyword;
                }
            }
            // A suffix covers a longer suffix, and only whole labels count: github.com covers api.github.com, not mygithub.com.
            if (prefix != "suffix") continue;
            for (const auto& suffix : rule->domain_suffix) {
                const QString s = suffix.toLower();
                if (!s.isEmpty() && value.endsWith("." + s)) {
                    *coveringTarget = *other;
                    return "suffix:" + suffix;
                }
            }
        }
        return {};
    }

    bool RouteProfile::is_server_rule_for(const RouteRule& rule, SimpleKind kind) {
        // A disabled rule routes nothing, so a target in it is not routed through the server.
        return rule.type == custom && !rule.disabled && rule.action == "route" && rule.outboundID >= 0 && rule.has_match_conditions() && routeRuleHoldsOnly(rule, kind);
    }

    QList<std::shared_ptr<RouteRule>> RouteProfile::rules_for(SimpleKind kind, const SimpleTarget& target) const {
        QList<std::shared_ptr<RouteRule>> rules;
        const auto type = simpleTypeFor(target.action, kind);
        for (const auto& rule : Rules) {
            if (target.isServer() ? rule->outboundID == target.serverID && is_server_rule_for(*rule, kind) : rule->type == type)
                rules << rule;
        }
        return rules;
    }

    std::shared_ptr<RouteRule> RouteProfile::rule_to_extend(const QList<std::shared_ptr<RouteRule>>& own, bool listOff) const {
        for (const auto& rule : own) {
            if (rule->disabled == listOff && TakesNewLines(*rule)) return rule;
        }
        return nullptr;
    }

    std::shared_ptr<RouteRule> RouteProfile::rule_for_new_line(SimpleKind kind, const SimpleTarget& target) {
        const auto own = rules_for(kind, target);
        const bool listOff = IsSimpleListOff(target);
        auto rule = rule_to_extend(own, listOff);
        if (rule != nullptr) return rule;
        if (target.isServer()) {
            const auto server = Configs::dataManager->profilesRepo->GetProfile(target.serverID);
            if (!server) return nullptr;
            rule = std::make_shared<RouteRule>();
            rule->outboundID = target.serverID;
            // Named as the server list names it, so an unnamed profile still gives its type and address.
            const QString serverName = server->name.trimmed().isEmpty() && server->outbound ? server->outbound->DisplayTypeAndName() : server->name;
            rule->name = QString(kind == SimpleKind::Address ? "%1 (address)" : kind == SimpleKind::ProcessName ? "%1 (process)" : "%1 (process path)")
                             .arg(serverName);
        } else {
            rule = NewSimpleRule(simpleTypeFor(target.action, kind));
            rule->disabled = listOff;
        }
        rule->name = UniqueRuleName(rule->name);
        Rules.insert(own.isEmpty() ? Rules.size() : Rules.indexOf(own.last()) + 1, rule);
        return rule;
    }
}
