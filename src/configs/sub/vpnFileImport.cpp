#include "include/configs/sub/vpnFileImport.hpp"

#include <QFileInfo>
#include <QHostAddress>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QXmlStreamReader>

#include "include/configs/common/utils.h"
#include "include/configs/generate.h"
#include "include/configs/outbounds/openconnect.h"
#include "include/configs/outbounds/openvpn.h"
#include "include/configs/sub/SubscriptionScan.hpp"
#include "include/global/Validation.hpp"

#include <algorithm>
#include <climits>

namespace Configs {
    // Unity build: an anonymous namespace shares one TU with its neighbours, hence the prefix.
    namespace {
        constexpr int kOvpnDefaultPort = 1194;

        struct vpnfiDirective {
            QStringList args;
            QString inlineTag;
            QStringList inlineBody;
        };

        struct vpnfiRemote {
            QString host;
            int port = 0;
            QString network;
        };

        struct vpnfiHostEntry {
            QString name;
            QString address;
            QString group;
            QString protocol;
            QStringList fingerprints;
        };

        // parse_line treats `#`/`;` as a comment only where a parameter would start.
        QStringList vpnfiTokenize(const QString& line)
        {
            static const QRegularExpression drive(R"((?:^|=)[A-Za-z]:(?:$|\\))");
            QStringList tokens;
            QString token;
            QChar quote;
            bool inToken = false;
            bool windowsPath = false;
            qsizetype searched = 0;
            // Searches only what the token gained since the last call.
            const auto isWindowsPath = [&] {
                if (!windowsPath) windowsPath = token.indexOf(drive, std::max<qsizetype>(0, searched - 3)) >= 0;
                searched = token.size();
                return windowsPath;
            };
            for (int i = 0; i < line.size(); i++) {
                const auto ch = line[i];
                if (quote != QChar()) {
                    if (ch == quote) {
                        quote = QChar();
                        continue;
                    }
                    if (ch == '\\' && quote == '"' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) {
                        token += line[++i];
                        continue;
                    }
                    token += ch;
                    continue;
                }
                if (ch.isSpace()) {
                    if (inToken) {
                        tokens += token;
                        token.clear();
                        inToken = false;
                        windowsPath = false;
                        searched = 0;
                    }
                    continue;
                }
                if (!inToken && (ch == '#' || ch == ';')) break;
                inToken = true;
                if (ch == '"' || ch == '\'') {
                    quote = ch;
                    continue;
                }
                if (ch == '\\' && i + 1 < line.size()) {
                    // The separators of an unquoted Windows path stay.
                    if (line[i + 1] != '\\' && !line[i + 1].isSpace() && isWindowsPath()) token += ch;
                    token += line[++i];
                    continue;
                }
                token += ch;
            }
            if (inToken) tokens += token;
            return tokens;
        }

        QList<vpnfiDirective> vpnfiReadOvpnDirectives(const QString& body)
        {
            QList<vpnfiDirective> result;
            const auto lines = body.split('\n');
            QString pending;
            for (int i = 0; i < lines.size(); i++) {
                auto trimmed = lines[i];
                trimmed.remove('\r');
                trimmed = trimmed.trimmed();
                if (pending.isEmpty() && trimmed.size() > 2 && trimmed.startsWith('<') && trimmed.endsWith('>') &&
                    !trimmed.startsWith("</")) {
                    vpnfiDirective item;
                    item.inlineTag = trimmed.mid(1, trimmed.size() - 2).trimmed();
                    const auto closing = "</" + item.inlineTag + ">";
                    for (i++; i < lines.size(); i++) {
                        auto inner = lines[i];
                        inner.remove('\r');
                        inner = inner.trimmed();
                        if (inner == closing) break;
                        item.inlineBody += inner;
                    }
                    while (!item.inlineBody.isEmpty() && item.inlineBody.constLast().isEmpty()) item.inlineBody.removeLast();
                    while (!item.inlineBody.isEmpty() && item.inlineBody.constFirst().isEmpty()) item.inlineBody.removeFirst();
                    result += item;
                    continue;
                }
                if (trimmed.endsWith('\\') && !trimmed.endsWith("\\\\")) {
                    pending += trimmed.chopped(1);
                    pending += ' ';
                    continue;
                }
                const auto full = pending + trimmed;
                pending.clear();
                if (auto args = vpnfiTokenize(full); !args.isEmpty()) result += vpnfiDirective{args, {}, {}};
            }
            if (!pending.isEmpty()) {
                if (auto args = vpnfiTokenize(pending); !args.isEmpty()) result += vpnfiDirective{args, {}, {}};
            }
            return result;
        }

        // Keeps a directive's value only when the endpoint accepts it; otherwise the note says why it was dropped.
        bool vpnfiAccept(const QString& key, const QString& value, const QString& message, QStringList& notes)
        {
            if (message.isEmpty()) return true;
            notes << QObject::tr("Ignored %1 %2: %3").arg(key, value, message);
            return false;
        }

        // sing-box wants a duration string where `.ovpn` writes bare seconds.
        QString vpnfiDuration(const QString& key, const QString& value, QStringList& notes)
        {
            bool ok = false;
            const auto seconds = value.toLongLong(&ok);
            if (ok && seconds >= 0) return seconds > 0 ? QString::number(seconds) + "s" : QString();
            if (!ok && IsValidDuration(value)) return value;
            notes << QObject::tr("Ignored an unreadable value: %1 %2").arg(key, value);
            return {};
        }

        // The core knows the canonical upper-case names; unsupported offers are dropped from the negotiation list.
        QStringList vpnfiDataCiphers(const QString& key, const QString& value, QStringList& notes)
        {
            QStringList ciphers;
            for (const auto& name : value.split(':', Qt::SkipEmptyParts)) {
                // OpenVPN 2.6 marks an optional cipher with '?'; the core takes only the bare name.
                auto upper = name.trimmed().toUpper();
                if (upper.startsWith('?')) upper.remove(0, 1);
                if (vpnfiAccept(key, name, Checks::OpenVPNCipherName(upper), notes)) ciphers << upper;
            }
            return ciphers;
        }

        // parseSubnet takes both the /24 and the /255.255.255.0 spelling.
        QString vpnfiPrefix(const QString& address, const QString& mask)
        {
            const auto parsed = QHostAddress::parseSubnet(address + "/" + mask);
            if (parsed.second < 0 || parsed.first.isNull()) return {};
            return parsed.first.toString() + "/" + QString::number(parsed.second);
        }

        QString vpnfiNormalizePrefix(const QString& prefix)
        {
            const auto parsed = QHostAddress::parseSubnet(prefix);
            if (parsed.second < 0 || parsed.first.isNull()) return {};
            return parsed.first.toString() + "/" + QString::number(parsed.second);
        }

        // Only local full paths are looked up: Windows sends the user's login to the host of a network path.
        bool vpnfiFileExists(const QString& path)
        {
#ifdef Q_OS_WIN
            const bool local = path.size() > 3 && path[0].isLetter() && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
#else
            const bool local = path.startsWith('/');
#endif
            return local && QFileInfo(path).isFile();
        }

        void vpnfiNoteFiles(QStringList paths, bool ownText, QStringList& notes)
        {
            paths.removeAll(QString());
            paths.removeDuplicates();
            if (ownText) paths.removeIf(vpnfiFileExists);
            if (paths.isEmpty()) return;
            notes << QObject::tr("File contents not imported: %1. Paste them in the profile editor, or set the full path under Advanced.").arg(paths.join(", "));
        }

        // The endpoint wants 64 bare lowercase hex characters, not colon-separated.
        QString vpnfiFingerprint(const QString& raw)
        {
            const auto hex = Checks::OpenVPNNormalizeFingerprint(raw);
            return !hex.isEmpty() && Checks::OpenVPNFingerprint(hex).isEmpty() ? hex : QString();
        }

