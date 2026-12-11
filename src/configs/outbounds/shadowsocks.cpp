#include "include/configs/outbounds/shadowsocks.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUrlQuery>
#include <algorithm>
#include <optional>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // Share links use either base64 alphabet.
        QString shadowsocksDecodeBase64(const QString &text) {
            auto decoded = DecodeB64IfValid(text, QByteArray::Base64UrlEncoding);
            if (decoded.isEmpty()) decoded = DecodeB64IfValid(text, QByteArray::Base64Encoding);
            return QString::fromUtf8(decoded);
        }

        // The core matches method names exactly; links and subscriptions often upper-case them, and mihomo drops "-ietf".
        QString shadowsocksMethodName(const QString &method) {
            const QString name = method.trimmed().toLower();
            if (name == "chacha20-poly1305") return QStringLiteral("chacha20-ietf-poly1305");
            if (name == "xchacha20-poly1305") return QStringLiteral("xchacha20-ietf-poly1305");
            return name;
        }

        QString shadowsocksShadowTlsSteps() {
            return QCoreApplication::translate("Validation", "Throne runs Shadowsocks over ShadowTLS as a chain: add a ShadowTLS profile for this server, then a chain with that profile first and a Shadowsocks profile with this method and password second.");
        }

        // 3x-ui writes Xray's stream settings into ss:// links; the core's Shadowsocks has only SIP003 plugins.
        bool shadowsocksPlainStream(const QUrlQuery &query) {
            const auto value = [&query](const QString &key) { return query.queryItemValue(key, QUrl::FullyDecoded).trimmed().toLower(); };
            const auto refuse = [](const QString &field, const QString &text) {
                ParseDiag::Error(field, QCoreApplication::translate("Validation", "sing-box's Shadowsocks has no Xray transports or TLS. Import the server's Xray configuration instead."), text);
                return false;
            };
            if (const auto type = value("type"); !type.isEmpty() && type != "tcp" && type != "raw") return refuse("type", type);
            if (const auto header = value("headerType"); header == "http") return refuse("headerType", header);
            if (const auto security = value("security"); !security.isEmpty() && security != "none") return refuse("security", security);
            return true;
        }

        // udp_over_tcp is a bool or {enabled, version}; the core knows versions 1 and 2.
        void shadowsocksUot(const QJsonValue &value, bool &enabled, int &version) {
            if (value.isBool()) enabled = value.toBool();
            if (!value.isObject()) return;
            const auto object = value.toObject();
            enabled = object["enabled"].toBool();
            version = object["version"].toInt();
            if (version < 0 || version > 2) {
                ParseDiag::Warn("udp_over_tcp.version", QCoreApplication::translate("Validation", "Unknown UDP over TCP version, so version 2 was used. Use 1 or 2."), QString::number(version));
                version = 0;
            }
        }

        // The core takes tcp, udp or a list of them; both means the empty default.
        QString shadowsocksNetwork(const QJsonValue &value) {
            QStringList items;
            if (value.isArray()) {
                for (const auto &item : value.toArray()) items << item.toString().trimmed().toLower();
                items.removeAll(QString());
            } else {
                items = Validation::Items(value.toString().toLower(), Validation::Split::Comma);
            }
            if (std::all_of(items.begin(), items.end(), [](const QString &item) { return item == "tcp" || item == "udp"; }))
                return items.contains("tcp") && items.contains("udp") ? QString() : items.value(0);
            ParseDiag::Warn("network", QCoreApplication::translate("Validation", "Unknown network, so both TCP and UDP are used. Use tcp or udp."), items.join(','));
            return {};
        }

        // sing-box transport/sip003/args.go ParsePluginOptions: ';'-separated key[=value], backslash escapes, first value wins.
        QString shadowsocksPluginArgs(const QString &opts, QHash<QString, QString> &args) {
            const qsizetype n = opts.size();
            qsizetype i = 0;
            const auto read = [&](const QString &terms, QString &out) {
                for (; i < n && !terms.contains(opts[i]); ++i) {
                    if (opts[i] == u'\\' && ++i == n) return false;
                    out += opts[i];
                }
                return true;
            };
            const auto dangling = [] { return QCoreApplication::translate("Validation", "A backslash at the end has nothing to escape."); };
            while (i < n) {
                QString key, value = QStringLiteral("1");
                if (!read(QStringLiteral("=;"), key)) return dangling();
                if (key.isEmpty()) return QCoreApplication::translate("Validation", "Every option needs a name, as in obfs=http;obfs-host=example.com.");
                if (i < n && opts[i] == u'=') {
                    ++i;
                    value.clear();
                    if (!read(QStringLiteral(";"), value)) return dangling();
                }
                ++i;
                if (!args.contains(key)) args.insert(key, value);
            }
            return {};
        }

        // A value for shadowsocksPluginArgs: its separators and the backslash itself are escaped.
        QString shadowsocksPluginValue(const QString &value) {
            QString out;
            for (const QChar c : value) {
                if (c == u'\\' || c == u';' || c == u'=') out += u'\\';
                out += c;
            }
            return out;
        }

        // mihomo's Host for both Clash plugins when the entry sets none; the core would send cloudfront.com or none.
        QString clashPluginHost(const std::string &host) {
            return host.empty() ? QStringLiteral("bing.com") : QString::fromStdString(host);
        }

        // strconv.Atoi: one optional + or - sign, then decimal digits, no spaces.
        bool shadowsocksAtoi(const QString &text) {
            const bool plus = text.startsWith(u'+');
            const QString rest = plus ? text.mid(1) : text;
            return rest == rest.trimmed() && !(plus && rest.startsWith(u'-')) && Validation::ToInt(rest).has_value();
        }

        QString shadowsocksKeyMessage(const QString &key, int bytes) {
            // The core decodes the key as written, so a space anywhere breaks it.
            if (std::any_of(key.begin(), key.end(), [](QChar c) { return c.isSpace(); }))
                return QCoreApplication::translate("Validation", "Must not contain spaces.");
            return Validation::Base64Key(key, bytes);
        }
    }

    QString ShadowsocksPluginName(const QString &plugin) {
        const QString name = plugin.trimmed();
        if (name == "simple-obfs" || name == "obfs") return QStringLiteral("obfs-local");
        if (name == "xray-plugin") return QStringLiteral("v2ray-plugin");
        return name;
    }

    namespace Checks {
        QString ShadowsocksPassword(const QString &method, const QString &password) {
            if (method == "none") return {};
            const bool aes128 = method == "2022-blake3-aes-128-gcm";
            const bool chacha = method == "2022-blake3-chacha20-poly1305";
            if (!aes128 && !chacha && method != "2022-blake3-aes-256-gcm") return password.isEmpty() ? Validation::Required(password) : QString();
            const QStringList keys = password.split(u':');
            if (chacha && keys.size() > 1)
                return QCoreApplication::translate("Validation", "2022-blake3-chacha20-poly1305 takes a single key; several keys joined with : need an AES 2022 method.");
            for (qsizetype i = 0; i < keys.size(); ++i) {
                const QString message = shadowsocksKeyMessage(keys[i], aes128 ? 16 : 32);
                if (message.isEmpty()) continue;
                if (keys.size() == 1) return message;
                return QCoreApplication::translate("Validation", "Item %1: %2").arg(QString::number(i + 1), message);
            }
            return {};
        }

        QString ShadowsocksPluginOpts(const QString &plugin, const QString &opts) {
            if (plugin.isEmpty()) return {};
            QHash<QString, QString> args;
            if (auto message = shadowsocksPluginArgs(opts, args); !message.isEmpty()) return message;
            if (plugin == "obfs-local") {
                const QString mode = args.value(QStringLiteral("obfs"), QStringLiteral("http"));
                if (mode != "http" && mode != "tls")
                    return QCoreApplication::translate("Validation", "Unknown obfs mode \"%1\". Use obfs=http or obfs=tls.").arg(mode);
            } else if (plugin == "v2ray-plugin") {
                const QString mode = args.value(QStringLiteral("mode"), QStringLiteral("websocket"));
                if (mode != "websocket" && mode != "quic")
                    return QCoreApplication::translate("Validation", "Unknown mode \"%1\". Use mode=websocket or mode=quic.").arg(mode);
                if (mode == "websocket" && args.contains(QStringLiteral("mux")) && !shadowsocksAtoi(args.value(QStringLiteral("mux"))))
                    return QCoreApplication::translate("Validation", "mux must be a whole number, for example mux=1.");
            }
            return {};
        }
    }

    bool shadowsocks::ParseFromLink(const QString& link)
    {
        QUrl url;
        std::optional<QPair<QString, QString>> legacyUserInfo;
        const QString withoutFragment = SubStrBefore(link, "#");
        if (SubStrBefore(withoutFragment, "?").contains("@")) {
            url = QUrl(link);
        } else {
            // v2rayN format: base64 encoded full URL; Shadowrocket appends ?query to it, others /?query.
            QString body = SubStrAfter(withoutFragment, "://");
            QString linkQuery;
            if (const auto mark = body.indexOf(u'?'); mark >= 0) {
                linkQuery = body.mid(mark + 1);
                body.truncate(mark);
                if (body.endsWith(u'/')) body.chop(1);
            }
            QString linkN = shadowsocksDecodeBase64(body);
            if (linkN.isEmpty()) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The link is neither ss://method:password@host:port nor valid base64."));
                return false;
            }
            // shadowsocks-android's legacy pattern: the method ends at the first ':' and the password at the last '@', unescaped.
            static const QRegularExpression legacyPattern(QRegularExpression::anchoredPattern(QStringLiteral("(.+?):(.*)@(.+?):(\\d+)")),
                                                          QRegularExpression::DotMatchesEverythingOption);
            if (const auto match = legacyPattern.match(linkN); match.hasMatch()) {
                legacyUserInfo = QPair<QString, QString>{match.captured(1), match.captured(2)};
                QString host = match.captured(3);
                if (host.contains(u':') && !host.startsWith(u'[')) host = u'[' + host + u']';
                linkN = host + u':' + match.captured(4);
            }
            if (!linkQuery.isEmpty()) linkN += (linkN.contains(u'?') ? u'&' : u'?') + linkQuery;
            if (link.contains("#")) linkN += "#" + SubStrAfter(link, "#");
            url = QUrl("https://" + linkN);
        }
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());
        // Shadowrocket's ShadowTLS parameters for this server.
        if (query.hasQueryItem("shadow-tls")) {
            ParseDiag::Error("shadow-tls", shadowsocksShadowTlsSteps());
            return false;
        }
        outbound::ParseFromLink(url.toString());

        // A percent-encoded method%3Apassword (SIP002 plain form) is split after decoding; base64 never holds a ':'.
        const auto [linkMethod, linkPassword] = legacyUserInfo ? *legacyUserInfo : UserInfoPair(url);
        if (!legacyUserInfo && linkPassword.isEmpty()) {
            // Traditional format: method:password base64 encoded in username
            auto method_password = shadowsocksDecodeBase64(url.userName());
            if (method_password.isEmpty()) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The method and password are not valid base64."));
                return false;
            }
            // Without the colon the decoded text may be the bare password, which Validate would echo as the method.
            if (!method_password.contains(':')) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The decoded userinfo must be method:password, for example aes-256-gcm:secret."));
                return false;
            }
            method = SubStrBefore(method_password, ":");
            password = SubStrAfter(method_password, ":");
        } else {
            // 2022 format: method in username, password in password
            method = linkMethod;
            password = linkPassword;
        }
        method = shadowsocksMethodName(method);

        const auto pluginSpec = query.queryItemValue("plugin", QUrl::FullyDecoded);
        plugin = ShadowsocksPluginName(SubStrBefore(pluginSpec, ";"));
        plugin_opts = pluginSpec.contains(';') ? SubStrAfter(pluginSpec, ";").trimmed() : QString();
        if (query.hasQueryItem("plugin-opts")) plugin_opts = query.queryItemValue("plugin-opts", QUrl::FullyDecoded).trimmed();
        if (plugin.isEmpty() && !shadowsocksPlainStream(query)) return false;
        QJsonObject finalmask;
        bool usable = ReportXrayOnlyLinkKeys(query, XrayOnlyLinkLayer::Tcp, {}, &finalmask);
        // Xray masks the UDP relay's packets as well.
        if (finalmask.contains("udp")) usable = ReportXrayOnlyLinkKeys(query, XrayOnlyLinkLayer::Udp, {"vcn"}) && usable;
        if (!usable) return false;
        if (query.hasQueryItem("uot")) uot = query.queryItemValue("uot", QUrl::FullyDecoded) == "true" || query.queryItemValue("uot", QUrl::FullyDecoded).toInt() > 0;
        multiplex->ParseFromLink(link);

        return !server.isEmpty();
    }

    bool shadowsocks::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "shadowsocks") return false;
        outbound::ParseFromJson(object);
        if (object.contains("method")) method = object["method"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("plugin")) plugin = object["plugin"].toString();
        if (object.contains("plugin_opts")) plugin_opts = object["plugin_opts"].toString();
        if (ParseDiag::Active()) {
            method = shadowsocksMethodName(method);
            plugin = ShadowsocksPluginName(plugin);
        }
        if (object.contains("udp_over_tcp")) shadowsocksUot(object["udp_over_tcp"], uot, uot_version);
        if (object.contains("network")) network = shadowsocksNetwork(object["network"]);
        if (object.contains("multiplex")) multiplex->ParseFromJson(object["multiplex"].toObject());
        return true;
    }

    bool shadowsocks::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "ss") return false;
        outbound::ParseFromClash(object);
        method = shadowsocksMethodName(QString::fromStdString(object.cipher));
        password = QString::fromStdString(object.password);
        // Only an explicit udp: false turns UDP off; see clash::Proxies::has_udp.
        if (!object.udp && object.has_udp) network = "tcp";
        bool usable = true;
        const auto refuse = [&usable](const QString& field, const QString& message, const QString& value = {}) {
            ParseDiag::Error(field, message, value);
            usable = false;
        };
        uot = object.udp_over_tcp;
        if (uot) {
            // mihomo reads 0 as the legacy version 1; the core's default is 2.
            const int version = object.udp_over_tcp_version;
            if (version == 0 || version == 1 || version == 2) {
                uot_version = version == 2 ? 2 : 1;
            } else {
                refuse("udp-over-tcp-version", QCoreApplication::translate("Validation", "Unknown UDP over TCP version. Use 1 or 2."), QString::number(version));
            }
        }
        if (object.plugin == "shadow-tls") {
            refuse("plugin", shadowsocksShadowTlsSteps(), QString::fromStdString(object.plugin));
        } else if (!object.plugin.empty()) {
            if (object.plugin != "v2ray-plugin" && object.plugin != "obfs") {
                refuse("plugin", QCoreApplication::translate("Validation", "Unsupported plugin; only obfs and v2ray-plugin work."), QString::fromStdString(object.plugin));
            } else if (object.plugin == "v2ray-plugin") {
                plugin = "v2ray-plugin";
                const auto& plugin_config = object.plugin_opts;
                // mihomo's HTTP upgrade has no WebSocket framing; the core's plugin speaks only WebSocket and QUIC.
                if (plugin_config.v2ray_http_upgrade) {
                    refuse("plugin-opts.v2ray-http-upgrade", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin cannot run HTTPUpgrade, which this server uses."));
                }
                // mihomo sends a Host header in place of host, and uses it as the TLS server name too.
                QString host = clashPluginHost(plugin_config.host);
                QStringList droppedHeaders;
                for (const auto& [key, value] : plugin_config.headers) {
                    const auto name = QString::fromStdString(key);
                    if (name.compare(QLatin1String("Host"), Qt::CaseInsensitive) != 0) {
                        droppedHeaders << name;
                    } else if (!value.empty()) {
                        host = QString::fromStdString(value);
                    }
                }
                if (!droppedHeaders.isEmpty()) {
                    ParseDiag::Warn("plugin-opts.headers", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin sends no headers but Host, so these were dropped."), droppedHeaders.join(", "));
                }
                // mihomo reads these only with tls.
                if (plugin_config.tls) {
                    if (!plugin_config.certificate.empty() || !plugin_config.private_key.empty()) {
                        refuse("plugin-opts.certificate", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin cannot send a client certificate, which this server asks for."));
                    }
                    if (plugin_config.ech_opts && plugin_config.ech_opts->enable) {
                        refuse("plugin-opts.ech-opts", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin cannot use ECH, so the server name would be sent in the clear."));
                    }
                    if (!plugin_config.fingerprint.empty()) {
                        ParseDiag::Warn("plugin-opts.fingerprint", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin cannot pin the certificate, so it checks it against the system's CAs instead; a self-signed one fails."));
                    } else if (plugin_config.skip_cert_verify) {
                        ParseDiag::Warn("plugin-opts.skip-cert-verify", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin always checks the certificate, so a self-signed one fails."));
                    }
                    if (!plugin_config.name_cert_verify.empty()) {
                        ParseDiag::Warn("plugin-opts.name-cert-verify", QCoreApplication::translate("Validation", "sing-box's v2ray-plugin cannot check the certificate against this name, so it checks it against the server name instead."),
                                        QString::fromStdString(plugin_config.name_cert_verify));
                    }
                }
                QStringList ssPlugin;
                if (plugin_config.tls) ssPlugin << "tls";
                ssPlugin << "host=" + shadowsocksPluginValue(host);
                if (!plugin_config.path.empty()) ssPlugin << "path=" + shadowsocksPluginValue(QString::fromStdString(plugin_config.path));
                if (!plugin_config.mode.empty()) ssPlugin << "mode=" + shadowsocksPluginValue(QString::fromStdString(plugin_config.mode));
                // mihomo's mux defaults to on, as the core's does.
                if (plugin_config.mux) ssPlugin << (*plugin_config.mux ? QStringLiteral("mux") : QStringLiteral("mux=0"));
                plugin_opts = ssPlugin.join(";");
            } else if (object.plugin == "obfs") {
                plugin = "obfs-local";
                QStringList ssPlugin;
                const auto& plugin_config = object.plugin_opts;
                if (!plugin_config.mode.empty()) ssPlugin << "obfs=" + shadowsocksPluginValue(QString::fromStdString(plugin_config.mode));
                ssPlugin << "obfs-host=" + shadowsocksPluginValue(clashPluginHost(plugin_config.host));
                plugin_opts = ssPlugin.join(";");
            }
        }

        multiplex->ParseFromClash(object);
        // mihomo carries UDP inside the mux unless only-tcp is set, while the core would drop the mux for UDP over TCP.
        if (uot && object.smux.enabled && !object.smux.only_tcp) {
            uot = false;
            uot_version = 0;
        }
        return usable;
    }

    bool shadowsocks::ParseFromSIP008(const QJsonObject& object)
    {
        if (object.isEmpty()) return false;
        outbound::ParseFromJson(object);
        if (object.contains("remarks")) name = object["remarks"].toString();
        if (object.contains("method")) method = shadowsocksMethodName(object["method"].toString());
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("plugin")) plugin = ShadowsocksPluginName(object["plugin"].toString());
        if (object.contains("plugin_opts")) plugin_opts = object["plugin_opts"].toString().trimmed();
        if (object.contains("uot")) shadowsocksUot(object["uot"], uot, uot_version);
        if (object.contains("multiplex")) multiplex->ParseFromJson(object["multiplex"].toObject());
        return !server.isEmpty();
    }

    QString shadowsocks::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setScheme("ss");
        
        if (method.startsWith("2022-")) {
            url.setUserName(method);
            url.setPassword(password);
        } else {
            auto method_password = method + ":" + password;
            url.setUserName(method_password.toUtf8().toBase64(QByteArray::Base64Option::Base64UrlEncoding));
        }
        
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);
        
        if (!plugin.isEmpty()) {
            QString pluginString = plugin;
            if (!plugin_opts.isEmpty()) pluginString.append(";" + plugin_opts);
            query.addQueryItem("plugin", QUrl::toPercentEncoding(pluginString));
        }
        if (uot) query.addQueryItem("uot", "1");
        
        mergeUrlQuery(query, multiplex->ExportToLink());
        mergeUrlQuery(query, outbound::ExportToLink());
        
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject shadowsocks::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "shadowsocks";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!method.isEmpty()) object["method"] = method;
        if (!password.isEmpty()) object["password"] = password;
        if (!plugin.isEmpty()) object["plugin"] = plugin;
        if (!plugin_opts.isEmpty()) object["plugin_opts"] = plugin_opts;
        if (uot_version != 0) {
            object["udp_over_tcp"] = QJsonObject{{"enabled", uot}, {"version", uot_version}};
        } else if (uot) {
            object["udp_over_tcp"] = true;
        }
        if (!network.isEmpty()) object["network"] = network;
        if (auto muxObj = multiplex->ExportToJson(); !muxObj.isEmpty()) object["multiplex"] = muxObj;
        return object;
    }

    BuildResult shadowsocks::Build()
    {
        if (plugin.contains(";")) {
            plugin_opts = SubStrAfter(plugin, ";");
            plugin = SubStrBefore(plugin, ";");
        }
        QJsonObject object;
        object["type"] = "shadowsocks";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!method.isEmpty()) object["method"] = method;
        if (!password.isEmpty()) object["password"] = password;
        if (!plugin.isEmpty()) object["plugin"] = plugin;
        if (!plugin_opts.isEmpty()) object["plugin_opts"] = plugin_opts;
        if (uot) object["udp_over_tcp"] = uot_version != 0 ? QJsonValue(QJsonObject{{"enabled", true}, {"version", uot_version}}) : QJsonValue(true);
        if (!network.isEmpty()) object["network"] = network;
        const auto muxResult = multiplex->Build();
        if (!muxResult.error.isEmpty()) return {{}, muxResult.error};
        if (!muxResult.object.isEmpty()) object["multiplex"] = muxResult.object;
        return {object, ""};
    }

    QString shadowsocks::DisplayType()
    {
        return "Shadowsocks";
    }

    void shadowsocks::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        if (const bool noServer = server.trimmed().isEmpty(); noServer || server_port == 0) {
            issues.append({Severity::Warning, noServer ? "server" : "server_port",
                           QCoreApplication::translate("Validation", "Without a server address and port, this profile works only as the last hop of a chain, after a ShadowTLS profile.")});
        }
        if (auto message = Validation::OneOf(method, shadowsocksMethods, Validation::Empty::Required); !message.isEmpty()) {
            issues.append({Severity::Error, "method", message, method});
        } else if (auto message = Checks::ShadowsocksPassword(method, password); !message.isEmpty()) {
            issues.append({Severity::Error, "password", message});
        }
        // Build() still splits a legacy "name;opts" plugin value.
        const QString pluginName = SubStrBefore(plugin, ";");
        const QString opts = plugin.contains(';') ? SubStrAfter(plugin, ";") : plugin_opts;
        if (pluginName == "shadow-tls") {
            issues.append({Severity::Error, "plugin", shadowsocksShadowTlsSteps(), pluginName});
        } else if (auto message = Validation::OneOf(pluginName, shadowsocksPlugins); !message.isEmpty()) {
            issues.append({Severity::Error, "plugin", message, pluginName});
        } else if (auto message = Checks::ShadowsocksPluginOpts(pluginName, opts); !message.isEmpty()) {
            issues.append({Severity::Error, "plugin_opts", message, opts});
        }
        static const QStringList networks = {"", "tcp", "udp"};
        if (auto message = Validation::OneOf(network, networks); !message.isEmpty()) issues.append({Severity::Error, "network", message, network});
        if (uot && !multiplex->unspecified && multiplex->enabled) {
            issues.append({Severity::Warning, "multiplex", QCoreApplication::translate("Validation", "sing-box ignores multiplex while UDP over TCP is on.")});
        }
    }

    SecurityInfo shadowsocks::GetSecurity()
    {
        SecurityInfo info;
        if (method.isEmpty() || method == "none") {
            info.label = QObject::tr("Raw");
            info.level = SecurityLevel::None;
            return info;
        }
        // Pre-AEAD stream ciphers: no integrity, trivially detectable.
        static const QStringList streamCiphers = {
            "aes-128-ctr", "aes-192-ctr", "aes-256-ctr",
            "aes-128-cfb", "aes-192-cfb", "aes-256-cfb",
            "rc4-md5", "chacha20-ietf", "xchacha20",
        };
        if (streamCiphers.contains(method)) {
            info.label = QObject::tr("Weak Cipher");
            info.level = SecurityLevel::Weak;
            return info;
        }
        info.label = QObject::tr("Encrypted");
        info.level = SecurityLevel::Secure;
        return info;
    }
}
