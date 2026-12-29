#include "include/configs/sub/clash.hpp"

#include "include/configs/ParseDiagnostics.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <cmath>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <utility>

namespace clash {

namespace {
// fkYAML keeps an integer past INT64_MAX unsigned, and as_int() throws for it; is_uint() is true for any non-negative one.
std::string clashIntegerText(const fkyaml::node& node) {
    return node.is_uint() ? std::to_string(node.as_uint()) : std::to_string(node.as_int());
}

// A whole decimal number in int range.
bool clashReadInt(const fkyaml::node& node, int& out) {
    constexpr long long low = std::numeric_limits<int>::min();
    constexpr long long high = std::numeric_limits<int>::max();
    if (node.is_integer()) {
        if (node.is_uint()) {
            if (node.as_uint() > static_cast<unsigned long long>(high)) return false;
            out = static_cast<int>(node.as_uint());
            return true;
        }
        const auto v = static_cast<long long>(node.as_int());
        if (v < low) return false;
        out = static_cast<int>(v);
        return true;
    }
    if (node.is_float_number()) {
        const auto v = node.get_value<double>();
        if (!std::isfinite(v) || v != std::trunc(v) || v < static_cast<double>(low) || v > static_cast<double>(high)) return false;
        out = static_cast<int>(v);
        return true;
    }
    if (node.is_string()) {
        bool ok = false;
        const auto v = QString::fromStdString(node.get_value<std::string>()).trimmed().toInt(&ok, 10);
        if (!ok) return false;
        out = v;
        return true;
    }
    return false;
}

// Only true/false/1/0: mihomo refuses the YAML 1.1 yes/no/on/off spellings, which arrive as strings.
bool clashReadBool(const fkyaml::node& node, bool& out) {
    if (node.is_boolean()) {
        out = node.get_value<bool>();
        return true;
    }
    if (node.is_integer()) {
        if (!node.is_uint() || node.as_uint() > 1) return false;
        out = node.as_uint() == 1;
        return true;
    }
    if (node.is_string()) {
        const auto s = QString::fromStdString(node.get_value<std::string>()).trimmed().toLower();
        if (s == "true" || s == "1") {
            out = true;
            return true;
        }
        if (s == "false" || s == "0") {
            out = false;
            return true;
        }
    }
    return false;
}

QString clashNodeText(const fkyaml::node& node) {
    if (node.is_string()) return QString::fromStdString(node.get_value<std::string>());
    if (node.is_integer()) return QString::fromStdString(clashIntegerText(node));
    if (node.is_float_number()) return QString::number(node.get_value<double>(), 'g', 15);
    if (node.is_boolean()) return node.get_value<bool>() ? QStringLiteral("true") : QStringLiteral("false");
    if (node.is_sequence()) return QStringLiteral("[…]");
    if (node.is_mapping()) return QStringLiteral("{…}");
    return {};
}

// A scalar as text; false for null, a sequence or a mapping.
bool clashScalarText(const fkyaml::node& node, std::string& out) {
    if (node.is_string()) out = node.get_value<std::string>();
    else if (node.is_integer()) out = clashIntegerText(node);
    else if (node.is_float_number()) out = QByteArray::number(node.get_value<double>(), 'g', 15).toStdString();
    else if (node.is_boolean()) out = node.get_value<bool>() ? "true" : "false";
    else return false;
    return true;
}

// An item of a text list or map: a sequence or mapping there is dropped and kept for the report instead of refusing the entry.
bool clashItemText(const fkyaml::node& node, const char* key, std::string& out, std::vector<Mistyped>& dropped) {
    if (clashScalarText(node, out)) return true;
    if (!node.is_null()) dropped.push_back({key, clashNodeText(node).toStdString(), Mistyped::Expected::Text});
    return false;
}

// A string is a one-item list; null items are skipped.
std::vector<std::string> clashTextList(const fkyaml::node& node, const char* key, std::vector<Mistyped>& dropped) {
    std::vector<std::string> out;
    std::string text;
    if (node.is_string()) {
        out.push_back(node.get_value<std::string>());
    } else if (node.is_sequence()) {
        for (const auto& item : node.as_seq()) {
            if (clashItemText(item, key, text, dropped)) out.push_back(text);
        }
    }
    return out;
}

template <typename Container>
void setTextField(TextField<Container>& target, Container items, std::vector<Mistyped> dropped) {
    target.items = std::move(items);
    target.dropped = dropped.empty() ? nullptr : std::make_shared<std::vector<Mistyped>>(std::move(dropped));
}

// The spellings mihomo accepts for a field: its proxy decoder ignores case and '_' against '-', the obfs (plugin-opts,
// obfs-opts) and provider decoders only case, and yaml.v3, which reads the document's own keys, neither.
enum class KeyMatch { Exact, Case, Fold };

thread_local KeyMatch clashKeyMatch = KeyMatch::Fold;

// The from_node of each decoder's root struct sets its matching for the structs nested in it.
class KeyMatchScope {
public:
    explicit KeyMatchScope(KeyMatch match) : saved(std::exchange(clashKeyMatch, match)) {}
    ~KeyMatchScope() { clashKeyMatch = saved; }
    KeyMatchScope(const KeyMatchScope&) = delete;
    KeyMatchScope& operator=(const KeyMatchScope&) = delete;

private:
    KeyMatch saved;
};

// ASCII case only, where Go's strings.EqualFold also folds U+212A and U+017F onto 'k' and 's'.
bool clashKeyEquals(std::string_view key, std::string_view name, bool dashes) {
    if (key.size() != name.size()) return false;
    const auto fold = [dashes](char c) {
        if (dashes && c == '_') return '-';
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i < key.size(); ++i) {
        if (fold(key[i]) != fold(name[i])) return false;
    }
    return true;
}

// mihomo's structure decoder: the exact key, else the first key that differs only in what the decoder ignores.
// spelling receives the key as the document writes it, for reports.
const fkyaml::node* clashFind(const fkyaml::node& node, std::string_view name, KeyMatch match = clashKeyMatch,
                              const std::string** spelling = nullptr) {
    if (!node.is_mapping()) return nullptr;
    const fkyaml::node* folded = nullptr;
    const std::string* foldedKey = nullptr;
    for (const auto& [key, value] : node.as_map()) {
        if (!key.is_string()) continue;
        const auto& text = key.as_str();
        if (text == name) {
            if (spelling != nullptr) *spelling = &text;
            return &value;
        }
        if (folded == nullptr && match != KeyMatch::Exact && clashKeyEquals(text, name, match == KeyMatch::Fold)) {
            folded = &value;
            foldedKey = &text;
        }
    }
    if (spelling != nullptr && folded != nullptr) *spelling = foldedKey;
    return folded;
}

template <typename Target>
void read_value(const fkyaml::node& value, const char*, Target& target) {
    target = value.get_value<Target>();
}

void read_value(const fkyaml::node& value, const char*, std::string& target) {
    clashScalarText(value, target);
}

// A null value is empty; a value that is a list or mapping drops its key with a report.
void read_value(const fkyaml::node& value, const char* key, TextMap& target) {
    if (!value.is_mapping()) return;
    std::map<std::string, std::string> items;
    std::vector<Mistyped> dropped;
    std::string name, text;
    for (const auto& [nameNode, item] : value.as_map()) {
        if (!clashScalarText(nameNode, name)) continue;
        text.clear();
        if (item.is_null() || clashItemText(item, key, text, dropped)) items[name] = text;
    }
    setTextField(target, std::move(items), std::move(dropped));
}

void read_value(const fkyaml::node& value, const char* key, TextListMap& target) {
    if (!value.is_mapping()) return;
    std::map<std::string, std::vector<std::string>> items;
    std::vector<Mistyped> dropped;
    std::string name;
    for (const auto& [nameNode, item] : value.as_map()) {
        if (clashScalarText(nameNode, name)) items[name] = clashTextList(item, key, dropped);
    }
    setTextField(target, std::move(items), std::move(dropped));
}

void read_value(const fkyaml::node& value, const char* key, TextList& target) {
    std::vector<Mistyped> dropped;
    auto items = clashTextList(value, key, dropped);
    setTextField(target, std::move(items), std::move(dropped));
}

// The key is known here, unlike in from_node, so a value of the wrong type is kept for ReportMistyped instead of silently zeroed.
void read_value(const fkyaml::node& value, const char* key, MyInt& target) {
    if (value.is_null()) return;
    int parsed = 0;
    const bool ok = clashReadInt(value, parsed);
    target.value = ok ? parsed : 0;
    target.mistyped = ok ? nullptr : std::make_shared<Mistyped>(Mistyped{key, clashNodeText(value).toStdString(), Mistyped::Expected::Integer});
}

void read_value(const fkyaml::node& value, const char* key, MyBool& target) {
    if (value.is_null()) return;
    bool parsed = false;
    const bool ok = clashReadBool(value, parsed);
    target.value = ok && parsed;
    target.mistyped = ok ? nullptr : std::make_shared<Mistyped>(Mistyped{key, clashNodeText(value).toStdString(), Mistyped::Expected::Boolean});
}

template <typename Target>
void load_opt(const fkyaml::node& node, const char* key, Target& target) {
    const std::string* spelling = nullptr;
    if (const auto* value = clashFind(node, key, clashKeyMatch, &spelling)) read_value(*value, spelling->c_str(), target);
}

// A missing or null key leaves the target unset.
template <typename Target>
void load_present(const fkyaml::node& node, const char* key, std::optional<Target>& target) {
    const std::string* spelling = nullptr;
    const auto* value = clashFind(node, key, clashKeyMatch, &spelling);
    if (value != nullptr && !value->is_null()) read_value(*value, spelling->c_str(), target.emplace());
}

// Only this spelling; a value the folded member also read is shared with it, so a mistyped one is reported once.
template <typename Target>
void load_spelling(const fkyaml::node& node, const char* key, Target& target, const char* foldedKey, const Target& folded) {
    const auto* value = clashFind(node, key, KeyMatch::Exact);
    if (value == nullptr) return;
    if (clashFind(node, foldedKey) == value) target = folded;
    else read_value(*value, key, target);
}

// mihomo wraps TLS only when one of these text fields, or the number, is set; another non-null value fails its decode.
bool clashTlsWrapper(const fkyaml::node& node, const char* key, std::initializer_list<const char*> texts, const char* number = nullptr) {
    const auto* opts = clashFind(node, key);
    if (opts == nullptr || opts->is_null()) return false;
    if (!opts->is_mapping()) return true;
    std::string text;
    for (const char* field : texts) {
        const auto* value = clashFind(*opts, field);
        if (value != nullptr && !value->is_null() && (!clashScalarText(*value, text) || !text.empty())) return true;
    }
    const auto* value = number != nullptr ? clashFind(*opts, number) : nullptr;
    int parsed = 0;
    return value != nullptr && !value->is_null() && (!clashReadInt(*value, parsed) || parsed != 0);
}
}

void ReportMistyped(Mistyped& mistyped) {
    if (mistyped.reported || !Configs::ParseDiag::Active()) return;
    mistyped.reported = true;
    QString message;
    switch (mistyped.expected) {
    case Mistyped::Expected::Boolean: message = QCoreApplication::translate("Validation", "Expected true or false; ignored."); break;
    case Mistyped::Expected::Integer: message = QCoreApplication::translate("Validation", "Expected a whole number; ignored."); break;
    case Mistyped::Expected::Text: message = QCoreApplication::translate("Validation", "Expected text; ignored."); break;
    }
    Configs::ParseDiag::Warn(QString::fromStdString(mistyped.key), message, QString::fromStdString(mistyped.text));
}

bool ReportTlsWrapper(const Proxies& p, const char* protocol) {
    const auto name = QString::fromLatin1(protocol);
    if (p.has_shadow_tls_opts) {
        Configs::ParseDiag::Error("shadow-tls-opts", QCoreApplication::translate("Validation", "Throne runs %1 over ShadowTLS as a chain: add a ShadowTLS profile for this server, then a chain with that profile first and a %1 profile with TLS off second.").arg(name));
        return true;
    }
    const auto refuse = [&name](const char* field, const char* wrapper) {
        Configs::ParseDiag::Error(field, QCoreApplication::translate("Validation", "%1 inside %2 is not supported.").arg(name, QString::fromLatin1(wrapper)));
        return true;
    };
    if (p.has_restls_opts) return refuse("restls-opts", "Restls");
    if (p.has_jls_opts) return refuse("jls-opts", "JLS");
    if (p.type == "vmess" && p.has_tlsmirror_opts) return refuse("tlsmirror-opts", "TLSMirror");
    if (p.type == "trojan" && p.ss_opts.enabled) return refuse("ss-opts", "Shadowsocks");
    if (p.network == "xhttp" && p.xhttp_opts.has_download_settings) {
        const auto& download = p.xhttp_opts.download_settings;
        if (download.has_shadow_tls_opts) return refuse("xhttp-opts.download-settings", "ShadowTLS");
        if (download.has_restls_opts) return refuse("xhttp-opts.download-settings", "Restls");
        if (download.has_jls_opts) return refuse("xhttp-opts.download-settings", "JLS");
    }
    return false;
}

void from_node(const fkyaml::node& node, MyBool& b) {
    bool value = false;
    b.value = clashReadBool(node, value) && value;
}

void from_node(const fkyaml::node& node, MyInt& i) {
    int value = 0;
    i.value = clashReadInt(node, value) ? value : 0;
}

void from_node(const fkyaml::node& node, WgReserved& w) {
    w = {};
    if (node.is_string()) {
        const auto s = node.get_value<std::string>();
        // Go's StdEncoding: padded, so the length is a multiple of four.
        const auto decoded = QByteArray::fromBase64Encoding(QByteArray::fromStdString(s), QByteArray::AbortOnBase64DecodingErrors);
        if (decoded && s.size() % 4 == 0) {
            for (const char byte : *decoded) w.value.push_back(static_cast<uint8_t>(byte));
        } else {
            w.text = s;
        }
    } else if (node.is_sequence()) {
        QStringList items;
        bool numeric = true;
        for (const auto& item : node.as_seq()) {
            int byte = 0;
            numeric = clashReadInt(item, byte) && numeric;
            w.value.push_back(byte);
            items << clashNodeText(item);
        }
        if (!numeric) {
            w.value.clear();
            w.text = items.join(',').toStdString();
        }
    } else if (!node.is_null()) {
        w.text = clashNodeText(node).toStdString();
    }
}

void from_node(const fkyaml::node& node, echOpts& opts) {
    load_opt(node, "enable", opts.enable);
    load_opt(node, "config", opts.config);
    load_opt(node, "query-server-name", opts.query_server_name);
}

void from_node(const fkyaml::node& node, brutalOpts& opts) {
    load_opt(node, "enabled", opts.enabled);
    load_opt(node, "up", opts.up);
    load_opt(node, "down", opts.down);
}

void from_node(const fkyaml::node& node, smuxOpts& opts) {
    load_opt(node, "enabled", opts.enabled);
    load_opt(node, "max-connections", opts.max_connections);
    load_opt(node, "max-streams", opts.max_streams);
    load_opt(node, "min-streams", opts.min_streams);
    load_opt(node, "padding", opts.padding);
    load_opt(node, "protocol", opts.protocol);
    load_opt(node, "only-tcp", opts.only_tcp);
    load_present(node, "brutal-opts", opts.brutal_opts);
}

void from_node(const fkyaml::node& node, grpcOpts& opts) {
    load_opt(node, "grpc-service-name", opts.grpc_service_name);
    load_opt(node, "grpc-user-agent", opts.grpc_user_agent);
    load_opt(node, "ping-interval", opts.ping_interval);
}

void from_node(const fkyaml::node& node, xhttpReuseSettings& opts) {
    load_opt(node, "max-concurrency", opts.max_concurrency);
    load_opt(node, "max-connections", opts.max_connections);
    load_opt(node, "c-max-reuse-times", opts.c_max_reuse_times);
    load_opt(node, "h-max-request-times", opts.h_max_request_times);
    load_opt(node, "h-max-reusable-secs", opts.h_max_reusable_secs);
    load_opt(node, "h-keep-alive-period", opts.h_keep_alive_period);
}

void from_node(const fkyaml::node& node, xhttpDownloadSettings& opts) {
    load_present(node, "host", opts.host);
    load_present(node, "path", opts.path);
    load_present(node, "headers", opts.headers);
    load_opt(node, "mode", opts.mode);
    load_present(node, "server", opts.server);
    load_present(node, "port", opts.port);
    load_present(node, "tls", opts.tls);
    if (const auto* alpn = clashFind(node, "alpn"); alpn != nullptr && (alpn->is_string() || alpn->is_sequence())) {
        read_value(*alpn, "alpn", opts.alpn.emplace());
    }
    load_present(node, "servername", opts.servername);
    load_present(node, "client-fingerprint", opts.client_fingerprint);
    load_present(node, "fingerprint", opts.fingerprint);
    load_present(node, "certificate", opts.certificate);
    load_present(node, "private-key", opts.private_key);
    load_present(node, "skip-cert-verify", opts.skip_cert_verify);
    load_present(node, "name-cert-verify", opts.name_cert_verify);
    load_present(node, "ech-opts", opts.ech_opts);
    load_present(node, "reality-opts", opts.reality_opts);
    opts.has_shadow_tls_opts = clashTlsWrapper(node, "shadow-tls-opts", {"password"}, "version");
    opts.has_restls_opts = clashTlsWrapper(node, "restls-opts", {"password", "version-hint", "restls-script"});
    opts.has_jls_opts = clashTlsWrapper(node, "jls-opts", {"username", "password"});
    load_opt(node, "x-padding-obfs-mode", opts.x_padding_obfs_mode);
    load_opt(node, "x-padding-key", opts.x_padding_key);
    load_opt(node, "x-padding-header", opts.x_padding_header);
    load_opt(node, "x-padding-placement", opts.x_padding_placement);
    load_opt(node, "x-padding-method", opts.x_padding_method);
    load_opt(node, "reuse-settings", opts.reuse_settings);
}

void from_node(const fkyaml::node& node, xhttpOpts& opts) {
    load_opt(node, "host", opts.host);
    load_opt(node, "path", opts.path);
    load_opt(node, "mode", opts.mode);
    load_opt(node, "headers", opts.headers);
    load_opt(node, "no-grpc-header", opts.no_grpc_header);
    load_opt(node, "x-padding-bytes", opts.x_padding_bytes);
    load_opt(node, "x-padding-obfs-mode", opts.x_padding_obfs_mode);
    load_opt(node, "x-padding-key", opts.x_padding_key);
    load_opt(node, "x-padding-header", opts.x_padding_header);
    load_opt(node, "x-padding-placement", opts.x_padding_placement);
    load_opt(node, "x-padding-method", opts.x_padding_method);
    load_opt(node, "uplink-http-method", opts.uplink_http_method);
    // 3x-ui writes session-id-*, which mihomo ignores; mihomo's own names win.
    load_opt(node, "session-id-placement", opts.session_placement);
    load_opt(node, "session-id-key", opts.session_key);
    load_opt(node, "session-id-table", opts.session_table);
    load_opt(node, "session-id-length", opts.session_length);
    load_opt(node, "session-placement", opts.session_placement);
    load_opt(node, "session-key", opts.session_key);
    load_opt(node, "session-table", opts.session_table);
    load_opt(node, "session-length", opts.session_length);
    load_opt(node, "seq-placement", opts.seq_placement);
    load_opt(node, "seq-key", opts.seq_key);
    load_opt(node, "uplink-data-placement", opts.uplink_data_placement);
    load_opt(node, "uplink-data-key", opts.uplink_data_key);
    load_opt(node, "uplink-chunk-size", opts.uplink_chunk_size);
    load_opt(node, "sc-max-each-post-bytes", opts.sc_max_each_post_bytes);
    load_opt(node, "sc-min-posts-interval-ms", opts.sc_min_posts_interval_ms);
    load_opt(node, "reuse-settings", opts.reuse_settings);
    // mihomo reads a null download-settings as none, not as a copy of the proxy.
    if (const auto* download = clashFind(node, "download-settings"); download != nullptr && !download->is_null()) {
        opts.has_download_settings = true;
        opts.download_settings = download->get_value<xhttpDownloadSettings>();
    }
}

void from_node(const fkyaml::node& node, httpOpts& opts) {
    load_opt(node, "headers", opts.headers);
    load_opt(node, "method", opts.method);
    load_opt(node, "path", opts.path);
}

void from_node(const fkyaml::node& node, h2Opts& opts) {
    load_opt(node, "host", opts.host);
    load_opt(node, "path", opts.path);
}

void from_node(const fkyaml::node& node, wsOpts& opts) {
    load_opt(node, "early-data-header-name", opts.early_data_header_name);
    load_opt(node, "headers", opts.headers);
    load_opt(node, "max-early-data", opts.max_early_data);
    load_opt(node, "path", opts.path);
    load_opt(node, "v2ray-http-upgrade", opts.v2ray_http_upgrade);
    load_opt(node, "v2ray-http-upgrade-fast-open", opts.v2ray_http_upgrade_fast_open);
}

void from_node(const fkyaml::node& node, realityOpts& opts) {
    load_opt(node, "public-key", opts.public_key);
    load_opt(node, "short-id", opts.short_id);
    load_opt(node, "support-x25519mlkem768", opts.support_x25519mlkem768);
}

void from_node(const fkyaml::node& node, obfs& opts) {
    KeyMatchScope scope(KeyMatch::Case);
    load_opt(node, "mode", opts.mode);
    load_opt(node, "host", opts.host);
}

void from_node(const fkyaml::node& node, v2rayPlugin& opts) {
    KeyMatchScope scope(KeyMatch::Case);
    load_opt(node, "mode", opts.mode);
    load_opt(node, "tls", opts.tls);
    load_opt(node, "host", opts.host);
    load_opt(node, "path", opts.path);
    load_present(node, "mux", opts.mux);
    load_opt(node, "headers", opts.headers);
    load_opt(node, "skip-cert-verify", opts.skip_cert_verify);
    load_opt(node, "fingerprint", opts.fingerprint);
    load_opt(node, "certificate", opts.certificate);
    load_opt(node, "private-key", opts.private_key);
    load_opt(node, "name-cert-verify", opts.name_cert_verify);
    load_present(node, "ech-opts", opts.ech_opts);
    load_opt(node, "v2ray-http-upgrade", opts.v2ray_http_upgrade);
    load_opt(node, "v2ray-http-upgrade-fast-open", opts.v2ray_http_upgrade_fast_open);
}

void from_node(const fkyaml::node& node, shadowTlsPlugin& opts) {
    KeyMatchScope scope(KeyMatch::Case);
    load_opt(node, "host", opts.host);
    load_opt(node, "password", opts.password);
    load_opt(node, "version", opts.version);
    load_present(node, "alpn", opts.alpn);
    load_opt(node, "skip-cert-verify", opts.skip_cert_verify);
    load_opt(node, "fingerprint", opts.fingerprint);
    load_opt(node, "certificate", opts.certificate);
    load_opt(node, "private-key", opts.private_key);
    load_opt(node, "name-cert-verify", opts.name_cert_verify);
}

void from_node(const fkyaml::node& node, trojanSSOpts& opts) {
    load_opt(node, "enabled", opts.enabled);
    load_opt(node, "method", opts.method);
    load_opt(node, "password", opts.password);
}

void from_node(const fkyaml::node& node, realmOpts& opts) {
    load_opt(node, "enable", opts.enable);
    load_opt(node, "server-url", opts.server_url);
    load_opt(node, "token", opts.token);
    load_opt(node, "realm-id", opts.realm_id);
    load_opt(node, "stun-servers", opts.stun_servers);
    load_opt(node, "sni", opts.sni);
    load_opt(node, "skip-cert-verify", opts.skip_cert_verify);
    load_opt(node, "name-cert-verify", opts.name_cert_verify);
    load_opt(node, "fingerprint", opts.fingerprint);
    load_opt(node, "certificate", opts.certificate);
    load_opt(node, "private-key", opts.private_key);
    load_opt(node, "alpn", opts.alpn);
}

void from_node(const fkyaml::node& node, sudokuHttpMask& opts) {
    load_opt(node, "disable", opts.disable);
    load_opt(node, "tls", opts.tls);
    load_opt(node, "host", opts.host);
}

void from_node(const fkyaml::node& node, wgPeer& peer) {
    load_opt(node, "server", peer.server);
    load_opt(node, "port", peer.port);
    load_opt(node, "ip", peer.ip);
    load_opt(node, "ipv6", peer.ipv6);
    load_opt(node, "public-key", peer.public_key);
    load_opt(node, "pre-shared-key", peer.pre_shared_key);
    if (const auto* reserved = clashFind(node, "reserved")) peer.reserved = reserved->get_value<WgReserved>();
    if (const auto* ips = clashFind(node, "allowed-ips")) {
        if (ips->is_string()) {
            peer.allowed_ips.push_back(ips->get_value<std::string>());
        } else if (ips->is_sequence()) {
            for (const auto& ip : ips->as_seq()) {
                if (ip.is_string()) peer.allowed_ips.push_back(ip.get_value<std::string>());
            }
        }
    }
}

void from_node(const fkyaml::node& node, wgAmneziaOpts& opts) {
    load_opt(node, "version", opts.version);
    load_opt(node, "jc", opts.jc);
    load_opt(node, "jmin", opts.jmin);
    load_opt(node, "jmax", opts.jmax);
    load_opt(node, "s1", opts.s1);
    load_opt(node, "s2", opts.s2);
    load_opt(node, "s3", opts.s3);
    load_opt(node, "s4", opts.s4);
    load_opt(node, "h1", opts.h1);
    load_opt(node, "h2", opts.h2);
    load_opt(node, "h3", opts.h3);
    load_opt(node, "h4", opts.h4);
    load_opt(node, "i1", opts.i1);
    load_opt(node, "i2", opts.i2);
    load_opt(node, "i3", opts.i3);
    load_opt(node, "i4", opts.i4);
    load_opt(node, "i5", opts.i5);
    load_opt(node, "j1", opts.j1);
    load_opt(node, "j2", opts.j2);
    load_opt(node, "j3", opts.j3);
    load_opt(node, "itime", opts.itime);
    load_opt(node, "header-protection-key", opts.header_protection_key);
    load_opt(node, "content-padding-addition", opts.content_padding_addition);
    load_opt(node, "rekey-after-time", opts.rekey_after_time);
    load_opt(node, "rekey-timeout", opts.rekey_timeout);
    load_opt(node, "reject-after-time", opts.reject_after_time);
    load_opt(node, "keepalive-timeout", opts.keepalive_timeout);
    load_opt(node, "max-handshake-attempts", opts.max_handshake_attempts);
    load_opt(node, "random-trailers", opts.random_trailers);
    load_opt(node, "disable-cookies", opts.disable_cookies);
}

void from_node(const fkyaml::node& node, Proxies& p) {
    KeyMatchScope scope(KeyMatch::Fold);
    load_opt(node, "name", p.name);
    load_opt(node, "type", p.type);
    load_opt(node, "server", p.server);
    load_opt(node, "port", p.port);
    load_opt(node, "cipher", p.cipher);
    load_opt(node, "uuid", p.uuid);
    load_opt(node, "alterId", p.alterId);
    load_opt(node, "udp", p.udp);
    // A null value says nothing, and a mistyped one is reported as ignored.
    if (const auto* udp = clashFind(node, "udp")) p.has_udp = !udp->is_null() && !p.udp.mistyped;
    load_opt(node, "tls", p.tls);
    load_opt(node, "skip-cert-verify", p.skip_cert_verify);
    load_opt(node, "servername", p.servername);
    load_opt(node, "network", p.network);
    p.network = QString::fromStdString(p.network).trimmed().toLower().toStdString();
    load_opt(node, "ws-opts", p.ws_opts);
    load_opt(node, "ws-headers", p.ws_headers);
    load_opt(node, "xhttp-opts", p.xhttp_opts);
    load_opt(node, "h2-opts", p.h2_opts);
    load_opt(node, "http-opts", p.http_opts);
    load_opt(node, "grpc-opts", p.grpc_opts);
    load_opt(node, "username", p.username);
    load_opt(node, "password", p.password);
    load_opt(node, "headers", p.headers);
    load_opt(node, "sni", p.sni);
    load_opt(node, "alpn", p.alpn);
    load_opt(node, "plugin", p.plugin);
    // Read in place: destroying a copy of an anchored fkYAML node nulls the anchor and every alias of it.
    if (const auto* opts = clashFind(node, "plugin-opts"); p.type == "ss" && opts != nullptr) {
        if (p.plugin == "v2ray-plugin") {
            p.plugin_opts = opts->get_value<v2rayPlugin>();
        } else if (p.plugin == "obfs") {
            const auto simple = opts->get_value<obfs>();
            p.plugin_opts.mode = simple.mode;
            p.plugin_opts.host = simple.host;
        } else if (p.plugin == "shadow-tls") {
            p.shadow_tls_plugin = opts->get_value<shadowTlsPlugin>();
        }
    }
    load_opt(node, "fingerprint", p.fingerprint);
    load_opt(node, "obfs", p.obfs);
    load_opt(node, "protocol", p.protocol);
    load_opt(node, "obfs-param", p.obfs_param);
    load_opt(node, "protocol-param", p.protocol_param);
    load_opt(node, "client-fingerprint", p.client_fingerprint);
    load_opt(node, "flow", p.flow);
    load_opt(node, "packet-encoding", p.packet_encoding);
    load_opt(node, "global-padding", p.global_padding);
    load_opt(node, "authenticated-length", p.authenticated_length);
    load_opt(node, "xudp", p.xudp);
    load_opt(node, "reality-opts", p.reality_opts);
    load_opt(node, "auth-str", p.auth_str);
    load_spelling(node, "auth_str", p.auth_str1, "auth-str", p.auth_str);
    // The spelling Throne has always read wins over mihomo's own, disable-mtu-discovery, which matches by folding.
    load_opt(node, "disable_mtu_discovery", p.disable_mtu_discovery);
    load_opt(node, "down", p.down);
    load_opt(node, "fast-open", p.fast_open);
    load_opt(node, "recv-window", p.recv_window);
    load_opt(node, "recv-window-conn", p.recv_window_conn);
    load_spelling(node, "recv_window", p.recv_window1, "recv-window", p.recv_window);
    load_spelling(node, "recv_window_conn", p.recv_window_conn1, "recv-window-conn", p.recv_window_conn);
    load_opt(node, "up", p.up);
    load_opt(node, "ports", p.ports);
    load_opt(node, "smux", p.smux);
    load_opt(node, "udp-over-tcp", p.udp_over_tcp);
    load_opt(node, "udp-over-tcp-version", p.udp_over_tcp_version);
    load_opt(node, "ip", p.ip);
    load_opt(node, "ipv6", p.ipv6);
    load_opt(node, "public-key", p.public_key);
    load_opt(node, "pre-shared-key", p.pre_shared_key);
    load_opt(node, "private-key", p.private_key);
    load_opt(node, "private-key-passphrase", p.private_key_passphrase);
    load_opt(node, "host-key", p.host_key);
    load_opt(node, "host-key-algorithms", p.host_key_algorithms);
    if (const auto* reserved = clashFind(node, "reserved")) p.reserved = reserved->get_value<WgReserved>();
    load_opt(node, "dialer-proxy", p.dialer_proxy);
    load_opt(node, "peers", p.peers);
    load_opt(node, "workers", p.workers);
    load_opt(node, "persistent-keepalive", p.persistent_keepalive);
    load_opt(node, "keepalive", p.keepalive);
    // A null option leaves mihomo's pointer nil, so it is not AmneziaWG.
    if (const auto* awg = clashFind(node, "amnezia-wg-option"); awg != nullptr && awg->is_mapping()) {
        p.amnezia_wg_option = awg->get_value<wgAmneziaOpts>();
    }
    load_opt(node, "wnoise", p.wnoise);
    load_opt(node, "wnoisecount", p.wnoisecount);
    load_opt(node, "wpayloadsize", p.wpayloadsize);
    load_opt(node, "mtu", p.mtu);
    load_opt(node, "disable-sni", p.disable_sni);
    load_opt(node, "congestion-controller", p.congestion_controller);
    load_opt(node, "udp-relay-mode", p.udp_relay_mode);
    load_opt(node, "udp-over-stream", p.udp_over_stream);
    load_opt(node, "reduce-rtt", p.reduce_rtt);
    load_opt(node, "heartbeat-interval", p.heartbeat_interval);
    load_opt(node, "obfs-password", p.obfs_password);
    load_opt(node, "hop-interval", p.hop_interval);
    load_opt(node, "port-range", p.port_range);
    load_opt(node, "transport", p.transport);
    load_opt(node, "multiplexing", p.multiplexing);
    load_opt(node, "traffic-pattern", p.traffic_pattern);
    load_opt(node, "tfo", p.tfo);
    load_opt(node, "mptcp", p.mptcp);
    load_opt(node, "idle-session-check-interval", p.idle_session_check_interval);
    load_opt(node, "idle-session-timeout", p.idle_session_timeout);
    load_opt(node, "min-idle-session", p.min_idle_session);
    load_opt(node, "encryption", p.encryption);
    load_opt(node, "psk", p.psk);
    load_opt(node, "version", p.version);
    load_opt(node, "obfs-opts", p.obfs_opts);
    load_opt(node, "interface-name", p.interface_name);
    load_opt(node, "routing-mark", p.routing_mark);
    load_opt(node, "ip-version", p.ip_version);
    load_opt(node, "certificate", p.certificate);
    load_opt(node, "name-cert-verify", p.name_cert_verify);
    load_present(node, "ech-opts", p.ech_opts);
    p.has_shadow_tls_opts = clashTlsWrapper(node, "shadow-tls-opts", {"password"}, "version");
    p.has_restls_opts = clashTlsWrapper(node, "restls-opts", {"password", "version-hint", "restls-script"});
    p.has_jls_opts = clashTlsWrapper(node, "jls-opts", {"username", "password"});
    p.has_tlsmirror_opts = clashTlsWrapper(node, "tlsmirror-opts", {"primary-key"});
    load_opt(node, "packet-addr", p.packet_addr);
    load_opt(node, "ss-opts", p.ss_opts);
    load_opt(node, "obfs-protocol", p.obfs_protocol);
    load_opt(node, "up-speed", p.up_speed);
    load_opt(node, "down-speed", p.down_speed);
    load_opt(node, "auth", p.auth);
    load_opt(node, "obfs-min-packet-size", p.obfs_min_packet_size);
    load_opt(node, "obfs-max-packet-size", p.obfs_max_packet_size);
    load_opt(node, "cwnd", p.cwnd);
    load_opt(node, "bbr-profile", p.bbr_profile);
    load_opt(node, "udp-mtu", p.udp_mtu);
    load_opt(node, "handshake-timeout", p.handshake_timeout);
    load_present(node, "realm-opts", p.realm_opts);
    load_opt(node, "initial-stream-receive-window", p.initial_stream_receive_window);
    load_opt(node, "max-stream-receive-window", p.max_stream_receive_window);
    load_opt(node, "initial-connection-receive-window", p.initial_connection_receive_window);
    load_opt(node, "max-connection-receive-window", p.max_connection_receive_window);
    load_opt(node, "token", p.token);
    load_opt(node, "request-timeout", p.request_timeout);
    load_opt(node, "max-udp-relay-packet-size", p.max_udp_relay_packet_size);
    load_opt(node, "max-open-streams", p.max_open_streams);
    load_opt(node, "udp-over-stream-version", p.udp_over_stream_version);
    load_opt(node, "client-metadata", p.client_metadata);
    load_opt(node, "handshake-mode", p.handshake_mode);
    load_opt(node, "mode", p.mode);
    load_opt(node, "reuse", p.reuse);
    load_opt(node, "uri", p.uri);
    load_opt(node, "health-check", p.health_check);
    load_opt(node, "quic", p.quic);
    load_opt(node, "proto", p.proto);
    load_opt(node, "dev", p.dev);
    load_opt(node, "data-ciphers", p.data_ciphers);
    load_opt(node, "data-ciphers-fallback", p.data_ciphers_fallback);
    load_opt(node, "comp-lzo", p.comp_lzo);
    load_opt(node, "ca", p.ca);
    load_opt(node, "cert", p.cert);
    load_opt(node, "key", p.key);
    load_opt(node, "tls-auth", p.tls_auth);
    load_opt(node, "key-direction", p.key_direction);
    load_opt(node, "tls-crypt", p.tls_crypt);
    load_opt(node, "tls-crypt-v2", p.tls_crypt_v2);
    load_opt(node, "ping", p.ping);
    load_opt(node, "ping-restart", p.ping_restart);
    load_opt(node, "hostname", p.hostname);
    load_opt(node, "auth-key", p.auth_key);
    load_opt(node, "control-url", p.control_url);
    load_opt(node, "ephemeral", p.ephemeral);
    load_present(node, "accept-routes", p.accept_routes);
    load_opt(node, "exit-node", p.exit_node);
    load_present(node, "exit-node-allow-lan-access", p.exit_node_allow_lan_access);
    load_opt(node, "server-key", p.server_key);
    load_opt(node, "udp-mode", p.udp_mode);
    load_opt(node, "conns", p.conns);
    load_opt(node, "padding-rate", p.padding_rate);
    load_opt(node, "table-type", p.table_type);
    load_present(node, "httpmask", p.httpmask);
    load_opt(node, "insecure-concurrency", p.insecure_concurrency);
    load_opt(node, "extra-headers", p.extra_headers);
    load_opt(node, "idle-timeout", p.idle_timeout);
    load_opt(node, "tunnel-timeout", p.tunnel_timeout);
}

std::vector<proxyProvider> ReadProxyProviders(const fkyaml::node& providers) {
    std::vector<proxyProvider> out;
    if (!providers.is_mapping()) return out;
    KeyMatchScope scope(KeyMatch::Case);
    for (const auto& [name, value] : providers.as_map()) {
        auto& provider = out.emplace_back();
        clashScalarText(name, provider.name);
        load_opt(value, "type", provider.type);
        load_opt(value, "url", provider.url);
    }
    return out;
}

std::string ProxyName(const fkyaml::node& node) {
    std::string name;
    if (const auto* value = clashFind(node, "name", KeyMatch::Fold)) clashScalarText(*value, name);
    return name;
}

void from_node(const fkyaml::node& node, Clash& c) {
    KeyMatchScope scope(KeyMatch::Exact);
    load_opt(node, "proxies", c.proxies);
    if (const auto* providers = clashFind(node, "proxy-providers")) c.proxy_providers = ReadProxyProviders(*providers);
}

} // namespace clash