        QString vpnfiNetwork(const QString& proto)
        {
            const auto value = proto.toLower();
            if (value == "udp" || value == "udp4" || value == "udp6" || value == "tcp" || value == "tcp4" || value == "tcp6") {
                return value;
            }
            if (value == "tcp-client") return "tcp";
            if (value == "tcp4-client") return "tcp4";
            if (value == "tcp6-client") return "tcp6";
            return {};
        }

        bool vpnfiRouteKeyword(const QString& value)
        {
            return value == "vpn_gateway" || value == "net_gateway" || value == "remote_host" || value == "default" ||
                   value == "dhcp";
        }

        vpnfiRemote vpnfiParseRemote(const QStringList& args)
        {
            vpnfiRemote remote;
            if (args.size() < 2) return remote;
            remote.host = args[1];
            for (int i = 2; i < args.size() && i < 4; i++) {
                bool numeric = false;
                if (const auto port = args[i].toInt(&numeric); numeric && port > 0) remote.port = port;
                else if (auto network = vpnfiNetwork(args[i]); !network.isEmpty()) remote.network = network;
            }
            return remote;
        }

        // No endpoint equivalent, or the endpoint already behaves this way.
        const QSet<QString> vpnfiOvpnIgnored = {
            "allow-recursive-routing", "auth-nocache", "auth-token", "auth-token-user", "bind", "block-outside-dns",
            "client", "connect-retry", "connect-retry-max", "connect-timeout", "daemon", "dco", "dev-node", "dh",
            "dhcp-option", "dhcp-release", "dhcp-renew", "disable-dco", "down", "down-pre", "echo", "errors-to-stderr",
            "fast-io", "float", "group", "hash-size", "ifconfig-noexec", "ifconfig-nowarn", "ipchange", "key-method",
            "log", "log-append", "lport", "machine-readable-output", "max-routes", "mode", "mssfix-default", "mtu-disc",
            "mtu-test", "multihome", "mute", "mute-replay-warnings", "ncp-disable", "nice", "nobind", "opt-verify",
            "passtos", "persist-key", "persist-local-ip", "persist-remote-ip", "persist-tun", "ping-timer-rem", "pull",
            "push-peer-info", "rcvbuf", "register-dns", "remap-usr1", "remote-random-hostname", "resolv-retry",
            "route-delay", "route-method", "route-pre-down", "route-up", "script-security", "server-poll-timeout",
            "service", "setenv-safe", "single-session", "sndbuf", "socket-flags", "status", "suppress-timestamps",
            "syslog", "tls-client", "tls-exit", "tls-verify", "topology-subnet", "tran-window", "tun-mtu-extra",
            "txqueuelen", "up", "up-delay", "up-restart", "user", "verb", "windows-driver", "writepid",
        };

        // Recognised, but nothing in the endpoint carries them.
        const QSet<QString> vpnfiOvpnUnsupported = {
            "askpass", "capath", "cryptoapicert", "engine", "extra-certs",
            "inactive", "link-mtu", "management", "management-hold", "management-query-passwords", "no-replay",
            "ping-exit", "pkcs11-id", "pkcs11-providers", "providers", "tls-ciphersuites",
            "tls-crypt-v2-verify", "tls-export-cert", "x509-track", "x509-username-field",
        };

        const QSet<QString> vpnfiOvpnServerOnly = {
            "client-config-dir", "ifconfig-pool", "push", "server", "server-bridge", "tls-server",
        };
    }

