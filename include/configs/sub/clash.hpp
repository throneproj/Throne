#pragma once

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <optional>
#include "3rdparty/fkYAML/node.hpp"

namespace clash {

// A value of the wrong type, reported once when a parser first reads the field: a field the protocol ignores stays silent.
struct Mistyped {
    enum class Expected { Boolean, Integer, Text };
    std::string key;
    std::string text;
    Expected expected = Expected::Boolean;
    bool reported = false;
};

void ReportMistyped(Mistyped& mistyped);

struct MyBool {
    bool value = false;
    std::shared_ptr<Mistyped> mistyped;
    operator bool() const {
        if (mistyped) ReportMistyped(*mistyped);
        return value;
    }
};

struct MyInt {
    int value = 0;
    std::shared_ptr<Mistyped> mistyped;
    operator int() const {
        if (mistyped) ReportMistyped(*mistyped);
        return value;
    }
};

// A text list or map; the items it dropped for being lists or mappings are reported when a parser first reads it.
template <typename Container>
struct TextField {
    Container items;
    std::shared_ptr<std::vector<Mistyped>> dropped;
    const Container& read() const {
        if (dropped) {
            for (auto& item : *dropped) ReportMistyped(item);
        }
        return items;
    }
    operator const Container&() const { return read(); }
    auto begin() const { return read().begin(); }
    auto end() const { return read().end(); }
    bool empty() const { return read().empty(); }
    auto size() const { return read().size(); }
    const auto& operator[](std::size_t index) const { return read()[index]; }
    const auto& front() const { return read().front(); }
    template <typename Key> bool contains(const Key& key) const { return read().contains(key); }
    template <typename Key> const auto& at(const Key& key) const { return read().at(key); }
    template <typename Key> auto find(const Key& key) const { return read().find(key); }
};

using TextList = TextField<std::vector<std::string>>;
using TextMap = TextField<std::map<std::string, std::string>>;
using TextListMap = TextField<std::map<std::string, std::vector<std::string>>>;

// A string is base64, as mihomo decodes it into []uint8; `text` keeps a value that decodes to no byte list.
struct WgReserved {
    std::vector<int> value;
    std::string text;
};

struct echOpts {
    MyBool enable;
    std::string config;
    std::string query_server_name;
};

struct brutalOpts {
    MyBool enabled;
    std::string up;
    std::string down;
};

struct smuxOpts {
    MyBool enabled;
    MyInt max_connections;
    MyInt max_streams;
    MyInt min_streams;
    MyBool padding;
    std::string protocol;
    MyBool only_tcp;
    std::optional<brutalOpts> brutal_opts;
};

struct grpcOpts {
    std::string grpc_service_name;
    std::string grpc_user_agent;
    MyInt ping_interval;
};

struct httpOpts {
    TextListMap headers;
    std::string method;
    TextList path;
};

struct h2Opts {
    TextList host;
    std::string path;
};

struct wsOpts {
    std::string early_data_header_name;
    TextMap headers;
    MyInt max_early_data;
    std::string path;
    MyBool v2ray_http_upgrade;
    MyBool v2ray_http_upgrade_fast_open;
};

struct realityOpts {
    std::string public_key;
    std::string short_id;
    MyBool support_x25519mlkem768;
};

struct xhttpReuseSettings {
    std::string max_concurrency;
    std::string max_connections;
    std::string c_max_reuse_times;
    std::string h_max_request_times;
    std::string h_max_reusable_secs;
    std::string h_keep_alive_period;
};

// The optional values, when unset, take the proxy's own, as mihomo does.
struct xhttpDownloadSettings {
    std::optional<std::string> host;
    std::optional<std::string> path;
    std::optional<TextMap> headers;
    std::string mode;
    std::optional<std::string> server;
    std::optional<MyInt> port;
    std::optional<MyBool> tls;
    std::optional<TextList> alpn;
    std::optional<std::string> servername;
    std::optional<std::string> client_fingerprint;
    // The certificate pin.
    std::optional<std::string> fingerprint;
    std::optional<std::string> certificate;
    std::optional<std::string> private_key;
    std::optional<MyBool> skip_cert_verify;
    std::optional<std::string> name_cert_verify;
    std::optional<echOpts> ech_opts;
    std::optional<realityOpts> reality_opts;
    // As on Proxies.
    bool has_shadow_tls_opts = false;
    bool has_restls_opts = false;
    bool has_jls_opts = false;
    MyBool x_padding_obfs_mode;
    std::string x_padding_key;
    std::string x_padding_header;
    std::string x_padding_placement;
    std::string x_padding_method;
    xhttpReuseSettings reuse_settings;
};

struct xhttpOpts {
    std::string host;
    std::string path;
    std::string mode;
    TextMap headers;
    MyBool no_grpc_header;
    std::string x_padding_bytes;
    MyBool x_padding_obfs_mode;
    std::string x_padding_key;
    std::string x_padding_header;
    std::string x_padding_placement;
    std::string x_padding_method;
    std::string uplink_http_method;
    std::string session_placement;
    std::string session_key;
    std::string session_table;
    std::string session_length;
    std::string seq_placement;
    std::string seq_key;
    std::string uplink_data_placement;
    std::string uplink_data_key;
    std::string uplink_chunk_size;
    std::string sc_max_each_post_bytes;
    std::string sc_min_posts_interval_ms;
    xhttpReuseSettings reuse_settings;
    bool has_download_settings = false;
    xhttpDownloadSettings download_settings;
};

struct obfs {
    std::string mode;
    std::string host;
};

struct v2rayPlugin {
    std::string mode;
    MyBool tls;
    std::string host;
    std::string path;
    // Unset means mihomo's default, on.
    std::optional<MyBool> mux;
    TextMap headers;
    MyBool skip_cert_verify;
    std::string fingerprint;
    std::string certificate;
    std::string private_key;
    std::string name_cert_verify;
    std::optional<echOpts> ech_opts;
    MyBool v2ray_http_upgrade;
    MyBool v2ray_http_upgrade_fast_open;
};

struct shadowTlsPlugin {
    std::string host;
    std::string password;
    // mihomo's default.
    MyInt version{2};
    // Unset means mihomo's default, h2 and http/1.1.
    std::optional<TextList> alpn;
    MyBool skip_cert_verify;
    std::string fingerprint;
    std::string certificate;
    std::string private_key;
    std::string name_cert_verify;
};

// trojan-go's Shadowsocks layer inside the Trojan stream.
struct trojanSSOpts {
    MyBool enabled;
    std::string method;
    std::string password;
};

// The TLS fields are for server-url.
struct realmOpts {
    MyBool enable;
    std::string server_url;
    std::string token;
    std::string realm_id;
    TextList stun_servers;
    std::string sni;
    MyBool skip_cert_verify;
    std::string name_cert_verify;
    std::string fingerprint;
    std::string certificate;
    std::string private_key;
    TextList alpn;
};

struct sudokuHttpMask {
    MyBool disable;
    MyBool tls;
    std::string host;
};

struct wgPeer {
    std::string server;
    MyInt port;
    std::string ip;
    std::string ipv6;
    std::string public_key;
    std::string pre_shared_key;
    std::optional<WgReserved> reserved;
    std::vector<std::string> allowed_ips;
};

// Numbers are kept as text so the WireGuard parser can validate them like its link counterparts.
struct wgAmneziaOpts {
    std::string version;
    std::string jc;
    std::string jmin;
    std::string jmax;
    std::string s1;
    std::string s2;
    std::string s3;
    std::string s4;
    std::string h1;
    std::string h2;
    std::string h3;
    std::string h4;
    std::string i1;
    std::string i2;
    std::string i3;
    std::string i4;
    std::string i5;
    // AmneziaWG 1.5 only.
    std::string j1;
    std::string j2;
    std::string j3;
    std::string itime;
    std::string header_protection_key;
    std::string content_padding_addition;
    std::string rekey_after_time;
    std::string rekey_timeout;
    std::string reject_after_time;
    std::string keepalive_timeout;
    std::string max_handshake_attempts;
    MyBool random_trailers;
    MyBool disable_cookies;
};

struct Proxies {
    std::string name;
    std::string type;
    std::string server;
    MyInt port;
    std::string cipher;
    std::string uuid;
    MyInt alterId;
    MyBool udp;
    // Set when udp holds a valid value. mihomo's default, off, passes the proxy's UDP on to later rules, which sing-box
    // cannot do, so only an explicit false turns UDP off.
    bool has_udp = false;
    // Reads udp first: a mistyped value is reported when it is read, and leaves has_udp off.
    [[nodiscard]] bool TcpOnly() const { return !udp && has_udp; }
    MyBool tls;
    MyBool skip_cert_verify;
    std::string servername;
    std::string network;
    wsOpts ws_opts;
    TextMap ws_headers;
    xhttpOpts xhttp_opts;
    h2Opts h2_opts;
    httpOpts http_opts;
    grpcOpts grpc_opts;
    std::string username;
    std::string password;
    // http's request headers.
    TextMap headers;
    std::string sni;
    TextList alpn;
    std::string plugin;
    // Decoded by `plugin` as mihomo's ss adapter does: all fields for v2ray-plugin, mode and host for obfs.
    v2rayPlugin plugin_opts;
    std::string fingerprint;
    std::string obfs;
    std::string protocol;
    std::string obfs_param;
    std::string protocol_param;
    std::string client_fingerprint;
    std::string flow;
    std::string packet_encoding;
    MyBool global_padding;
    MyBool authenticated_length;
    MyBool xudp;
    realityOpts reality_opts;
    std::string auth_str;
    // The *1 members read only their exact underscore spelling, which the members they back also match.
    std::string auth_str1;
    MyBool disable_mtu_discovery;
    std::string down;
    MyBool fast_open;
    MyInt recv_window;
    MyInt recv_window_conn;
    MyInt recv_window1;
    MyInt recv_window_conn1;
    std::string up;
    std::string ports;
    smuxOpts smux;
    MyBool udp_over_tcp;
    MyInt udp_over_tcp_version;
    std::string ip;
    std::string ipv6;
    std::string public_key;
    std::string pre_shared_key;
    std::string private_key;
    std::string private_key_passphrase;
    TextList host_key;
    TextList host_key_algorithms;
    std::optional<WgReserved> reserved;
    std::string dialer_proxy;
    std::vector<wgPeer> peers;
    MyInt workers;
    std::string persistent_keepalive;
    std::string keepalive;
    std::optional<wgAmneziaOpts> amnezia_wg_option;
    // GFW-knocker Xray's WireGuard noise, which converters copy into Clash entries.
    std::string wnoise;
    std::string wnoisecount;
    std::string wpayloadsize;
    MyInt mtu;
    MyBool disable_sni;
    std::string congestion_controller;
    std::string udp_relay_mode;
    MyBool udp_over_stream;
    MyBool reduce_rtt;
    MyInt heartbeat_interval;
    std::string obfs_password;
    // mihomo's seconds; kept as text so a bare number and a duration both arrive.
    std::string hop_interval;
    std::string port_range;
    std::string transport;
    std::string multiplexing;
    std::string traffic_pattern;
    MyBool tfo;
    MyBool mptcp;
    MyInt idle_session_check_interval;
    MyInt idle_session_timeout;
    MyInt min_idle_session;
    std::string encryption;
    std::string psk;
    MyInt version;
    // Qualified: the plain `obfs` member above shadows the struct name here.
    clash::obfs obfs_opts;
    // Decoded when plugin is shadow-tls.
    shadowTlsPlugin shadow_tls_plugin;
    std::string interface_name;
    MyInt routing_mark;
    std::string ip_version;
    // The mTLS client certificate; its key is private_key.
    std::string certificate;
    std::string name_cert_verify;
    std::optional<echOpts> ech_opts;
    // Set when mihomo wraps TLS in these (a field that turns them on is set), or cannot decode them.
    bool has_shadow_tls_opts = false;
    bool has_restls_opts = false;
    bool has_jls_opts = false;
    bool has_tlsmirror_opts = false;
    MyBool packet_addr;
    trojanSSOpts ss_opts;
    std::string obfs_protocol;
    MyInt up_speed;
    MyInt down_speed;
    // Hysteria v1's base64 auth; OpenVPN's digest.
    std::string auth;
    MyInt obfs_min_packet_size;
    MyInt obfs_max_packet_size;
    MyInt cwnd;
    std::string bbr_profile;
    MyInt udp_mtu;
    MyInt handshake_timeout;
    std::optional<realmOpts> realm_opts;
    // Bytes, as text: mihomo reads them as uint64.
    std::string initial_stream_receive_window;
    std::string max_stream_receive_window;
    std::string initial_connection_receive_window;
    std::string max_connection_receive_window;
    // TUIC v4's.
    std::string token;
    MyInt request_timeout;
    MyInt max_udp_relay_packet_size;
    MyInt max_open_streams;
    MyInt udp_over_stream_version;
    std::string client_metadata;
    std::string handshake_mode;
    std::string mode;
    MyBool reuse;
    std::string uri;
    MyBool health_check;
    MyBool quic;
    std::string proto;
    std::string dev;
    TextList data_ciphers;
    std::string data_ciphers_fallback;
    std::string comp_lzo;
    std::string ca;
    std::string cert;
    std::string key;
    std::string tls_auth;
    std::string key_direction;
    std::string tls_crypt;
    std::string tls_crypt_v2;
    MyInt ping;
    MyInt ping_restart;
    std::string hostname;
    std::string auth_key;
    std::string control_url;
    MyBool ephemeral;
    // Unset keeps tailscale's default.
    std::optional<MyBool> accept_routes;
    std::string exit_node;
    std::optional<MyBool> exit_node_allow_lan_access;
    std::string server_key;
    std::string udp_mode;
    MyInt conns;
    std::string padding_rate;
    std::string table_type;
    std::optional<sudokuHttpMask> httpmask;
    MyInt insecure_concurrency;
    std::string extra_headers;
    MyInt idle_timeout;
    MyInt tunnel_timeout;
};

// An entry of the top-level proxy-providers mapping, named by its key.
struct proxyProvider {
    std::string name;
    std::string type;
    std::string url;
};

struct Clash {
    std::vector<Proxies> proxies;
    std::vector<proxyProvider> proxy_providers;
};

void from_node(const fkyaml::node& node, MyBool& b);
void from_node(const fkyaml::node& node, MyInt& i);
void from_node(const fkyaml::node& node, WgReserved& w);
void from_node(const fkyaml::node& node, echOpts& opts);
void from_node(const fkyaml::node& node, brutalOpts& opts);
void from_node(const fkyaml::node& node, smuxOpts& opts);
void from_node(const fkyaml::node& node, grpcOpts& opts);
void from_node(const fkyaml::node& node, xhttpReuseSettings& opts);
void from_node(const fkyaml::node& node, xhttpDownloadSettings& opts);
void from_node(const fkyaml::node& node, xhttpOpts& opts);
void from_node(const fkyaml::node& node, httpOpts& opts);
void from_node(const fkyaml::node& node, h2Opts& opts);
void from_node(const fkyaml::node& node, wsOpts& opts);
void from_node(const fkyaml::node& node, realityOpts& opts);
void from_node(const fkyaml::node& node, obfs& opts);
void from_node(const fkyaml::node& node, v2rayPlugin& opts);
void from_node(const fkyaml::node& node, shadowTlsPlugin& opts);
void from_node(const fkyaml::node& node, trojanSSOpts& opts);
void from_node(const fkyaml::node& node, realmOpts& opts);
void from_node(const fkyaml::node& node, sudokuHttpMask& opts);
void from_node(const fkyaml::node& node, wgPeer& peer);
void from_node(const fkyaml::node& node, wgAmneziaOpts& opts);
void from_node(const fkyaml::node& node, Proxies& p);
void from_node(const fkyaml::node& node, Clash& c);

// The value of the top-level proxy-providers key.
std::vector<proxyProvider> ReadProxyProviders(const fkyaml::node& providers);

// A proxies entry's name as Proxies::name reads it; empty when there is none.
std::string ProxyName(const fkyaml::node& node);

// mihomo runs these in place of the entry's TLS handshake (Trojan-Go's ss-opts inside it); reports the first one set.
bool ReportTlsWrapper(const Proxies& p, const char* protocol);

} // namespace clash