    bool ParseOvpnConfig(const QString& body, openvpn& out, QStringList* problems, bool ownText)
    {
        QStringList notes;
        const auto directives = vpnfiReadOvpnDirectives(body);
        const auto flush = [&notes, problems] {
            if (problems != nullptr) *problems += notes;
        };
        if (directives.isEmpty()) {
            notes << QObject::tr("Empty OpenVPN configuration.");
            flush();
            return false;
        }

        out.servers.clear();
        out.address.clear();
        out.routes.clear();
        out.data_ciphers.clear();
        out.pull_filters.clear();
        out.redirect_gateway_flags.clear();
        out.tls->peer_fingerprint.clear();
        out.tls->remote_certificate_ku.clear();

        QList<vpnfiRemote> remotes;
        int defaultPort = 0;
        QString keyDirection;
        QString legacyCipher;
        QString ifconfigLocal;
        QString ifconfigSecond;
        QString fatal;
        QString clientCertSwitch;
        QString friendlyName;
        bool needsLogin = false;

        // OpenVPN Connect keeps its display name in a comment, which the tokenizer drops.
        for (const auto& line : body.split('\n')) {
            auto trimmed = line.trimmed();
            if (!trimmed.startsWith('#')) continue;
            trimmed = trimmed.mid(1).trimmed();
            const auto prefix = QStringLiteral("OVPN_FRIENDLY_PROFILE_NAME=");
            if (trimmed.startsWith(prefix)) friendlyName = trimmed.mid(prefix.size()).trimmed();
        }

        for (const auto& item : directives) {
            if (!fatal.isEmpty()) break;

            if (!item.inlineTag.isEmpty()) {
                const auto& tag = item.inlineTag;
                if (tag == "connection") {
                    vpnfiRemote remote;
                    QString blockNetwork;
                    int blockPort = 0;
                    for (const auto& line : item.inlineBody) {
                        const auto args = vpnfiTokenize(line);
                        if (args.isEmpty()) continue;
                        if (args[0] == "remote") remote = vpnfiParseRemote(args);
                        else if (args[0] == "proto" && args.size() > 1) blockNetwork = vpnfiNetwork(args[1]);
                        else if ((args[0] == "port" || args[0] == "rport") && args.size() > 1) blockPort = args[1].toInt();
                    }
                    if (remote.host.isEmpty()) {
                        notes << QObject::tr("<connection> block without a remote, skipped.");
                        continue;
                    }
                    if (remote.network.isEmpty()) remote.network = blockNetwork;
                    if (remote.port == 0) remote.port = blockPort;
                    remotes += remote;
                    continue;
                }
                if (tag == "ca") out.tls->certificate = item.inlineBody;
                else if (tag == "cert") out.tls->client_certificate = item.inlineBody;
                else if (tag == "key") out.tls->client_key = item.inlineBody;
                else if (tag == "tls-auth" || tag == "tls-crypt" || tag == "tls-crypt-v2") {
                    out.tls->control_wrap->type = QString(tag).replace('-', '_');
                    out.tls->control_wrap->key = item.inlineBody;
                } else if (tag == "secret") {
                    out.mode = "static_key";
                    out.static_key = item.inlineBody;
                } else if (tag == "auth-user-pass") {
                    needsLogin = true;
                    if (!item.inlineBody.isEmpty()) out.username = item.inlineBody[0];
                    if (item.inlineBody.size() > 1) out.password = item.inlineBody[1];
                } else if (tag == "peer-fingerprint") {
                    for (const auto& line : item.inlineBody) {
                        if (auto hex = vpnfiFingerprint(line); !hex.isEmpty()) out.tls->peer_fingerprint += hex;
                        else notes << QObject::tr("Ignored an unreadable peer fingerprint: %1").arg(line);
                    }
                } else if (tag == "pkcs12") {
                    fatal = QObject::tr("PKCS#12 bundles are not supported; export the CA, certificate and key as PEM.");
                } else {
                    notes << QObject::tr("Ignored inline block: <%1>").arg(tag);
                }
                continue;
            }

            const auto& args = item.args;
            const auto key = args[0];
            const auto value = args.size() > 1 ? args[1] : QString();

            if (vpnfiOvpnServerOnly.contains(key)) {
                fatal = QObject::tr("This is an OpenVPN server configuration (%1), not a client profile.").arg(key);
                continue;
            }
            if (key == "pkcs12") {
                fatal = QObject::tr("PKCS#12 bundles are not supported; export the CA, certificate and key as PEM.");
                continue;
            }
            if (key == "dev" || key == "dev-type") {
                if (value.startsWith("tap")) {
                    fatal = QObject::tr("TAP (layer 2) tunnels are not supported; only `dev tun` profiles can be imported.");
                }
                continue;
            }
            if (key == "mode") {
                if (value == "server") {
                    fatal = QObject::tr("This is an OpenVPN server configuration (mode server), not a client profile.");
                }
                continue;
            }

            if (key == "remote") {
                if (auto remote = vpnfiParseRemote(args); !remote.host.isEmpty()) remotes += remote;
                continue;
            }
            if (key == "proto") {
                if (auto network = vpnfiNetwork(value); !network.isEmpty()) out.network = network;
                else if (value.endsWith("-server")) fatal = QObject::tr("`proto %1` is a server transport.").arg(value);
                else notes << QObject::tr("Unknown transport: proto %1").arg(value);
                continue;
            }
            if (key == "port" || key == "rport") {
                if (vpnfiAccept(key, value, Validation::Port(value), notes)) defaultPort = value.toInt();
                continue;
            }
            if (key == "remote-random") {
                out.remote_random = true;
                continue;
            }

            if (key == "ifconfig" && args.size() > 2) {
                ifconfigLocal = args[1];
                ifconfigSecond = args[2];
                continue;
            }
            if (key == "ifconfig-ipv6" && args.size() > 1) {
                if (auto prefix = vpnfiNormalizePrefix(args[1]); !prefix.isEmpty()) out.address += args[1];
                else notes << QObject::tr("Ignored an unreadable IPv6 interface address: %1").arg(args[1]);
                if (args.size() > 2) out.peer_address_ipv6 = args[2];
                continue;
            }
            if (key == "topology") {
                out.topology = value;
                continue;
            }
            if (key == "auth-retry") {
                out.auth_retry = value;
                continue;
            }
            if (key == "auth-user-pass") {
                needsLogin = true;
                if (!value.isEmpty() && value != "[inline]") {
                    notes << QObject::tr("Credentials live in %1; enter them in the profile editor.").arg(value);
                }
                continue;
            }
            // OpenVPN 3 reads both as a client-side "log in without a client certificate"; 2.x has no such switch.
            if (key == "client-cert-not-required") {
                clientCertSwitch = key;
                continue;
            }
            if (key == "setenv") {
                const auto setting = args.size() > 2 ? args[2] : QString();
                if (value == "CLIENT_CERT" && setting == "0") clientCertSwitch = "setenv CLIENT_CERT 0";
                else if (value == "FRIENDLY_NAME" && !setting.isEmpty()) friendlyName = setting;
                continue;
            }
            if (key == "static-challenge") {
                out.static_challenge = value;
                if (args.size() > 2) out.static_challenge_echo = args[2] == "1";
                continue;
            }
            if (key == "key-direction") {
                keyDirection = value == "1" ? "client" : value == "0" ? "server" : QString();
                continue;
            }
            if (key == "secret") {
                out.mode = "static_key";
                if (!value.isEmpty() && value != "[inline]") out.static_key_path = value;
                if (args.size() > 2) keyDirection = args[2] == "1" ? "client" : args[2] == "0" ? "server" : QString();
                continue;
            }

            if (key == "ca" || key == "cert" || key == "key" || key == "crl-verify") {
                if (value.isEmpty() || value == "[inline]") continue;
                if (key == "ca") out.tls->certificate_path = value;
                else if (key == "cert") out.tls->client_certificate_path = value;
                else if (key == "key") out.tls->client_key_path = value;
                else {
                    out.tls->crl_path = value;
                    if (args.size() > 2 && args[2] == "dir") {
                        notes << QObject::tr("A hash-directory CRL is not supported; point `crl-verify` at a PEM or DER file.");
                    }
                }
                continue;
            }
            if (key == "tls-auth" || key == "tls-crypt" || key == "tls-crypt-v2") {
                out.tls->control_wrap->type = QString(key).replace('-', '_');
                if (!value.isEmpty() && value != "[inline]") out.tls->control_wrap->key_path = value;
                if (key == "tls-auth" && args.size() > 2) {
                    keyDirection = args[2] == "1" ? "client" : args[2] == "0" ? "server" : QString();
                }
                continue;
            }
            // It pins the certificate above the server's, which the endpoint cannot do.
            if (key == "verify-hash") {
                notes << QObject::tr("`verify-hash` was ignored; the server is still checked against the CA certificate.");
                continue;
            }
            if (key == "peer-fingerprint") {
                if (auto hex = vpnfiFingerprint(value); !hex.isEmpty()) out.tls->peer_fingerprint += hex;
                else notes << QObject::tr("Ignored an unreadable peer fingerprint: %1").arg(value);
                continue;
            }
            if (key == "remote-cert-tls") {
                out.tls->remote_certificate_tls = value;
                continue;
            }
            if (key == "remote-cert-ku") {
                for (int i = 1; i < args.size(); i++) out.tls->remote_certificate_ku += args[i];
                continue;
            }
            if (key == "remote-cert-eku") {
                out.tls->remote_certificate_eku = value;
                continue;
            }
            if (key == "ns-cert-type") {
                out.tls->ns_certificate_type = value;
                continue;
            }
            if (key == "verify-x509-name") {
                out.tls->server_name = value;
                out.tls->server_name_type = args.size() > 2 ? args[2] : QStringLiteral("subject");
                continue;
            }
            if (key == "tls-version-min" || key == "tls-version-max") {
                (key == "tls-version-min" ? out.tls->version_min : out.tls->version_max) = value;
                continue;
            }
            // Without them the endpoint's default suites and groups apply.
            if (key == "tls-cipher") {
                const auto suites = Checks::OpenVPNNormalizeTlsCipher(value);
                if (vpnfiAccept(key, value, Checks::OpenVPNTlsCipher(suites), notes)) out.tls->cipher = suites;
                continue;
            }
            if (key == "tls-groups") {
                const auto groups = value.trimmed().toUpper();
                if (vpnfiAccept(key, value, Checks::OpenVPNTlsGroups(groups), notes)) out.tls->groups = groups;
                continue;
            }
            if (key == "tls-cert-profile") {
                out.tls->certificate_profile = value;
                continue;
            }

            if (key == "cipher") {
                legacyCipher = value.trimmed().toUpper();
                continue;
            }
            if (key == "data-ciphers" || key == "ncp-ciphers") {
                out.data_ciphers = vpnfiDataCiphers(key, value, notes);
                continue;
            }
            if (key == "data-ciphers-fallback") {
                const auto cipher = value.trimmed().toUpper();
                if (vpnfiAccept(key, value, Checks::OpenVPNCipherName(cipher), notes)) out.data_ciphers_fallback = cipher;
                continue;
            }
            if (key == "auth") {
                out.auth = value.trimmed().toUpper();
                continue;
            }
            if (key == "mssfix") {
                if (value.isEmpty()) continue;
                if (value == "0") out.mss_fix_disabled = true;
                else if (vpnfiAccept(key, value, Validation::Int(value, 0, 65535), notes)) {
                    out.mss_fix = value.toInt();
                    if (args.size() > 2 && (args[2] == "mtu" || args[2] == "fixed")) out.mss_fix_mode = args[2];
                }
                continue;
            }
            if (key == "fragment") {
                if (vpnfiAccept(key, value, Checks::OpenVPNFragment(value), notes)) out.fragment = value.toInt();
                continue;
            }
            if (key == "replay-window") {
                if (vpnfiAccept(key, value, Checks::OpenVPNReplayWindow(value), notes)) out.replay_window = value.toInt();
                if (args.size() > 2) {
                    const auto window = vpnfiDuration(key, args[2], notes);
                    if (vpnfiAccept(key, args[2], Checks::OpenVPNReplayWindowTime(window), notes)) out.replay_window_time = window;
                }
                continue;
            }
            if (key == "compress") {
                const auto mode = value.toLower();
                // The endpoint spells `compress lzo` as the identical comp-lzo mode.
                if (mode == "lzo") out.compression_lzo = "yes";
                else if (mode.isEmpty()) out.compression = "stub";
                else if (mode == "migrate") out.compression = "none";
                else out.compression = mode;
                continue;
            }
            if (key == "comp-lzo") {
                out.compression_lzo = value.isEmpty() ? QStringLiteral("adaptive") : value.toLower();
                continue;
            }
            if (key == "allow-compression") {
                out.allow_compression = value.toLower();
                continue;
            }

            if (key == "route-nopull") {
                out.route_no_pull = true;
                continue;
            }
            if (key == "pull-filter" && args.size() > 2) {
                auto filter = std::make_shared<OpenVPNPullFilter>();
                filter->action = args[1];
                filter->text = args[2];
                out.pull_filters += filter;
                continue;
            }
            if (key == "route" && args.size() > 1) {
                if (vpnfiRouteKeyword(args[1])) {
                    notes << QObject::tr("Ignored a symbolic route target: route %1").arg(args[1]);
                    continue;
                }
                QString prefix;
                int next = 2;
                if (args[1].contains('/')) {
                    prefix = vpnfiNormalizePrefix(args[1]);
                } else if (args.size() > 2 && !vpnfiRouteKeyword(args[2]) && !vpnfiPrefix(args[1], args[2]).isEmpty()) {
                    prefix = vpnfiPrefix(args[1], args[2]);
                    next = 3;
                } else {
                    prefix = vpnfiPrefix(args[1], "255.255.255.255");
                }
                if (prefix.isEmpty()) {
                    notes << QObject::tr("Ignored an unreadable route: %1").arg(args.mid(1).join(' '));
                    continue;
                }
                if (!out.routes.contains(prefix)) out.routes += prefix;
                // OpenVPN also takes a host name here; the endpoint needs an address.
                if (args.size() > next && !vpnfiRouteKeyword(args[next]) && out.route_gateway.isEmpty() &&
                    vpnfiAccept(key, args[next], Validation::Ip(args[next]), notes)) {
                    out.route_gateway = args[next];
                }
                if (args.size() > next + 1 && out.route_metric == 0 &&
                    vpnfiAccept(key, args[next + 1], Validation::Int(args[next + 1], 0, INT_MAX), notes)) {
                    out.route_metric = args[next + 1].toInt();
                }
                continue;
            }
            if (key == "route-ipv6" && args.size() > 1) {
                if (auto prefix = vpnfiNormalizePrefix(args[1]); !prefix.isEmpty()) {
                    if (!out.routes.contains(prefix)) out.routes += prefix;
                } else {
                    notes << QObject::tr("Ignored an unreadable route: %1").arg(args.mid(1).join(' '));
                }
                continue;
            }
            if (key == "route-gateway") {
                if (!vpnfiRouteKeyword(value) &&
                    vpnfiAccept(key, value, Validation::Ip(value, Validation::Family::Any, Validation::Empty::Allowed), notes)) {
                    out.route_gateway = value;
                }
                continue;
            }
            if (key == "route-metric") {
                if (vpnfiAccept(key, value, Validation::Int(value, 0, INT_MAX), notes)) out.route_metric = value.toInt();
                continue;
            }
            if (key == "redirect-gateway" || key == "redirect-private") {
                if (key == "redirect-gateway") out.redirect_gateway = true;
                else out.redirect_private = true;
                for (int i = 1; i < args.size(); i++) {
                    const auto flag = args[i].toLower();
                    // Host-route exceptions for the DHCP and DNS servers; Throne routes per connection, so they never apply.
                    if (flag == "bypass-dhcp" || flag == "bypass-dns") continue;
                    if (flag == "block-local") {
                        notes << QObject::tr("redirect-gateway flag has no sing-box equivalent: %1").arg(flag);
                        continue;
                    }
                    if (!out.redirect_gateway_flags.contains(flag)) out.redirect_gateway_flags += flag;
                }
                continue;
            }
            if (key == "block-ipv6") {
                out.block_ipv6 = true;
                continue;
            }

            if (key == "keepalive" && args.size() > 2) {
                out.ping_interval = vpnfiDuration(key, args[1], notes);
                out.ping_restart = vpnfiDuration(key, args[2], notes);
                continue;
            }
            if (key == "ping") {
                out.ping_interval = vpnfiDuration(key, value, notes);
                continue;
            }
            if (key == "ping-restart") {
                if (value == "0") out.ping_restart_disabled = true;
                else out.ping_restart = vpnfiDuration(key, value, notes);
                continue;
            }
            if (key == "reneg-sec") {
                if (value == "0") out.renegotiate_disabled = true;
                else out.renegotiate_interval = vpnfiDuration(key, value, notes);
                continue;
            }
            if (key == "reneg-bytes") {
                if (vpnfiAccept(key, value, Validation::Int(value, 0, LLONG_MAX), notes)) out.renegotiate_bytes = value.toLongLong();
                continue;
            }
            if (key == "reneg-pkts") {
                if (vpnfiAccept(key, value, Validation::Int(value, 0, LLONG_MAX), notes)) out.renegotiate_packets = value.toLongLong();
                continue;
            }
            if (key == "tls-timeout") {
                out.tls_timeout = vpnfiDuration(key, value, notes);
                continue;
            }
            if (key == "hand-window") {
                out.handshake_window = vpnfiDuration(key, value, notes);
                continue;
            }
            if (key == "explicit-exit-notify") {
                if (value.isEmpty()) out.explicit_exit_notify = 1;
                else if (vpnfiAccept(key, value, Validation::Int(value, 0, INT_MAX), notes)) out.explicit_exit_notify = value.toInt();
                continue;
            }
            if (key == "tun-mtu") {
                if (vpnfiAccept(key, value, Validation::Int(value, 0, 65535), notes)) out.mtu = value.toInt();
                continue;
            }
            if (key == "scramble") {
                fatal = QObject::tr("`scramble` is a patched OpenVPN obfuscation that the OpenVPN endpoint does not implement, so the server would refuse every connection.");
                continue;
            }
            if (key == "http-proxy" || key == "socks-proxy") {
                notes << QObject::tr("`%1` was ignored, so this profile connects to the server directly. To keep the proxy, add it as its own profile and build a chain profile with the proxy first and this profile last.").arg(key);
                continue;
            }
            // Options of the proxy reported above.
            if (key == "http-proxy-option" || key == "http-proxy-retry" || key == "socks-proxy-retry") continue;

            if (vpnfiOvpnIgnored.contains(key)) continue;
            if (vpnfiOvpnUnsupported.contains(key)) {
                notes << QObject::tr("Not supported by the OpenVPN endpoint, ignored: %1").arg(key);
                continue;
            }
            notes << QObject::tr("Unknown OpenVPN directive, ignored: %1").arg(key);
        }

        if (!fatal.isEmpty()) {
            notes << fatal;
            flush();
            return false;
        }

        auto& tls = *out.tls;
        if (!clientCertSwitch.isEmpty()) {
            const bool dropped = !tls.client_certificate.isEmpty() || !tls.client_certificate_path.isEmpty() ||
                                 !tls.client_key.isEmpty() || !tls.client_key_path.isEmpty();
            tls.client_certificate.clear();
            tls.client_certificate_path.clear();
            tls.client_key.clear();
            tls.client_key_path.clear();
            if (dropped) {
                notes << QObject::tr("`%1` turns the client certificate off; it was dropped and the server has to accept "
                                     "password login.").arg(clientCertSwitch);
            }
        }
        // The core, like OpenVPN 2.x, refuses a lone certificate or key; OpenVPN 3 only tolerates it behind the switch.
        const bool hasClientCert = !tls.client_certificate.isEmpty() || !tls.client_certificate_path.isEmpty();
        const bool hasClientKey = !tls.client_key.isEmpty() || !tls.client_key_path.isEmpty();
        if (hasClientCert != hasClientKey) {
            notes << (hasClientCert ? QObject::tr("`cert` without a `key`: add the private key, or "
                                                  "`client-cert-not-required` for password-only login.")
                                    : QObject::tr("`key` without a `cert`: add the client certificate."));
            flush();
            return false;
        }

        for (auto& remote : remotes) {
            if (remote.port == 0) remote.port = defaultPort > 0 ? defaultPort : kOvpnDefaultPort;
        }
        if (remotes.isEmpty()) {
            notes << QObject::tr("No `remote` server in the OpenVPN configuration.");
            flush();
            return false;
        }
        // `server`/`server_port` and `servers` conflict in the core.
        if (remotes.size() == 1) {
            out.server = toAceHost(remotes[0].host);
            out.server_port = remotes[0].port;
            if (!remotes[0].network.isEmpty()) out.network = remotes[0].network;
        } else {
            out.server.clear();
            out.server_port = 0;
            for (const auto& remote : remotes) {
                auto entry = std::make_shared<OpenVPNRemote>();
                entry->server = toAceHost(remote.host);
                entry->server_port = remote.port;
                entry->network = remote.network;
                out.servers += entry;
            }
        }
        if (!friendlyName.isEmpty()) out.name = friendlyName;
        if (out.name.isEmpty()) out.name = remotes[0].host;

        if (!ifconfigLocal.isEmpty() && !ifconfigSecond.isEmpty()) {
            // Only `--topology subnet` makes the second argument a netmask.
            const bool masked = out.topology == "subnet" || ifconfigSecond.startsWith("255.");
            const auto parsed = QHostAddress::parseSubnet(ifconfigLocal + "/" + (masked ? ifconfigSecond : QStringLiteral("32")));
            if (parsed.second >= 0) out.address += ifconfigLocal + "/" + QString::number(parsed.second);
            else notes << QObject::tr("Ignored an unreadable interface address: %1").arg(ifconfigLocal);
            if (!masked) out.peer_address = ifconfigSecond;
        }

        // `key-direction` binds to the control-channel wrap in TLS mode, the secret otherwise.
        if (!keyDirection.isEmpty()) {
            if (out.tls->control_wrap->type == "tls_auth") out.tls->control_wrap->direction = keyDirection;
            else if (out.mode == "static_key") out.key_direction = keyDirection;
        }
        // Outside static-key mode `cipher` is the pre-negotiation data cipher.
        if (!legacyCipher.isEmpty()) {
            if (out.mode == "static_key") out.cipher = legacyCipher;
            else if (out.data_ciphers_fallback.isEmpty() &&
                     vpnfiAccept("cipher", legacyCipher, Checks::OpenVPNCipherName(legacyCipher), notes)) {
                out.data_ciphers_fallback = legacyCipher;
            }
        }
        if (!out.tls->remote_certificate_eku.isEmpty() && !out.tls->remote_certificate_tls.isEmpty()) {
            notes << QObject::tr("`remote-cert-eku` replaces `remote-cert-tls`; the latter was dropped.");
            out.tls->remote_certificate_tls.clear();
        }
        // The core asks for a missing login only under `auth-retry interact`, whatever the file says about retries.
        if (needsLogin && out.password.isEmpty() && out.mode != "static_key") out.auth_retry = "interact";
        // A redirect-gateway config is a full tunnel, not a management network.
        if (out.redirect_gateway && !out.route_no_pull) out.only_advertised_routes = false;

        // Every inline value conflicts with its own *_path in the core.
        if (!out.tls->certificate.isEmpty()) out.tls->certificate_path.clear();
        if (!out.tls->client_certificate.isEmpty()) out.tls->client_certificate_path.clear();
        if (!out.tls->client_key.isEmpty()) out.tls->client_key_path.clear();
        if (!out.tls->control_wrap->key.isEmpty()) out.tls->control_wrap->key_path.clear();
        if (!out.static_key.isEmpty()) out.static_key_path.clear();
        vpnfiNoteFiles({tls.certificate_path, tls.client_certificate_path, tls.client_key_path, tls.control_wrap->key_path,
                        tls.crl_path, out.static_key_path}, ownText, notes);

        flush();
        return true;
    }

    bool ParseOvpnConfig(const QString& body, openvpn& out)
    {
        return ParseOvpnConfig(body, out, nullptr);
    }

    namespace {
        bool vpnfiOcOptionHasValue(const QString& name)
        {
            static const QSet<QString> set = {
                "authgroup", "base-mtu", "cafile", "cert-expire-warning", "certificate", "compression", "config",
                "cookie", "csd-user", "csd-wrapper", "dpd", "dtls-local-port", "force-dpd", "force-trojan",
                "form-entry", "gnutls-priority", "http-auth", "interface", "key-password", "key-type",
                "local-hostname", "localname", "mca-certificate", "mca-key", "mca-key-password", "mtu", "os",
                "pid-file", "protocol", "proxy", "proxy-auth", "queue-len", "reconnect-timeout", "resolve", "script",
                "server", "servercert", "setuid", "sni", "sslkey", "token-mode", "token-secret", "user", "useragent",
                "user-agent", "usergroup", "version-string", "xmlconfig",
            };
            return set.contains(name);
        }

        const QSet<QString> vpnfiOcIgnored = {
            "authenticate", "background", "cert-expire-warning", "config", "cookie-on-stdin", "cookieonly",
            "csd-user", "deflate", "dump-http-traffic", "gnutls-debug", "gnutls-priority", "help", "interface",
            "key-password-from-fsid", "key-type", "libproxy", "no-deflate", "no-proxy", "non-inter", "passtos",
            "passwd-on-stdin", "pid-file", "printcookie", "quiet", "resolve", "script", "script-tun", "setuid",
            "syslog", "timestamp", "verbose", "version", "xmlconfig",
        };

        // Kept apart so only an unknown option may swallow a detached argument.
        const QSet<QString> vpnfiOcFlags = {
            "allow-insecure-crypto", "disable-ipv6", "juniper", "no-compression", "no-dtls", "no-external-auth",
            "no-http-keepalive", "no-passwd", "no-system-trust", "no-xmlpost", "pfs",
        };

        QString vpnfiOcLongName(QChar shortName)
        {
            switch (shortName.toLatin1()) {
                case 'b': return "background";
                case 'C': return "cookie";
                case 'c': return "certificate";
                case 'e': return "cert-expire-warning";
                case 'F': return "form-entry";
                case 'g': return "usergroup";
                case 'h': return "help";
                case 'i': return "interface";
                case 'k': return "sslkey";
                case 'l': return "syslog";
                case 'm': return "mtu";
                case 'p': return "key-password";
                case 'P': return "proxy";
                case 'Q': return "queue-len";
                case 'q': return "quiet";
                case 'S': return "script-tun";
                case 's': return "script";
                case 't': return "token-mode";
                case 'U': return "setuid";
                case 'u': return "user";
                case 'V': return "version";
                case 'v': return "verbose";
                case 'x': return "xmlconfig";
                default: return {};
            }
        }

        void vpnfiApplyOcOption(openconnect& out, const QString& name, const QString& value, bool hasValue, QStringList& notes, QString& fatal)
        {
            if (name == "protocol") {
                static const QSet<QString> flavors = {"anyconnect", "nc", "gp", "pulse", "f5", "fortinet"};
                // Another flavor would speak AnyConnect to the server, which never connects.
                if (const auto flavor = value.toLower(); flavors.contains(flavor)) out.flavor = flavor;
                else fatal = QObject::tr("The OpenConnect protocol \"%1\" is not supported; use anyconnect, nc, gp, pulse, f5 or fortinet.").arg(value);
                return;
            }
            if (name == "juniper") {
                out.flavor = "nc";
                return;
            }
            if (name == "server") {
                out.SetServerUrl(value);
                return;
            }
            if (name == "user") {
                out.username = value;
                return;
            }
            if (name == "authgroup") {
                out.auth_group = value;
                return;
            }
            if (name == "usergroup") {
                out.server_path = value;
                return;
            }
            if (name == "cookie") {
                out.cookie = value;
                return;
            }
            if (name == "certificate") {
                out.tls->client_certificate_path = value;
                return;
            }
            if (name == "sslkey") {
                out.tls->client_key_path = value;
                return;
            }
            if (name == "key-password") {
                out.tls->client_key_password = value;
                return;
            }
            if (name == "mca-certificate") {
                out.tls->mca_certificate_path = value;
                return;
            }
            if (name == "mca-key") {
                out.tls->mca_key_path = value;
                return;
            }
            if (name == "mca-key-password") {
                out.tls->mca_key_password = value;
                return;
            }
            if (name == "cafile") {
                out.tls->certificate_authority_path = value;
                return;
            }
            if (name == "servercert") {
                if (!value.isEmpty()) out.tls->peer_fingerprint += value;
                return;
            }
            if (name == "no-system-trust") {
                out.tls->system_trust_disabled = true;
                return;
            }
            if (name == "sni") {
                out.tls->server_name = value;
                return;
            }
            if (name == "no-dtls") {
                out.no_udp = true;
                return;
            }
            if (name == "dtls-local-port") {
                if (vpnfiAccept(name, value, Validation::Port(value), notes)) out.dtls_local_port = value.toInt();
                return;
            }
            if (name == "compression") {
                if (const auto mode = value.toLower(); mode == "none") out.compression_disabled = true;
                else if (mode == "stateless" || mode == "all") out.compression_mode = mode;
                else notes << QObject::tr("Unknown compression mode, ignored: %1").arg(value);
                return;
            }
            if (name == "no-compression") {
                out.compression_disabled = true;
                return;
            }
            if (name == "disable-ipv6") {
                out.ipv6_disabled = true;
                return;
            }
            if (name == "no-http-keepalive") {
                out.http_keepalive_disabled = true;
                return;
            }
            if (name == "no-xmlpost") {
                out.xml_post_disabled = true;
                return;
            }
            if (name == "no-external-auth") {
                out.external_auth_disabled = true;
                return;
            }
            if (name == "no-passwd") {
                out.password_authentication_disabled = true;
                return;
            }
            if (name == "pfs") {
                out.pfs = true;
                return;
            }
            if (name == "allow-insecure-crypto") {
                out.allow_insecure_crypto = true;
                return;
            }
            if (name == "mtu") {
                if (vpnfiAccept(name, value, Validation::Int(value, 0, 65535), notes)) out.mtu = value.toInt();
                return;
            }
            if (name == "base-mtu") {
                if (vpnfiAccept(name, value, Validation::Int(value, 0, 65535), notes)) out.base_mtu = value.toInt();
                return;
            }
            if (name == "dpd" || name == "force-dpd") {
                const auto interval = vpnfiDuration(name, value, notes);
                // The core raises a shorter interval to 2s itself.
                if (const auto ns = Validation::ParseDurationNs(interval).value_or(0); ns > 0 && ns < 2000000000LL) {
                    notes << QObject::tr("Raised %1 %2 to 2s, the shortest interval the endpoint uses.").arg(name, value);
                    out.dpd_interval = "2s";
                } else {
                    out.dpd_interval = interval;
                }
                return;
            }
            if (name == "reconnect-timeout") {
                out.reconnect_timeout = vpnfiDuration(name, value, notes);
                return;
            }
            if (name == "force-trojan") {
                out.trojan_interval = vpnfiDuration(name, value, notes);
                return;
            }
            if (name == "queue-len") {
                if (vpnfiAccept(name, value, Validation::Int(value, 0, INT_MAX), notes)) out.queue_length = value.toInt();
                return;
            }
            if (name == "useragent" || name == "user-agent") {
                out.user_agent = value;
                return;
            }
            if (name == "version-string") {
                out.version = value;
                return;
            }
            if (name == "local-hostname" || name == "localname") {
                out.local_hostname = value;
                return;
            }
            if (name == "os") {
                static const QSet<QString> reported = {"linux", "linux-64", "win", "mac-intel", "android", "apple-ios"};
                if (reported.contains(value.toLower())) out.reported_os = value.toLower();
                else notes << QObject::tr("Unknown reported OS, ignored: %1").arg(value);
                return;
            }
            if (name == "csd-wrapper") {
                out.csd->wrapper_path = value;
                return;
            }
            if (name == "token-mode") {
                // OpenConnect's `rsa` is the endpoint's `stoken`.
                const auto mode = value.toLower();
                if (mode == "rsa" || mode == "stoken") out.token->mode = "stoken";
                else if (mode == "totp" || mode == "hotp" || mode == "oidc") out.token->mode = mode;
                else notes << QObject::tr("Unsupported token mode, ignored: %1").arg(value);
                return;
            }
            if (name == "token-secret") {
                if (value.startsWith('@')) out.token->secret_path = value.mid(1);
                else out.token->secret = value;
                return;
            }
            if (name == "form-entry") {
                const auto colon = value.indexOf(':');
                const auto equals = value.indexOf('=', colon + 1);
                if (colon < 0 || equals < 0) {
                    notes << QObject::tr("Expected --form-entry=FORM:OPTION=VALUE, ignored: %1").arg(value);
                    return;
                }
                auto entry = std::make_shared<OpenConnectFormEntry>();
                entry->form_id = value.left(colon);
                entry->name = value.mid(colon + 1, equals - colon - 1);
                entry->value = value.mid(equals + 1);
                out.form_entries += entry;
                return;
            }
            if (name == "proxy" || name == "proxy-auth" || name == "http-auth") {
                notes << QObject::tr("Configure a proxy through Throne's chain instead, ignored: %1").arg(name);
                return;
            }
            if (vpnfiOcIgnored.contains(name)) return;
            notes << QObject::tr("Unknown OpenConnect option, ignored: %1").arg(hasValue ? name + "=" + value : name);
        }

        // Word processors turn the dashes of an option into a long one.
        QString vpnfiOcDashes(const QString& token)
        {
            qsizetype length = 0;
            bool longDash = false;
            for (; length < token.size(); length++) {
                const auto code = token[length].unicode();
                if (code == '-') continue;
                if ((code < 0x2010 || code > 0x2015) && code != 0x2212) break;
                longDash = true;
            }
            if (!longDash || length == token.size()) return token;
            return (token.size() - length == 1 ? "-" : "--") + token.mid(length);
        }

        // `words` receives the arguments that belong to no option; the last one names the server.
        void vpnfiWalkOcArgs(const QStringList& argv, openconnect& out, QStringList& words, QStringList& notes, QString& fatal)
        {
            static const QSet<QString> shellOperators = {"|", "||", "|&", "&", "&&", ";", "2>"};
            QString group;
            const auto apply = [&](const QString& name, const QString& value, bool hasValue) {
                if (name == "usergroup") group = value;
                vpnfiApplyOcOption(out, name, value, hasValue, notes, fatal);
            };
            for (int i = 0; i < argv.size(); i++) {
                if (i == 0 && argv[i] == "openconnect") continue;
                const auto token = vpnfiOcDashes(argv[i]);
                if (shellOperators.contains(token.left(2)) || token.startsWith('<') || token.startsWith('>')) break;
                if (token.startsWith("--")) {
                    auto name = token.mid(2);
                    QString value;
                    bool hasValue = false;
                    if (const auto equals = name.indexOf('='); equals >= 0) {
                        value = name.mid(equals + 1);
                        name = name.left(equals);
                        hasValue = true;
                    } else if (vpnfiOcOptionHasValue(name) && i + 1 < argv.size()) {
                        value = argv[++i];
                        hasValue = true;
                    } else if (!vpnfiOcFlags.contains(name) && !vpnfiOcIgnored.contains(name) && i + 1 < argv.size() &&
                               (i + 2 < argv.size() || !words.isEmpty()) && !argv[i + 1].startsWith('-')) {
                        // Swallow a detached value only while a trailing positional is left, or behind the server.
                        value = argv[++i];
                        hasValue = true;
                    }
                    apply(name, value, hasValue);
                    continue;
                }
                if (token.size() > 1 && token.startsWith('-')) {
                    for (int c = 1; c < token.size(); c++) {
                        const auto name = vpnfiOcLongName(token[c]);
                        if (name.isEmpty()) {
                            notes << QObject::tr("Unknown OpenConnect option, ignored: -%1").arg(token[c]);
                            break;
                        }
                        if (!vpnfiOcOptionHasValue(name)) {
                            apply(name, {}, false);
                            continue;
                        }
                        QString value;
                        if (c + 1 < token.size()) value = token.mid(c + 1);
                        else if (i + 1 < argv.size()) value = argv[++i];
                        apply(name, value, true);
                        break;
                    }
                    continue;
                }
                words += token;
                out.SetServerUrl(token);
            }
            // `--usergroup` outranks the URL path whichever came first.
            if (!group.isEmpty()) out.server_path = group;
        }

        // OpenConnect looks for a key that is not named in the certificate file.
        void vpnfiOcKeyFromCertificate(const QString& certificate, QString& key, QString& fatal)
        {
            if (!key.isEmpty() || !fatal.isEmpty()) return;
            if (certificate.endsWith(".p12", Qt::CaseInsensitive) || certificate.endsWith(".pfx", Qt::CaseInsensitive)) {
                fatal = QObject::tr("PKCS#12 bundles are not supported; export the CA, certificate and key as PEM.");
                return;
            }
            // Smart cards and the system store are addressed by a URI.
            if (!certificate.startsWith("pkcs11:") && !certificate.startsWith("system:")) key = certificate;
        }

        bool vpnfiLooksLikeXml(const QString& text)
        {
            return text.startsWith("<?xml") || text.contains("<AnyConnectProfile") || text.contains("<ServerList");
        }

        struct vpnfiOcScan
        {
            QStringList words;
            bool server = false; // named by --server
            bool login = false;  // names the protocol or the user
            bool endsInWord = false;
        };

        vpnfiOcScan vpnfiScanOcCommand(const QString& command)
        {
            openconnect parsed;
            vpnfiOcScan scan;
            QStringList notes;
            QString fatal;
            const auto argv = vpnfiTokenize(command);
            vpnfiWalkOcArgs(argv, parsed, scan.words, notes, fatal);
            scan.server = scan.words.isEmpty() && !parsed.server.isEmpty();
            scan.login = !parsed.flavor.isEmpty() || !parsed.username.isEmpty() || !fatal.isEmpty();
            scan.endsInWord = !scan.words.isEmpty() && scan.words.last() == argv.last();
            return scan;
        }

        bool vpnfiIsOcServer(const QString& word, bool oneWord)
        {
            static const QRegularExpression re(R"(^(https?://)?(?:[^/?#@\s]*@)?(\[[0-9a-f:.]+\]|[\w.-]+)(?::\d{1,5})?(?:[/?].*)?$)",
                                               QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
            if (word.contains("::") && QHostAddress(word).protocol() == QHostAddress::IPv6Protocol) return true;
            const auto match = re.match(word);
            if (!match.hasMatch()) return false;
            auto host = match.captured(2);
            if (!match.captured(1).isEmpty() || host.startsWith('[')) return true;
            if (!host.contains('.')) return oneWord || host.compare("localhost", Qt::CaseInsensitive) == 0;
            if (host.endsWith('.')) host.chop(1);
            const auto labels = host.split('.');
            if (labels.size() == 4 && QHostAddress(host).protocol() == QHostAddress::IPv4Protocol) return true;
            // A version number is no host.
            return labels.size() > 1 && labels.last().size() > 1 && labels.last()[0].isLetter() && !labels.contains(QString());
        }

        bool vpnfiStartsWithOption(const QString& line)
        {
            static const QRegularExpression re(R"(^(?:--?|[\x{2010}-\x{2015}\x{2212}]-?)[A-Za-z])");
            return re.match(line).hasMatch();
        }

        // Tells a command from a sentence such as "openconnect works" or "openconnect needs --protocol=gp".
        bool vpnfiIsOcCommand(const QString& command, bool bareOptions)
        {
            const auto scan = vpnfiScanOcCommand(command);
            if (scan.words.isEmpty()) return scan.server || scan.login;
            return scan.words.size() == 1 && vpnfiIsOcServer(scan.words.first(), scan.login && scan.endsInWord && !bareOptions);
        }

        // Whether a command that was broken without a backslash goes on in the next line.
        bool vpnfiOcContinues(const QString& command, const QString& next)
        {
            const auto joined = vpnfiScanOcCommand(command + ' ' + next);
            if (vpnfiStartsWithOption(next)) return joined.words.size() <= 1;
            const auto scan = vpnfiScanOcCommand(command);
            if (scan.server || !scan.words.isEmpty()) return false;
            return joined.words.isEmpty() || (joined.words.size() == 1 && vpnfiIsOcServer(joined.words.first(), false));
        }

        // The command of a line without the list mark, prompt, sudo and path in front; empty for any other line.
        QString vpnfiReadOcLine(const QString& line, bool bareOptions)
        {
            static const QRegularExpression re(
                R"re(^(?:(?:[-*+]|\d+[.)])\s+)?)re"
                R"re((?:.*?((?<!`)`++|[|;&:]\s+|\x{FF1A}\s*))??)re"
                R"re((?:(?:PS )?[A-Za-z]:\\[^>`]*>\s*|(?:[\w.-]+@[\w.-]+(?:[:\s]\s*[^\s$%#>`]*)?|\[[^\]`]*\]|~|\w+-[\d.]+)?\s*[$%#>\x{276F}\x{279C}]\s+)?)re"
                R"re((?:(?:sudo|doas|pkexec|gsudo|env|exec|nohup)\s+(?:(?:-[ugpCDRTUrt]\s+|-)\S+\s+|\w+=\S*\s+)*+)*+)re"
                R"re((?:(?!https?:)(?:"[^"`]*[\\/]|'[^'`]*[\\/]|[^\s|;&`"']*[\\/]))?)re"
                R"re(openconnect(?:\.exe)?["']?(?=\s|`|$)(.*)$)re");
            // A link keeps its name, whatever the name says.
            const bool named = line.size() < 4096 && line.contains("openconnect") && Subscription::scan::linkScheme(line.toStdString()).empty();
            if (const auto match = named ? re.match(line) : QRegularExpressionMatch(); match.hasMatch()) {
                auto args = match.captured(2);
                if (match.captured(1).startsWith('`')) args = args.section('`', 0, 0);
                return "openconnect " + args.trimmed();
            }
            return bareOptions && vpnfiStartsWithOption(line) ? "openconnect " + line : QString();
        }

        QList<OpenConnectPart> vpnfiSplitOcCommands(const QStringList& lines, bool bareOptions, bool rootPrompt)
        {
            static const QRegularExpression lineBreak(R"((?:\\|\s[\^`])$)");
            const auto isComment = [](const QString& line) { return line.isEmpty() || line.startsWith('#'); };
            QList<OpenConnectPart> parts;
            QStringList other;
            const auto addOther = [&] {
                if (!other.isEmpty()) parts += OpenConnectPart{other.join('\n'), false};
                other.clear();
            };
            for (qsizetype i = 0; i < lines.size(); i++) {
                const auto line = lines[i].trimmed();
                const bool commented = line.startsWith("# ");
                if (isComment(line) && !(commented && rootPrompt)) continue;
                auto command = vpnfiReadOcLine(commented ? line.mid(2).trimmed() : line, bareOptions && !commented);
                auto last = i;
                // Every line is joined and read again, so the number of lines has a limit.
                for (auto next = i + 1; next < std::min(lines.size(), i + 32) && !command.isEmpty(); next++) {
                    const auto text = lines[next].trimmed();
                    if (isComment(text)) continue;
                    const bool broken = command.contains(lineBreak);
                    if (broken) command.chop(1);
                    if (!(broken && next == last + 1) && !vpnfiOcContinues(command, text)) break;
                    command += ' ' + text;
                    last = next;
                }
                if (command.contains(lineBreak)) command.chop(1);
                if (!command.isEmpty() && vpnfiIsOcCommand(command, vpnfiStartsWithOption(line))) {
                    addOther();
                    parts += OpenConnectPart{command, true};
                } else {
                    for (auto at = i; at <= last; at++) {
                        if (!isComment(lines[at].trimmed())) other += lines[at];
                    }
                }
                i = last;
            }
            addOther();
            return parts;
        }

        bool vpnfiReadAnyConnectHosts(const QString& xml, QList<vpnfiHostEntry>& out, QStringList& notes)
        {
            QXmlStreamReader reader(xml);
            vpnfiHostEntry current;
            bool inEntry = false;
            while (!reader.atEnd()) {
                const auto token = reader.readNext();
                // Untrusted input: a DTD is the only place entities are declared.
                if (token == QXmlStreamReader::DTD) {
                    notes << QObject::tr("An AnyConnect profile carrying a DTD is not accepted.");
                    return false;
                }
                if (token == QXmlStreamReader::StartElement) {
                    const auto element = reader.name().toString();
                    if (element.compare("HostEntry", Qt::CaseInsensitive) == 0) {
                        current = {};
                        inEntry = true;
                        continue;
                    }
                    if (!inEntry) continue;
                    const auto text = reader.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                    if (text.isEmpty()) continue;
                    if (element.compare("HostName", Qt::CaseInsensitive) == 0) current.name = text;
                    else if (element.compare("HostAddress", Qt::CaseInsensitive) == 0) current.address = text;
                    else if (element.compare("UserGroup", Qt::CaseInsensitive) == 0) current.group = text;
                    else if (element.compare("PrimaryProtocol", Qt::CaseInsensitive) == 0) current.protocol = text;
                    else if (element.endsWith("CertificateHash", Qt::CaseInsensitive)) current.fingerprints += text;
                    continue;
                }
                if (token == QXmlStreamReader::EndElement && inEntry &&
                    reader.name().toString().compare("HostEntry", Qt::CaseInsensitive) == 0) {
                    out += current;
                    current = {};
                    inEntry = false;
                }
            }
            if (reader.hasError()) {
                notes << QObject::tr("Malformed AnyConnect profile: %1").arg(reader.errorString());
                return false;
            }
            if (out.isEmpty()) {
                notes << QObject::tr("The AnyConnect profile lists no host entry.");
                return false;
            }
            return true;
        }

        bool vpnfiApplyHostEntry(const vpnfiHostEntry& entry, openconnect& out, QStringList& notes)
        {
            const auto address = entry.address.isEmpty() ? entry.name : entry.address;
            if (address.isEmpty()) {
                notes << QObject::tr("Skipped a host entry without an address.");
                return false;
            }
            if (entry.protocol.compare("IPsec", Qt::CaseInsensitive) == 0) {
                notes << QObject::tr("Skipped \"%1\": IKEv2/IPsec is not spoken by the OpenConnect endpoint.").arg(address);
                return false;
            }
            out.flavor = "anyconnect";
            out.SetServerUrl(address);
            if (out.server.isEmpty()) {
                notes << QObject::tr("Skipped an unreadable host address: %1").arg(address);
                return false;
            }
            if (!entry.group.isEmpty()) out.server_path = entry.group;
            out.name = entry.name.isEmpty() ? address : entry.name;
            for (const auto& fingerprint : entry.fingerprints) out.tls->peer_fingerprint += fingerprint;
            return true;
        }
    }

    bool ParseAnyConnectXml(const QString& xml, QList<std::shared_ptr<openconnect>>& out, QStringList* problems)
    {
        QStringList notes;
        QList<vpnfiHostEntry> entries;
        if (!vpnfiReadAnyConnectHosts(xml, entries, notes)) {
            if (problems != nullptr) *problems += notes;
            return false;
        }
        for (const auto& entry : entries) {
            auto host = std::make_shared<openconnect>();
            if (vpnfiApplyHostEntry(entry, *host, notes)) out += host;
        }
        if (problems != nullptr) *problems += notes;
        return !out.isEmpty();
    }

    QList<OpenConnectPart> SplitOpenConnectCommands(const QString& text)
    {
        // A list of options without the word openconnect has to name the protocol; array is refused later with its reason.
        static const QRegularExpression protocol(R"((?:^|\s)(?:--|[\x{2010}-\x{2015}\x{2212}]-?)protocol[= ](?:anyconnect|nc|gp|pulse|f5|fortinet|array)\b)");
        const bool bareOptions = text.contains(protocol);
        if (!bareOptions && !text.contains("openconnect")) return {};
        const auto lines = text.split('\n');
        const auto isCommand = [](const OpenConnectPart& part) { return part.command; };
        // `#` is a comment beside other commands, and the prompt of root otherwise.
        for (const bool rootPrompt : {false, true}) {
            const auto parts = vpnfiSplitOcCommands(lines, bareOptions, rootPrompt);
            if (std::any_of(parts.begin(), parts.end(), isCommand)) return parts;
        }
        return {};
    }

    bool ParseOpenConnectProfile(const QString& text, openconnect& out, QStringList* problems, bool ownText)
    {
        QStringList notes;
        const auto flush = [&notes, problems] {
            if (problems != nullptr) *problems += notes;
        };
        const auto body = text.trimmed();
        if (body.isEmpty()) {
            notes << QObject::tr("Empty OpenConnect profile.");
            flush();
            return false;
        }

        if (vpnfiLooksLikeXml(body)) {
            QList<vpnfiHostEntry> entries;
            if (!vpnfiReadAnyConnectHosts(body, entries, notes)) {
                flush();
                return false;
            }
            for (const auto& entry : entries) {
                if (!vpnfiApplyHostEntry(entry, out, notes)) continue;
                flush();
                return true;
            }
            notes << QObject::tr("The AnyConnect profile has no host entry this endpoint can use.");
            flush();
            return false;
        }

        out.tls->peer_fingerprint.clear();
        out.form_entries.clear();

        QStringList argv;
        if (body.startsWith("openconnect ")) {
            argv = vpnfiTokenize(body);
        } else {
            for (const auto& line : body.split('\n')) {
                const auto text = line.trimmed();
                if (text.isEmpty() || text.startsWith('#') || text.startsWith(';')) continue;
                // OpenConnect's next_option(): the name ends at whitespace or '=', then whitespace and one '=' are skipped,
                // and the rest is the value as it stands.
                qsizetype from = 0;
                while (from < text.size() && !text[from].isSpace() && text[from] != '=') from++;
                const auto name = text.left(from);
                bool equals = false;
                while (from < text.size() && (text[from].isSpace() || (text[from] == '=' && !equals))) {
                    if (text[from] == '=') equals = true;
                    from++;
                }
                const auto value = text.mid(from);
                if (equals || !value.isEmpty()) argv += "--" + name + "=" + value;
                // An empty argument keeps the walk from taking the next line as the value.
                else if (vpnfiOcOptionHasValue(name)) argv += "--" + name + "=";
                else if (vpnfiOcFlags.contains(name) || vpnfiOcIgnored.contains(name)) argv += "--" + name;
                // A lone word that names no option is the bare server address.
                else argv += name;
            }
        }
        if (argv.isEmpty()) {
            notes << QObject::tr("No OpenConnect options found.");
            flush();
            return false;
        }
        QString fatal;
        QStringList words;
        vpnfiWalkOcArgs(argv, out, words, notes, fatal);
        auto& tls = *out.tls;
        vpnfiOcKeyFromCertificate(tls.client_certificate_path, tls.client_key_path, fatal);
        vpnfiOcKeyFromCertificate(tls.mca_certificate_path, tls.mca_key_path, fatal);
        if (!fatal.isEmpty()) {
            notes << fatal;
            flush();
            return false;
        }

        if (out.server.isEmpty()) {
            notes << QObject::tr("No OpenConnect server address found.");
            flush();
            return false;
        }
        if (out.name.isEmpty()) out.name = out.server;
        if (!tls.client_certificate.isEmpty()) tls.client_certificate_path.clear();
        if (!tls.client_key.isEmpty()) tls.client_key_path.clear();
        if (!tls.certificate_authority.isEmpty()) tls.certificate_authority_path.clear();
        if (!out.token->secret.isEmpty()) out.token->secret_path.clear();
        vpnfiNoteFiles({tls.certificate_authority_path, tls.client_certificate_path, tls.client_key_path, tls.mca_certificate_path,
                        tls.mca_key_path, out.token->secret_path}, ownText, notes);
        flush();
        return true;
    }

    bool ParseOpenConnectProfile(const QString& text, openconnect& out)
    {
        return ParseOpenConnectProfile(text, out, nullptr);
    }
}
