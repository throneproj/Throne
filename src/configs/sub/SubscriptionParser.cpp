#include "include/configs/sub/SubscriptionParser.hpp"

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/DnsTunnel.h"
#include "include/configs/common/OutboundFactory.h"
#include "include/configs/common/Protocols.h"
#include "include/configs/common/utils.h"
#include "include/configs/common/xrayStreamSetting.h"
#include "include/configs/outbounds/masqueClient.h"
#include "include/configs/outbounds/outline.h"
#include "include/configs/outbounds/trusttunnel.h"
#include "include/configs/sub/SubscriptionScan.hpp"
#include "include/configs/sub/clash.hpp"
#include "include/configs/sub/vpnFileImport.hpp"
#include "include/database/ProfilesRepo.h"
#include "include/global/Utils.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace Subscription {
    namespace {
        using ProfilePtr = std::shared_ptr<Configs::Profile>;

        constexpr int kMaxDepth = 16;
        constexpr auto npos = std::string_view::npos;

        enum class SingBoxSubType {
            outboundInJson,
            outboundJsonArray,
            outboundObject,
            invalid,
        };

        enum class XraySubType {
            outboundInJson,
            outboundJsonArray,
            outboundObject,
            configJsonArray,
            invalid,
        };

        bool clashUsesXrayVless(const clash::Proxies &out) {
            if (out.type != "vless") return false;
            const auto flow = QString::fromStdString(out.flow).trimmed().toLower();
            Configs::VlessTraits traits;
            // mihomo's http is an HTTP/1.1 header, which sing-box can only send without TLS.
            traits.rawHttpOverTls = out.tls && out.network == "http";
            // Not NormalizeXrayNetwork: xrayStreamSetting::ParseFromClash folds only tcp and http.
            traits.transport = out.network == "tcp" || traits.rawHttpOverTls ? QStringLiteral("raw") : QString::fromStdString(out.network);
            traits.reality = out.tls && !out.reality_opts.public_key.empty();
            // sing-box VLESS rejects the vision-udp443 flow; Xray accepts it.
            traits.xrayOnly = (!out.encryption.empty() && out.encryption != "none")
                              || !(flow.isEmpty() || flow == "none" || flow == "xtls-rprx-vision")
                              || !QString::fromStdString(out.name_cert_verify).trimmed().isEmpty()
                              // sing-box's gRPC escapes a custom path (a service name starting with '/'), which Xray dials.
                              || (traits.transport == "grpc" && out.grpc_opts.grpc_service_name.starts_with('/'));
            return Configs::useXrayVless(traits);
        }

        // Non-proxy entries every full config carries; skipping them is not worth a report.
        bool isSingBoxInfraType(const QString &type) {
            return type == "direct" || type == "block" || type == "dns" || type == "selector" || type == "urltest";
        }

        bool isClashInfraType(const std::string &type) {
            static const QSet<QString> infra = {"direct", "reject", "reject-drop", "dns", "pass", "compatible",
                                                "relay", "select", "url-test", "fallback", "load-balance"};
            return infra.contains(QString::fromStdString(type).toLower());
        }

        // The pinned Xray refuses proxySettings; its tag becomes the dialerProxy unless the outbound already has one.
        QJsonArray xrayProxySettingsToDialers(QJsonArray outbounds) {
            for (qsizetype i = 0; i < outbounds.size(); ++i) {
                auto out = outbounds[i].toObject();
                if (!out.contains("proxySettings")) continue;
                const auto tag = out["proxySettings"].toObject()["tag"].toString();
                out.remove("proxySettings");
                if (!tag.isEmpty() && Configs::XrayDialerProxyTags(out).isEmpty()) Configs::SetXrayDialerProxy(out, tag);
                outbounds[i] = out;
            }
            return outbounds;
        }

        // Xray fails every connection of an outbound whose dialerProxy names none that exists.
        void dropMissingXrayDialers(QJsonObject &object, const QHash<QString, qsizetype> &byTag) {
            for (const auto &key : object.keys()) {
                const auto value = object.value(key);
                if (key.compare(QLatin1String("dialerProxy"), Qt::CaseInsensitive) == 0) {
                    if (!byTag.contains(value.toString())) object.remove(key);
                } else if (value.isObject()) {
                    auto inner = value.toObject();
                    dropMissingXrayDialers(inner, byTag);
                    object[key] = inner;
                }
            }
        }

        QString missingHopMessage(const QString &hop) {
            return QCoreApplication::translate("Validation", "This profile connects to the server directly, not through \"%1\". To keep that, build a chain profile with \"%1\" first and this profile last.").arg(hop);
        }

        Validation::Issue parserIssue(Validation::Severity severity, const QString &message, const QString &field = {}) {
            return {severity, field, message, {}};
        }

        Validation::Issue parserError(const QString &message, const QString &field = {}) {
            return parserIssue(Validation::Severity::Error, message, field);
        }

        Validation::Issue parserWarning(const QString &message, const QString &field = {}) {
            return parserIssue(Validation::Severity::Warning, message, field);
        }

        QString parserElide(const QString &text) {
            constexpr qsizetype maxLength = 64;
            const auto trimmed = text.trimmed();
            return trimmed.size() > maxLength ? trimmed.left(maxLength) + QChar(0x2026) : trimmed;
        }

        // INI sections ("[Interface]", "[General]") also open with '['; JSON arrays hold values, not bare words.
        bool looksLikeJson(std::string_view text) {
            if (text.front() == '{') return true;
            const auto rest = scan::trim(text.substr(1));
            if (rest.empty()) return false;
            const char c = rest.front();
            return c == '{' || c == '[' || c == '"' || c == ']' || c == '-' || std::isdigit(static_cast<unsigned char>(c));
        }

        // The column counts bytes; Qt's error texts stay English, as Throne ships no qtbase translations.
        QString jsonSyntaxMessage(std::string_view text, const QJsonParseError &error) {
            const auto offset = static_cast<std::size_t>(std::clamp<qsizetype>(error.offset, 0, static_cast<qsizetype>(text.size())));
            int line = 1;
            std::size_t lineStart = 0;
            for (std::size_t i = 0; i < offset; ++i) {
                if (text[i] != '\n') continue;
                ++line;
                lineStart = i + 1;
            }
            return QCoreApplication::translate("Validation", "Not valid JSON: %1 at line %2, column %3.")
                .arg(error.errorString(), QString::number(line), QString::number(offset - lineStart + 1));
        }

        // "happ://routing/onadd/...": a routing profile for the group, read by ShippedRoutingLink, not a proxy.
        bool isRoutingLink(std::string_view line) {
            const auto scheme = scan::linkScheme(line);
            return !scheme.empty() && scan::startsWithNoCase(line.substr(scheme.size()), "://routing/");
        }

        // An http(s) link with a path and no login is a web address: a proxy link holds its path in ?path=.
        std::optional<LinkedSubscription> webAddress(const QString &link) {
            const QUrl url(link);
            if (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https")) return std::nullopt;
            if (url.host().isEmpty() || !url.userInfo().isEmpty()) return std::nullopt;
            const auto end = std::find_if(link.cbegin(), link.cend(), [](QChar c) { return c.isSpace() || c == QLatin1Char('#'); });
            const auto address = link.left(std::distance(link.cbegin(), end));
            auto path = QUrl(address).path();
            while (path.endsWith(QLatin1Char(',')) || path.endsWith(QLatin1Char(';'))) path.chop(1);
            if (path.size() < 2) return std::nullopt;
            return LinkedSubscription{url.fragment(QUrl::FullyDecoded).trimmed(), address};
        }

        // Never the raw link: "scheme://host:port #name", the address taken from the parsed outbound when it has one.
        QString linkSource(const QString &link, const Configs::outbound *ob) {
            const auto sep = link.indexOf(QStringLiteral("://"));
            QString label = sep > 0 ? link.left(sep).toLower() + QStringLiteral("://") : QString();
            QString host = ob != nullptr ? ob->server.trimmed() : QString();
            int port = ob != nullptr ? ob->server_port : 0;
            QString name = ob != nullptr ? ob->name : QString();
            if (host.isEmpty() || name.trimmed().isEmpty()) {
                const QUrl url(Configs::StrictLinkAuthority(link));
                // Base64 bodies (vmess://, legacy ss://) parse as a host; elsewhere only a host:port authority is an address.
                if (host.isEmpty() && (url.port() > 0 || label.startsWith(QLatin1String("http"))) && !url.host().isEmpty()) {
                    host = url.host();
                    port = url.port();
                }
                if (name.trimmed().isEmpty()) name = url.fragment(QUrl::FullyDecoded);
            }
            if (!host.isEmpty()) {
                label += host.contains(':') ? '[' + host + ']' : host;
                if (port > 0) label += ':' + QString::number(port);
            }
            if (const auto shown = parserElide(name); !shown.isEmpty()) label += QStringLiteral(" #") + shown;
            return label;
        }

        QString singBoxSource(bool endpoint, const QString &tag, int index) {
            const auto name = parserElide(tag);
            if (endpoint) {
                return name.isEmpty() ? QCoreApplication::translate("Validation", "sing-box endpoint #%1").arg(index)
                                      : QCoreApplication::translate("Validation", "sing-box endpoint \"%1\"").arg(name);
            }
            return name.isEmpty() ? QCoreApplication::translate("Validation", "sing-box outbound #%1").arg(index)
                                  : QCoreApplication::translate("Validation", "sing-box outbound \"%1\"").arg(name);
        }

        QString xraySource(const QString &tag, int index) {
            const auto name = parserElide(tag);
            return name.isEmpty() ? QCoreApplication::translate("Validation", "Xray outbound #%1").arg(index)
                                  : QCoreApplication::translate("Validation", "Xray outbound \"%1\"").arg(name);
        }

        QString xrayConfigSource(const QString &remarks, int index) {
            const auto name = parserElide(remarks);
            return name.isEmpty() ? QCoreApplication::translate("Validation", "Xray config #%1").arg(index)
                                  : QCoreApplication::translate("Validation", "Xray config \"%1\"").arg(name);
        }

        QString clashSource(const QString &proxyName, int index) {
            const auto name = parserElide(proxyName);
            return name.isEmpty() ? QCoreApplication::translate("Validation", "Clash proxy #%1").arg(index)
                                  : QCoreApplication::translate("Validation", "Clash proxy \"%1\"").arg(name);
        }

        QString namedFileSource(const QString &kind, const QString &profileName) {
            const auto name = parserElide(profileName);
            return name.isEmpty() ? kind : QStringLiteral("%1 \"%2\"").arg(kind, name);
        }

        // The importers' notes; when the import failed, the last note is the reason.
        void appendImporterNotes(Validation::Issues &issues, const QStringList &notes, bool ok) {
            for (qsizetype i = 0; i < notes.size(); ++i) {
                const bool fatal = !ok && i == notes.size() - 1;
                issues << parserIssue(fatal ? Validation::Severity::Error : Validation::Severity::Warning, notes[i]);
            }
        }

        QString toQString(std::string_view s) {
            return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())).trimmed();
        }

        // Shared by document() and vpnLink() so both agree on what counts as a WireGuard conf.
        bool hasWireGuardSections(std::string_view text) {
            bool iface = false;
            bool peer = false;
            for (auto at = text.find('['); at != npos && !(iface && peer); at = text.find('[', at + 1)) {
                iface = iface || scan::startsWithNoCase(text.substr(at), "[interface]");
                peer = peer || scan::startsWithNoCase(text.substr(at), "[peer]");
            }
            return iface && peer;
        }

        // AmneziaVPN keeps the MTU in last_config's "mtu" (a string in its exports), not in the INI it carries;
        // the INI gets it as "MTU = <mtu>" after [Interface] unless it has one.
        QString withLastConfigMtu(const QString &conf, const QJsonValue &mtuValue) {
            const int mtu = mtuValue.isString() ? mtuValue.toString().toInt() : mtuValue.toInt();
            if (mtu <= 0) return conf;
            auto lines = conf.split(u'\n');
            qsizetype interfaceLine = -1;
            for (qsizetype i = 0; i < lines.size(); ++i) {
                const auto comment = lines[i].indexOf(u'#');
                const auto line = (comment < 0 ? lines[i] : lines[i].left(comment)).trimmed();
                if (interfaceLine < 0 && line.compare("[Interface]", Qt::CaseInsensitive) == 0) interfaceLine = i;
                const auto eq = line.indexOf(u'=');
                if (eq > 0 && line.left(eq).trimmed().compare("MTU", Qt::CaseInsensitive) == 0) return conf;
            }
            if (interfaceLine < 0) return conf;
            lines.insert(interfaceLine + 1, QStringLiteral("MTU = ") + QString::number(mtu));
            return lines.join(u'\n');
        }

        // Filters dividers and boilerplate headers ("# WireGuard configuration", "# Peer 1") so only a real node name can become a profile name.
        bool looksLikeName(const QString &comment) {
            static const QRegularExpression separatorRe(R"([\s_\-.:]+)", QRegularExpression::UseUnicodePropertiesOption);
            static const QSet<QString> generic = {"peer", "server", "wireguard", "configuration",
                                                  "config", "interface", "client", "wg"};
            if (!std::any_of(comment.begin(), comment.end(), [](QChar c) { return c.isLetterOrNumber(); }))
                return false;
            for (auto w : comment.toLower().split(separatorRe, Qt::SkipEmptyParts)) {
                while (!w.isEmpty() && w.back().isDigit()) w.chop(1);
                if (w.isEmpty()) continue;
                if (!generic.contains(w)) return true;
            }
            return false;
        }

        struct WireGuardNames {
            QString explicitName;
            QString peerComment;
        };

        // A comment names the peer only when it sits directly above [Peer]; any blank or config line in between drops it, so [Interface] comments cannot leak in.
        WireGuardNames extractWireGuardNames(std::string_view text) {
            static const QRegularExpression explicitRe(R"(^(?:name|remarks?)\s*[:=]\s*(.+)$)",
                                                       QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression markersRe(R"(^[#;\s]+)", QRegularExpression::UseUnicodePropertiesOption);
            static const QRegularExpression directiveRe(R"(^\w+\s*=)");
            WireGuardNames out;
            QString lastComment;

            scan::forEachLine(text, [&](std::string_view raw) {
                const auto line = scan::trim(raw);
                const bool isComment = !line.empty() && (line.front() == '#' || line.front() == ';');
                if (!isComment) {
                    // Assigned on every [Peer]: the name comes from the last peer, the one ParseFromLink keeps for the endpoint.
                    if (!line.empty() && scan::startsWithNoCase(line, "[peer]")) out.peerComment = lastComment;
                    lastComment.clear();
                    return true;
                }

                QString comment = QString::fromUtf8(line.data(), static_cast<qsizetype>(line.size()));
                comment.remove(markersRe);
                comment = comment.trimmed();

                if (out.explicitName.isEmpty()) {
                    if (const auto m = explicitRe.match(comment); m.hasMatch()) {
                        out.explicitName = m.captured(1).trimmed();
                    }
                }

                // Commented-out options such as "# DNS = 1.1.1.1" are not names.
                lastComment = (!directiveRe.match(comment).hasMatch() && looksLikeName(comment)) ? comment : QString();
                return true;
            });

            return out;
        }

        // Candidates are in priority order; a name ParseFromLink already read from a #fragment is never overwritten.
        void setNameIfEmpty(Configs::Profile &ent, std::initializer_list<QString> candidates) {
            if (!ent.outbound->name.trimmed().isEmpty()) return;
            for (const auto &c : candidates) {
                const auto t = c.trimmed();
                if (!t.isEmpty()) {
                    ent.outbound->name = t;
                    return;
                }
            }
        }

        SingBoxSubType getSingBoxSubType(const QJsonDocument &doc) {
            if (doc.isObject()) {
                const auto obj = doc.object();
                if (obj.contains("outbounds") || obj.contains("endpoints")) return SingBoxSubType::outboundInJson;
                if (obj.contains("type")) return SingBoxSubType::outboundObject;
                return SingBoxSubType::invalid;
            }
            if (doc.isArray() && !doc.array().empty()) {
                const auto firstRaw = doc.array().first();
                if (firstRaw.isObject() && firstRaw.toObject().contains("type")) return SingBoxSubType::outboundJsonArray;
            }
            return SingBoxSubType::invalid;
        }

        // SIP008 also comes as the bare "servers" array.
        bool looksLikeSip008Array(const QJsonDocument &doc) {
            if (!doc.isArray() || doc.array().isEmpty()) return false;
            const auto first = doc.array().first().toObject();
            return first.contains("server") && first.contains("server_port") && first.contains("method");
        }

        // An Outline Dynamic Access Key: flat server fields, none of the wrapper shapes.
        bool isOutlineDynamicJson(const QJsonObject &obj) {
            if (!obj.contains("server") || !obj.contains("server_port") || !obj.contains("method") || !obj.contains("password")) return false;
            if (obj.contains("type") || obj.contains("protocol") || obj.contains("outbounds") || obj.contains("proxies") || obj.contains("servers")) return false;
            if (obj.contains("plugin") || obj.contains("plugin_opts")) return false;
            return true;
        }

        // Outline error messages can quote the failing subscription URL or an ss:// key; keep the host only.
        QString sanitizeOutlineErrorMessage(const QString &raw) {
            QString folded;
            folded.reserve(raw.size());
            bool space = false;
            for (const QChar c : raw) {
                const auto u = c.unicode();
                if (u < 0x20 || u == 0x7F || c == QLatin1Char(' ')) {
                    space = !folded.isEmpty();
                    continue;
                }
                if (space) folded += QLatin1Char(' ');
                space = false;
                folded += c;
            }
            folded = folded.trimmed();
            // Keep the host only for schemes that cannot carry a credential in it; every other scheme is redacted whole.
            static const QSet<QString> hostSafe{
                QStringLiteral("http"), QStringLiteral("https"), QStringLiteral("ws"),
                QStringLiteral("wss"), QStringLiteral("ssconf")};
            // A colon outside brackets must be followed by a strictly numeric 1 to 5 digit port.
            const auto hostIsClean = [](const QString &host) {
                int depth = 0;
                qsizetype colon = -1;
                for (qsizetype i = 0; i < host.size(); ++i) {
                    const auto c = host.at(i);
                    if (c == QLatin1Char('[')) ++depth;
                    else if (c == QLatin1Char(']')) --depth;
                    else if (c == QLatin1Char(':') && depth <= 0) colon = i;
                }
                if (colon < 0) return true;
                const auto port = host.mid(colon + 1);
                if (port.isEmpty() || port.size() > 5) return false;
                return std::all_of(port.begin(), port.end(), [](QChar c) { return c.isDigit(); });
            };
            static const QRegularExpression urlRe(R"([A-Za-z][A-Za-z0-9+.\-]*://\S+)");
            QString result;
            qsizetype last = 0;
            for (auto it = urlRe.globalMatch(folded); it.hasNext();) {
                const auto match = it.next();
                auto token = match.captured();
                const auto sep = token.indexOf(QStringLiteral("://"));
                static const QString trailing = QStringLiteral(".,;:)\"'>");
                while (sep >= 0 && token.size() > sep + 3 && trailing.contains(token.back())) token.chop(1);
                const auto scheme = token.left(sep).toLower();
                const auto rest = token.mid(sep + 3);
                qsizetype end = rest.size();
                for (qsizetype i = 0; i < rest.size(); ++i) {
                    if (rest.at(i) == QLatin1Char('/') || rest.at(i) == QLatin1Char('?') || rest.at(i) == QLatin1Char('#')) {
                        end = i;
                        break;
                    }
                }
                const auto authority = rest.left(end);
                const auto at = authority.lastIndexOf(QLatin1Char('@'));
                // A password holding '/', a quote or a delimiter can push an '@' past the authority; redact whole then.
                const bool strayAt = at < 0 && token.contains(QLatin1Char('@'));
                const auto host = at >= 0 ? authority.mid(at + 1) : authority;
                const bool badHost = strayAt || host.isEmpty() || host.contains(QLatin1Char('"'))
                                     || host.contains(QLatin1Char('\'')) || host.contains(QLatin1Char(' '))
                                     || host.contains(QLatin1Char('<')) || host.contains(QLatin1Char('>'))
                                     || !hostIsClean(host);
                QString replacement;
                if (!hostSafe.contains(scheme)) {
                    replacement = scheme + QStringLiteral("://REDACTED");
                } else if (badHost) {
                    replacement = scheme + QStringLiteral("://<redacted>");
                } else {
                    replacement = host;
                }
                result += QStringView(folded).mid(last, match.capturedStart() - last);
                result += replacement;
                last = match.capturedEnd() - (match.captured().size() - token.size());
            }
            result += QStringView(folded).mid(last);
            return result.size() > 256 ? result.left(256) + QChar(0x2026) : result;
        }

        bool looksLikeOutlineErrorJson(const QJsonObject &obj, QString &message) {
            if (obj.contains("outbounds") || obj.contains("proxies") || obj.contains("servers") || obj.contains("type") || obj.contains("protocol")) return false;
            if (!obj.contains("error") || !obj["error"].isObject()) return false;
            message = sanitizeOutlineErrorMessage(obj["error"].toObject()["message"].toString());
            return !message.isEmpty();
        }

        bool looksLikeOutlineTransportJson(const QJsonObject &obj) {
            if (obj.contains("outbounds") || obj.contains("proxies") || obj.contains("servers") || obj.contains("type") || obj.contains("protocol")) return false;
            if (!obj.contains("transport")) {
                // A bare Outline node such as "$type": "shadowsocks" is a transport document of its own.
                const auto typeValue = obj.value("$type");
                return typeValue.isString() && !typeValue.toString().trimmed().isEmpty();
            }
            const auto transport = obj["transport"];
            if (transport.isString()) return !transport.toString().trimmed().isEmpty();
            if (!transport.isObject()) return false;
            // Require "$type" so Hysteria 2 transport mappings are not mistaken for Outline.
            const auto typeValue = transport.toObject().value("$type");
            return typeValue.isString() && !typeValue.toString().trimmed().isEmpty();
        }

        // The JSON a TrustTunnel endpoint serves at its subscription path (lib/src/subscription.rs).
        bool looksLikeTrustTunnelSubscription(const QJsonDocument &doc) {
            if (!doc.isObject()) return false;
            const auto obj = doc.object();
            return obj.contains("upstream_protocol") && obj.contains("hostname") && obj.contains("address") && obj.contains("username");
        }

        // The same fields as the official deep link, in the sing-box shape trusttunnel::ParseFromJson reads.
        QJsonObject trustTunnelSubscriptionOutbound(const QJsonObject &sub) {
            QJsonObject out{{"type", "trusttunnel"}};
            const auto address = QUrl(QStringLiteral("tt://") + sub["address"].toString().trimmed());
            out["server"] = address.host(QUrl::FullyEncoded);
            out["server_port"] = address.port(443);
            out["username"] = sub["username"].toString();
            out["password"] = sub["password"].toString();
            if (sub["upstream_protocol"].toString() == QLatin1String("http3")) out["quic"] = true;
            for (const auto &[from, to] : {std::pair{"custom_sni", "custom_sni"}, std::pair{"client_random_prefix", "client_random"},
                                           std::pair{"client_random_auth_key", "client_random_auth_key"}}) {
                if (const auto value = sub[QLatin1String(from)].toString().trimmed(); !value.isEmpty()) out[QLatin1String(to)] = value;
            }
            // The auth key takes priority over client_random_prefix, as in the official client.
            if (out.contains("client_random_auth_key")) out.remove("client_random");
            QJsonObject tls{{"enabled", true}, {"server_name", sub["hostname"].toString().trimmed()}};
            if (sub["skip_verification"].toBool()) tls["insecure"] = true;
            if (const auto pem = sub["certificate"].toString().remove('\r').trimmed(); !pem.isEmpty()) tls["certificate"] = pem;
            // anti_dpi splits the ClientHello across segments, as the deep link's tag 0x0A does.
            if (sub["anti_dpi"].toBool()) tls["fragment"] = Configs::tlsFragmentSegment;
            if (const auto profile = sub["tls_profile"].toString().trimmed(); !profile.isEmpty() && !Configs::trustTunnelTlsProfiles.contains(profile.toLower())) {
                Configs::ParseDiag::Warn(QStringLiteral("tls_profile"), QCoreApplication::translate("Validation", "sing-box has no such TLS fingerprint, so the default one is sent."), profile);
            }
            out["tls"] = tls;
            if (const auto name = sub["name"].toString().trimmed(); !name.isEmpty()) out["tag"] = name;
            return out;
        }

        // Set sing-box keys no bean stores; local knobs such as kernel TLS are Throne's to choose and go silently.
        void singBoxReportUnmodelled(const QJsonObject &out, Validation::Issues &issues) {
            QStringList dropped;
            const auto tls = out["tls"].toObject();
            if (const auto engine = tls["engine"].toString().trimmed(); !engine.isEmpty() && engine != QLatin1String("go")) dropped << QStringLiteral("tls.engine");
            const auto tricks = tls["tls_tricks"].toObject();
            for (const auto *key : {"padding_mode", "padding_size", "padding_sni"}) {
                if (!tricks[QLatin1String(key)].toString().trimmed().isEmpty()) dropped << QStringLiteral("tls.tls_tricks.") + QLatin1String(key);
            }
            if (dropped.isEmpty()) return;
            issues << parserWarning(QCoreApplication::translate("Validation", "Throne cannot store these settings, so they were ignored: %1.").arg(dropped.join(", ")));
        }

        // Xray tags outbounds with "protocol" where sing-box uses "type"; sing-box's MASQUE client and ShadowsocksR have both.
        bool isXrayOutbound(const QJsonValue &value) {
            const auto out = value.toObject();
            return out.contains("protocol") && !out.contains("type");
        }

        bool hasXrayOutbound(const QJsonObject &config) {
            const auto outbounds = config["outbounds"].toArray();
            return std::any_of(outbounds.begin(), outbounds.end(), isXrayOutbound);
        }

        XraySubType getXraySubType(const QJsonDocument &doc) {
            if (doc.isObject()) {
                const auto obj = doc.object();
                if (hasXrayOutbound(obj)) return XraySubType::outboundInJson;
                return isXrayOutbound(obj) ? XraySubType::outboundObject : XraySubType::invalid;
            }
            if (doc.isArray() && !doc.array().empty()) {
                const auto first = doc.array().first();
                if (isXrayOutbound(first)) return XraySubType::outboundJsonArray;
                if (hasXrayOutbound(first.toObject())) return XraySubType::configJsonArray;
            }
            return XraySubType::invalid;
        }

        // A flat address outranks a vnext list.
        bool xrayServerInVnext(const QJsonObject &settings) {
            return settings.contains("vnext") && settings["address"].toString().isEmpty();
        }

        // Real Xray VLESS nests the server under settings.vnext[0]; ParseFromJson wants it flat.
        QJsonObject normalizeXrayVlessForParse(const QJsonObject &out, Validation::Issues &notes) {
            if (out["protocol"].toString() != "vless") return {};
            const auto settings = out["settings"].toObject();
            if (settings.contains("address") && !xrayServerInVnext(settings)) return out;
            const auto vnext = settings["vnext"].toArray();
            if (vnext.isEmpty()) return {};
            const auto first = vnext.first().toObject();
            if (first.isEmpty()) return {};
            const auto users = first["users"].toArray();
            if (users.isEmpty()) return {};
            if (vnext.size() > 1) {
                notes << parserWarning(QCoreApplication::translate("Validation", "Only the first server of %n was imported.", nullptr,
                                                                   static_cast<int>(vnext.size())), "vnext");
            }
            if (users.size() > 1) {
                notes << parserWarning(QCoreApplication::translate("Validation", "Only the first user of %n was imported.", nullptr,
                                                                   static_cast<int>(users.size())), "users");
            }
            const auto user = users.first().toObject();
            QJsonObject simpleSettings;
            simpleSettings["address"] = first["address"];
            simpleSettings["port"] = first["port"];
            simpleSettings["id"] = user["id"];
            simpleSettings["encryption"] = user.contains("encryption") ? user["encryption"] : QJsonValue("none");
            simpleSettings["flow"] = user["flow"];
            if (settings.contains("multiplex")) simpleSettings["multiplex"] = settings["multiplex"];
            QJsonObject normalized = out;
            normalized["settings"] = simpleSettings;
            return normalized;
        }

        // Xray dials the storage at the VLESS address unless the stream names one; Throne keeps such a front in the stream only.
        void adoptXrayXDriveFront(Configs::xrayVless &typed) {
            auto &xdrive = *typed.streamSetting->xdrive;
            const auto storage = xdrive.StorageHost();
            if (typed.streamSetting->network != "xdrive" || !xdrive.frontAddress.isEmpty() || storage.isEmpty() || typed.server == storage) return;
            xdrive.frontAddress = typed.server;
            xdrive.frontPort = typed.server_port;
        }

        enum class XrayValue { Flag, Text, List, TextOrList, Object };

        struct XrayKey {
            const char *name;
            XrayValue value;
            // The VLESS model reads this exact spelling; any other spelling is still read by Xray (Go's encoding/json folds case).
            bool modelled;
            // Losing the value weakens the connection's protection.
            bool protects;
        };

        struct XrayUnmodelledKey {
            QString path;
            // The spelling the VLESS model reads; empty when it cannot store the key at all.
            QString spelling;
            bool protects;
        };

        // A value of the wrong type makes Xray's decoder refuse the whole outbound, so it does not count.
        bool xrayValueSet(const QJsonValue &value, XrayValue kind) {
            const bool text = value.isString() && !value.toString().trimmed().isEmpty();
            const bool list = value.isArray() && !value.toArray().isEmpty();
            switch (kind) {
            case XrayValue::Flag: return value.isBool() && value.toBool();
            case XrayValue::Text: return text;
            case XrayValue::List: return list;
            case XrayValue::TextOrList: return text || list;
            case XrayValue::Object: return value.isObject() && !value.toObject().isEmpty();
            }
            return false;
        }

        void xrayCollectUnmodelled(const QJsonObject &object, const QString &at, std::initializer_list<XrayKey> keys,
                                   QList<XrayUnmodelledKey> &found) {
            for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                for (const auto &key : keys) {
                    const QLatin1String name(key.name);
                    if (it.key().compare(name, Qt::CaseInsensitive) != 0) continue;
                    if ((!key.modelled || it.key() != name) && xrayValueSet(it.value(), key.value)) {
                        found.append(XrayUnmodelledKey{at + it.key(), key.modelled ? QString(name) : QString(), key.protects});
                    }
                    break;
                }
            }
        }

        // Set security keys Xray reads that the typed VLESS model would drop.
        QList<XrayUnmodelledKey> xrayUnmodelledKeys(const QJsonObject &out) {
            using V = XrayValue;
            QList<XrayUnmodelledKey> found;
            xrayCollectUnmodelled(out, {}, {{"streamSettings", V::Object, true, true}}, found);
            const auto stream = out["streamSettings"].toObject();
            const QString at = QStringLiteral("streamSettings.");
            xrayCollectUnmodelled(stream, at, {{"security", V::Text, true, true}}, found);
            const auto security = stream["security"].toString().trimmed().toLower();
            // Xray reads only the block its security selects, which a security spelled in another case makes unknown.
            bool securityCased = false;
            for (auto it = stream.constBegin(); it != stream.constEnd(); ++it) {
                if (it.key() == QLatin1String("security") || it.key().compare(QLatin1String("security"), Qt::CaseInsensitive) != 0) continue;
                securityCased = securityCased || xrayValueSet(it.value(), V::Text);
            }
            if (securityCased || security == "tls") xrayCollectUnmodelled(stream, at, {{"tlsSettings", V::Object, true, true}}, found);
            if (securityCased || security == "reality") xrayCollectUnmodelled(stream, at, {{"realitySettings", V::Object, true, true}}, found);
            if (security == "tls") {
                xrayCollectUnmodelled(stream["tlsSettings"].toObject(), at + QStringLiteral("tlsSettings."), {
                    {"serverName", V::Text, true, false}, {"pinnedPeerCertSha256", V::Text, true, true},
                    {"verifyPeerCertByName", V::Text, true, true}, {"alpn", V::TextOrList, true, false},
                    {"fingerprint", V::Text, true, false}, {"cipherSuites", V::Text, true, false},
                    {"echConfigList", V::Text, true, true}, {"useSystemCA", V::Flag, true, false}, {"allowInsecure", V::Flag, true, false},
                    {"minVersion", V::Text, false, false}, {"maxVersion", V::Text, false, false},
                    {"curvePreferences", V::TextOrList, false, false}, {"certificates", V::List, false, false},
                    {"disableSystemRoot", V::Flag, false, true}}, found);
            } else if (security == "reality") {
                xrayCollectUnmodelled(stream["realitySettings"].toObject(), at + QStringLiteral("realitySettings."), {
                    {"serverName", V::Text, true, false}, {"fingerprint", V::Text, true, false},
                    {"password", V::Text, true, true}, {"publicKey", V::Text, true, true}, {"shortId", V::Text, true, true},
                    {"spiderX", V::Text, true, false}, {"mldsa65Verify", V::Text, true, true}}, found);
            }
            return found;
        }

        Validation::Issue xrayUnmodelledIssue(const XrayUnmodelledKey &key) {
            if (key.spelling.isEmpty()) {
                return parserWarning(QCoreApplication::translate("Validation", "A VLESS profile cannot store this setting, so it was ignored. Such an outbound is kept as written only when nothing else in it needs fixing."), key.path);
            }
            if (key.protects) {
                return parserError(QCoreApplication::translate("Validation", "Rename this key to \"%1\": Throne reads only that spelling, and dropping its value would weaken the connection's security.").arg(key.spelling), key.path);
            }
            return parserWarning(QCoreApplication::translate("Validation", "Rename this key to \"%1\": Throne reads only that spelling, so its value was ignored.").arg(key.spelling), key.path);
        }

        // Values the typed parse fixes without a note; a verbatim copy would hand Xray the originals, which it refuses.
        bool xrayTypedRepaired(const QJsonObject &out, const Configs::xrayVless &typed) {
            const auto differs = [](const QJsonObject &object, const QString &key, const QString &kept) {
                return object.value(key).toString() != kept;
            };
            const auto settings = out["settings"].toObject();
            const auto user = xrayServerInVnext(settings)
                ? settings["vnext"].toArray().first().toObject()["users"].toArray().first().toObject() : settings;
            if (differs(user, "flow", typed.flow) || differs(user, "encryption", typed.encryption)) return true;
            const auto stream = out["streamSettings"].toObject();
            const auto &s = *typed.streamSetting;
            if (stream.contains("security") && stream["security"].toString().toLower() != s.security) return true;
            // Old mask names and xdns shapes are upgraded, and a legacy mKCP header or seed becomes masks.
            if (s.finalmask != stream.value("finalmask").toObject()) return true;
            // The typed profile keeps neither key in any spelling, while Xray reads every spelling of sockopt.
            for (auto s = stream.constBegin(); s != stream.constEnd(); ++s) {
                if (s.key().compare(QLatin1String("sockopt"), Qt::CaseInsensitive) != 0) continue;
                const auto sockopt = s.value().toObject();
                for (auto it = sockopt.constBegin(); it != sockopt.constEnd(); ++it) {
                    if (it.key().compare(QLatin1String("dialerProxy"), Qt::CaseInsensitive) == 0
                        || it.key().compare(QLatin1String("domainStrategy"), Qt::CaseInsensitive) == 0) {
                        return true;
                    }
                }
            }
            // StripForeignState drops them from the download leg too.
            for (auto leg : Configs::XrayDownloadLeg(out)) {
                if (Configs::StripXrayDialerState(leg)) return true;
            }
            if (s.security == "tls") return differs(stream["tlsSettings"].toObject(), "fingerprint", s.TLS->fingerprint);
            if (s.security != "reality") return false;
            const auto reality = stream["realitySettings"].toObject();
            const auto password = reality["password"].toString();
            // Xray takes any non-empty password over publicKey, so a blank one fails there.
            if (!password.isEmpty() && password.trimmed().isEmpty()) return true;
            const auto keyField = password.trimmed().isEmpty() ? QStringLiteral("publicKey") : QStringLiteral("password");
            // xrayReality::Build drops "unsafe", which Xray refuses for REALITY.
            return s.reality->fingerprint.toLower() == Configs::tlsUnsafeFingerprint || differs(reality, "fingerprint", s.reality->fingerprint)
                   || differs(reality, keyField, s.reality->password) || differs(reality, "shortId", s.reality->shortId)
                   || differs(reality, "mldsa65Verify", s.reality->mldsa65Verify);
        }

        bool looksLikeOvpnConfig(std::string_view text) {
            bool hasRemote = false;
            bool hasClientMarker = false;
            bool result = false;
            scan::forEachLine(text, [&](std::string_view raw) {
                const auto line = scan::trim(raw);
                if (line.empty() || line.front() == '#' || line.front() == ';') return true;
                const auto blank = line.find_first_of(" \t");
                const auto directive = blank == npos ? std::string_view() : line.substr(0, blank);
                if (directive == "remote" || line == "<ca>" || line == "<tls-auth>" || line == "<tls-crypt>" ||
                    line == "<tls-crypt-v2>" || line == "<secret>") {
                    hasRemote = true;
                }
                if (line == "client" || line == "tls-client" || directive == "dev" || directive == "dev-type" || directive == "proto") {
                    hasClientMarker = true;
                }
                result = hasRemote && hasClientMarker;
                return !result;
            });
            return result;
        }

        bool looksLikeOpenConnectProfile(std::string_view text) {
            if (text.find("<AnyConnectProfile") != npos || text.find("<ServerList") != npos) return true;
            // array is refused later with its reason.
            static const QRegularExpression fileRe(R"(^[ \t]*protocol(?:[ \t]*=[ \t]*|[ \t]+)(?:anyconnect|nc|gp|pulse|f5|fortinet|array)[ \t]*$)",
                                                   QRegularExpression::MultilineOption);
            bool matched = false;
            if (text.find("protocol") != npos) {
                scan::forEachLine(text, [&](std::string_view raw) {
                    if (raw.find("protocol") == npos) return true;
                    const auto line = QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size()));
                    matched = fileRe.match(line).hasMatch();
                    return !matched;
                });
            }
            return matched;
        }

        // qUncompress allocates whatever size the 4-byte header claims before inflating, so validate the zlib header and cap it first.
        QByteArray uncompressVpnPayload(const QByteArray &data) {
            constexpr quint32 maxSize = 16 * 1024 * 1024;
            if (data.size() < 6) return {};
            const auto bytes = reinterpret_cast<const uchar *>(data.constData());
            const quint32 expected = qFromBigEndian<quint32>(bytes);
            const uint cmf = bytes[4], flg = bytes[5];
            if (expected == 0 || expected > maxSize || (cmf & 0x0F) != 8 || ((cmf << 8) | flg) % 31 != 0) return {};
            return qUncompress(data);
        }

        // A YAML key, quoted or not, stands at the start of a line, behind list dashes or in a flow mapping.
        bool hasClashKey(std::string_view text, std::string_view key) {
            for (auto at = text.find(key); at != npos; at = text.find(key, at + key.size())) {
                auto before = text.substr(0, at);
                auto after = text.substr(at + key.size());
                if (before.ends_with('"') || before.ends_with('\'')) {
                    if (!after.starts_with(before.back())) continue;
                    before.remove_suffix(1);
                    after.remove_prefix(1);
                }
                const auto colon = after.find_first_not_of(" \t");
                if (colon == npos || after[colon] != ':') continue;
                const auto last = before.find_last_not_of(" \t");
                if (last != npos && (before[last] == '{' || before[last] == ',')) return true;
                const auto lineEnd = before.find_last_not_of(" \t-");
                if (!before.ends_with('-') && (lineEnd == npos || before[lineEnd] == '\n' || before[lineEnd] == '\r')) return true;
            }
            return false;
        }

        bool looksLikeClash(std::string_view text) {
            if (text.find("proxies") == npos) return false;
            bool found = false;
            scan::forEachItem(text, [&](std::string_view item) {
                if (found || !hasClashKey(item, "proxies")) return;
                const auto line = scan::trim(item);
                if (line.front() == '#' || !scan::linkScheme(line).empty()) return;
                // JSON among other items is read on its own.
                found = (line.front() != '{' && line.front() != '[') || QJsonDocument::fromJson(scan::stripJsonComments(line)).isNull();
            });
            return found;
        }

        // A Clash file can hold a web address on a line of its own, so that is no sign of a list of links.
        bool hasShareLinkLine(std::string_view text) {
            bool found = false;
            scan::forEachLine(text, [&](std::string_view raw) {
                const auto line = scan::trim(raw);
                found = !scan::linkScheme(line).empty() && !webAddress(toQString(line));
                return !found;
            });
            return found;
        }

        // A NUL in the first four bytes makes fkYAML decode as UTF-16/32 and read out of bounds (#1746).
        std::string sanitizeClashYaml(std::string_view text) {
            QString normalized = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
            normalized.remove(QChar(QChar::Null));
            if (normalized.startsWith(QChar(QChar::ByteOrderMark))) normalized.remove(0, 1);
            return normalized.toStdString();
        }

        // Text the sanitize would return unchanged is read in place.
        fkyaml::node parseClashYaml(std::string_view text) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
            if (!text.starts_with("\xEF\xBB\xBF") && QByteArrayView(text.data(), static_cast<qsizetype>(text.size())).isValidUtf8()
                && text.find('\0') == npos) {
                return fkyaml::node::deserialize(text.data(), text.data() + text.size());
            }
#endif
            const std::string sanitized = sanitizeClashYaml(text);
            return fkyaml::node::deserialize(sanitized.data(), sanitized.data() + sanitized.size());
        }

        // Diagnostics only: a hostile entry can make even the name lookup throw.
        QString clashEntryName(const fkyaml::node &node) {
            try {
                return parserElide(QString::fromStdString(clash::ProxyName(node)));
            } catch (...) {
                return {};
            }
        }

        // Thrown past ClashMerges' limits; Parser::clash then reports the entry, or the document, as unreadable.
        struct ClashMergeLimit {};

        // Flattens YAML merge keys as gopkg.in/yaml.v3 (mihomo) does; fkYAML keeps "<<" as an ordinary key.
        class ClashMerges {
        public:
            // Without "<<" in the text there is nothing to flatten, so such documents skip the scan entirely.
            explicit ClashMerges(std::string_view text) : enabled(text.find("<<") != std::string_view::npos) {}

            std::optional<fkyaml::node> entry(const fkyaml::node &node) {
                if (!enabled) return std::nullopt;
                entryWork = 0;
                return flatten(node, 0);
            }

            // Follows only the root's own merge key, so a proxies list supplied by an anchor is found.
            const fkyaml::node *rootValue(const fkyaml::node &root, const char *key) {
                entryWork = 0;
                return lookup(root, fkyaml::node(key), 0);
            }

        private:
            static constexpr int kDepth = 32;
            static constexpr std::size_t kEntryWork = 1 << 16;
            static constexpr std::size_t kDocumentWork = 1 << 22;

            const bool enabled;
            std::size_t entryWork = 0;
            std::size_t documentWork = 0;
            // Anchored values found free of merge keys; aliases share their anchor's value, so each is scanned once.
            QSet<const void *> clean;

            void spend() {
                if (++entryWork > kEntryWork || ++documentWork > kDocumentWork) throw ClashMergeLimit{};
            }

            static bool isMergeKey(const fkyaml::node &key) {
                return key.is_string() && key.as_str() == "<<";
            }

            static bool isMappingList(const fkyaml::node &value) {
                if (!value.is_sequence()) return false;
                const auto &items = value.as_seq();
                return std::all_of(items.begin(), items.end(), [](const fkyaml::node &item) { return item.is_mapping(); });
            }

            const fkyaml::node *lookup(const fkyaml::node &mapping, const fkyaml::node &key, int depth) {
                if (depth > kDepth) throw ClashMergeLimit{};
                spend();
                const auto &map = mapping.as_map();
                if (const auto it = map.find(key); it != map.end()) return &it->second;
                const auto merge = enabled ? map.find(fkyaml::node("<<")) : map.end();
                if (merge == map.end()) return nullptr;
                if (merge->second.is_mapping()) return lookup(merge->second, key, depth + 1);
                if (!isMappingList(merge->second)) return nullptr;
                for (const auto &source : merge->second.as_seq()) {
                    if (const auto *value = lookup(source, key, depth + 1)) return value;
                }
                return nullptr;
            }

            // Copying an anchor node would destroy the anchored value along with the copy, so anchors become aliases.
            fkyaml::node copy(const fkyaml::node &node, int depth) {
                if (depth > kDepth) throw ClashMergeLimit{};
                spend();
                if (node.is_anchor()) return fkyaml::node::alias_of(node);
                if (node.is_alias()) return node;
                if (node.is_sequence()) {
                    auto out = fkyaml::node::sequence();
                    for (const auto &item : node.as_seq()) out.as_seq().push_back(copy(item, depth + 1));
                    return out;
                }
                if (node.is_mapping()) {
                    auto out = fkyaml::node::mapping();
                    for (const auto &[key, value] : node.as_map()) out.as_map().emplace(copy(key, depth + 1), copy(value, depth + 1));
                    return out;
                }
                return node;
            }

            // Explicit keys are already in `out`; within a list, earlier mappings win.
            void mergeFrom(fkyaml::node &out, const fkyaml::node &value, int depth) {
                if (depth > kDepth) throw ClashMergeLimit{};
                if (value.is_mapping()) {
                    mergeMapping(out, value, depth);
                } else if (isMappingList(value)) {
                    for (const auto &source : value.as_seq()) mergeMapping(out, source, depth);
                }
            }

            void mergeMapping(fkyaml::node &out, const fkyaml::node &source, int depth) {
                const fkyaml::node *nested = nullptr;
                for (const auto &[key, value] : source.as_map()) {
                    spend();
                    if (isMergeKey(key)) {
                        nested = &value;
                    } else if (!out.as_map().contains(key)) {
                        auto flat = flatten(value, depth + 1);
                        out.as_map().emplace(copy(key, depth + 1), flat ? std::move(*flat) : copy(value, depth + 1));
                    }
                }
                if (nested != nullptr) mergeFrom(out, *nested, depth + 1);
            }

            // Merge keys nested deeper than kDepth are not looked for.
            std::optional<fkyaml::node> flatten(const fkyaml::node &node, int depth) {
                if (depth > kDepth) return std::nullopt;
                spend();
                const bool shared = node.is_anchor() || node.is_alias();
                std::optional<fkyaml::node> out;
                if (node.is_mapping()) {
                    const auto &map = node.as_map();
                    if (shared && clean.contains(&map)) return std::nullopt;
                    const fkyaml::node *merge = nullptr;
                    for (auto it = map.begin(); it != map.end(); ++it) {
                        const bool isMerge = isMergeKey(it->first);
                        std::optional<fkyaml::node> value;
                        if (!isMerge) value = flatten(it->second, depth + 1);
                        if (!out && !isMerge && !value) continue;
                        if (!out) {
                            out.emplace(fkyaml::node::mapping());
                            for (auto prev = map.begin(); prev != it; ++prev)
                                out->as_map().emplace(copy(prev->first, depth + 1), copy(prev->second, depth + 1));
                        }
                        if (isMerge) {
                            merge = &it->second;
                        } else {
                            out->as_map().emplace(copy(it->first, depth + 1), value ? std::move(*value) : copy(it->second, depth + 1));
                        }
                    }
                    if (merge != nullptr) mergeFrom(*out, *merge, depth + 1);
                    if (!out && shared) clean.insert(&map);
                } else if (node.is_sequence()) {
                    const auto &items = node.as_seq();
                    if (shared && clean.contains(&items)) return std::nullopt;
                    for (std::size_t i = 0; i < items.size(); ++i) {
                        auto item = flatten(items[i], depth + 1);
                        if (!out && !item) continue;
                        if (!out) {
                            out.emplace(fkyaml::node::sequence());
                            for (std::size_t prev = 0; prev < i; ++prev) out->as_seq().push_back(copy(items[prev], depth + 1));
                        }
                        out->as_seq().push_back(item ? std::move(*item) : copy(items[i], depth + 1));
                    }
                    if (!out && shared) clean.insert(&items);
                }
                return out;
            }
        };

        class Parser {
        public:
            Parser(const ParseSink &sink, QString fileName) : sink(sink), fileName(std::move(fileName)) {}

            void document(std::string_view raw, bool allowBase64, bool needParse, int depth, const QString &overrideName = QString());

            // Names a lone unnamed profile after the file, then hands it to the sink.
            void finish() {
                if (held != nullptr) setNameIfEmpty(*held, {fileName});
                release();
            }

        private:
            const ParseSink &sink;
            const QString fileName;
            // A file's first profile waits until it is known to be the only one.
            ProfilePtr held;
            int produced = 0;
            int reported = 0;

            void produce(ProfilePtr ent) {
                if (ent == nullptr) return;
                ++produced;
                if (!fileName.isEmpty() && produced == 1) {
                    held = std::move(ent);
                    return;
                }
                release();
                if (sink.profile) sink.profile(std::move(ent));
            }

            void release() {
                if (held != nullptr && sink.profile) sink.profile(std::move(held));
                held.reset();
            }

            // `source` is a callable: labels are only built for items that have something to report.
            template <typename Source>
            void report(Source &&source, bool imported, Validation::Issues issues, QList<LinkedSubscription> subscriptions = {}) {
                if (!sink.report) return;
                ++reported;
                sink.report(ParseReport{source(), imported, std::move(issues), false, std::move(subscriptions)});
            }

            // About the whole document rather than one profile: its errors become the import's reasons.
            void reportDocument(const QString &source, Validation::Issues issues, QList<LinkedSubscription> subscriptions = {}) {
                if (!sink.report) return;
                ++reported;
                sink.report(ParseReport{source, false, std::move(issues), true, std::move(subscriptions)});
            }

            // The scope covers the parse only: it must be closed before any sink callback runs.
            template <typename Parse>
            static bool scoped(Parse &&parse, Validation::Issues &issues) {
                Configs::ParseDiag::Scope scope;
                const bool ok = parse();
                issues << scope.take();
                return ok;
            }

            // Import checks after a parse; an Error refuses the profile, warnings travel with it.
            template <typename Source>
            void accept(const ProfilePtr &ent, bool parsed, Validation::Issues issues, Source &&source,
                        QList<LinkedSubscription> subscriptions = {}) {
                bool imported = false;
                if (!parsed) {
                    if (!Validation::HasError(issues)) issues << parserError(QCoreApplication::translate("Validation", "Could not be parsed."));
                } else {
                    ent->outbound->StripForeignState(issues);
                    ent->outbound->Validate(issues);
                    imported = !Validation::HasError(issues);
                }
                if (!imported || !issues.isEmpty() || !subscriptions.isEmpty()) report(source, imported, std::move(issues), std::move(subscriptions));
                if (imported) produce(ent);
            }

            void documentBody(std::string_view text, bool needParse, int depth, const QString &overrideName);
            void reportJsonSyntax(std::string_view text, const QJsonParseError &error);
            void json(const QJsonDocument &doc, std::string_view text, const QString &overrideName, bool wholeDocument);
            void singBox(const QJsonDocument &doc, SingBoxSubType type);
            void xray(const QJsonDocument &doc, XraySubType type);
            void xrayOutbound(const QJsonObject &out, int index, Validation::Issues notes);
            void sip008(const QJsonArray &servers);
            void trustTunnelSubscription(const QJsonObject &sub);
            void outlineJson(const QJsonObject &obj, const QString &overrideName, bool wholeDocument);
            // Both return false when the text holds share links instead, whose lines still have to be read.
            bool clash(std::string_view text);
            bool clashFailed(std::string_view text, const QString &reason);
            void clashProxy(const fkyaml::node &node, int index);
            void wireguardFile(std::string_view text, const QString &overrideName);
            void openVpnFile(std::string_view text, const QString &fallbackName);
            void openConnectProfile(std::string_view text, const QString &fallbackName);
            void link(std::string_view line, int depth, const QString &overrideName);
            void jsonLink(const QString &str, bool throneAdd);
            void vpnLink(const QString &str, int depth);
        };

        void Parser::document(std::string_view raw, bool allowBase64, bool needParse, int depth, const QString &overrideName) {
            if (depth > kMaxDepth) return;
            const auto text = scan::trim(raw);
            if (text.empty()) return;

            if (allowBase64) {
                if (const auto decoded = scan::decodeBlob(text); !decoded.isEmpty()) {
                    document(scan::view(decoded), false, true, depth + 1, overrideName);
                    return;
                }
            }

            if (text.front() == '{' || text.front() == '[' || text.front() == '/') {
                // sing-box and Xray read their configs through a comment filter.
                const auto stripped = scan::stripJsonComments(text);
                const auto body = scan::trim(scan::view(stripped));
                if (!body.empty() && (body.front() == '{' || body.front() == '[')) {
                    QJsonParseError error{};
                    const auto doc = QJsonDocument::fromJson(stripped, &error);
                    if (error.error == QJsonParseError::NoError) {
                        json(doc, body, overrideName, needParse);
                        return;
                    }
                    // Whole documents only: the per-line split of a broken one would repeat the error for every brace line.
                    if (needParse && looksLikeJson(body)) {
                        const int before = produced;
                        const int reportedBefore = reported;
                        documentBody(text, needParse, depth, overrideName);
                        if (produced == before && reported == reportedBefore) reportJsonSyntax(scan::view(stripped), error);
                        return;
                    }
                }
            }

            documentBody(text, needParse, depth, overrideName);
        }

        void Parser::documentBody(std::string_view text, bool needParse, int depth, const QString &overrideName) {
            if (needParse && looksLikeClash(text) && clash(text)) return;

            // An Outline YAML subscription: transport or error, and none of the Clash/Xray wrappers.
            if (needParse && (text.find("transport:") != npos || text.find("$type") != npos
                             || (text.find("error:") != npos && text.find("message:") != npos))) {
                QString outlineError;
                // Only the parse and node reads are caught; report and accept run outside so sink exceptions surface.
                try {
                    const auto root = parseClashYaml(text);
                    if (root.is_mapping() && !root.contains("proxies") && !root.contains("outbounds") && !root.contains("servers")
                        && !root.contains("type") && !root.contains("protocol")) {
                        if (root.contains("error")) {
                            const auto &err = root["error"];
                            if (err.is_mapping() && err.contains("message")) {
                                const auto &errMsg = err["message"];
                                if (errMsg.is_string()) {
                                    outlineError = sanitizeOutlineErrorMessage(QString::fromStdString(errMsg.get_value<std::string>()));
                                }
                            }
                        }
                    }
                } catch (...) {
                }
                if (!outlineError.isEmpty()) {
                    reportDocument(QCoreApplication::translate("Validation", "Outline subscription"), {parserError(outlineError)});
                    return;
                }
                QString docName;
                const bool isOutlineTransport = Configs::LooksLikeOutlineTransportDocument(toQString(text), &docName);
                if (isOutlineTransport) {
                    auto ent = Configs::ProfilesRepo::NewProfile("outline");
                    auto ol = ent->Outline();
                    // The raw YAML goes in verbatim: anchors &, aliases * and merge keys << must survive.
                    ol->use_transport_config = true;
                    ol->transport_config = toQString(text);
                    if (ol->name.isEmpty()) {
                        if (!docName.isEmpty()) ol->name = docName;
                        else if (!overrideName.isEmpty()) ol->name = overrideName;
                        // Not translated on purpose: reconcile matches by name, so it must not change with the UI language.
                        else if (fileName.isEmpty()) ol->name = QStringLiteral("Outline");
                    }
                    accept(ent, true, {}, [&] { return QCoreApplication::translate("Validation", "Outline subscription"); });
                    return;
                }
            }

            if (hasWireGuardSections(text)) {
                wireguardFile(text, overrideName);
                return;
            }

            // At depth 0 the whole file is this one config.
            if (looksLikeOvpnConfig(text)) {
                openVpnFile(text, depth == 0 ? fileName : QString());
                return;
            }

            if (looksLikeOpenConnectProfile(text)) {
                openConnectProfile(text, depth == 0 ? fileName : QString());
                return;
            }

            if (text.find("openconnect") != npos || text.find("protocol") != npos) {
                const auto parts = Configs::SplitOpenConnectCommands(toQString(text));
                for (const auto &part : parts) {
                    const auto bytes = part.text.toUtf8();
                    if (part.command) openConnectProfile(scan::view(bytes), depth == 0 && parts.size() == 1 ? fileName : QString());
                    else scan::forEachItem(scan::view(bytes), [&](std::string_view item) { document(item, true, false, depth + 1, overrideName); });
                }
                if (!parts.isEmpty()) return;
            }

            if (needParse && text.find('\n') != npos) {
                scan::forEachItem(text, [&](std::string_view item) { document(item, true, false, depth + 1, overrideName); });
                return;
            }

            link(text, depth, overrideName);
        }

        void Parser::reportJsonSyntax(std::string_view text, const QJsonParseError &error) {
            reportDocument({}, {parserError(jsonSyntaxMessage(text, error))});
        }

        void Parser::json(const QJsonDocument &doc, std::string_view text, const QString &overrideName, bool wholeDocument) {
            // Xray first: its configs share the "outbounds" wrapper with sing-box.
            const auto xrayType = getXraySubType(doc);
            if (xrayType == XraySubType::outboundObject) {
                xray(QJsonDocument(QJsonArray{doc.object()}), XraySubType::outboundJsonArray);
                return;
            }
            if (xrayType != XraySubType::invalid) {
                xray(doc, xrayType);
                return;
            }

            const auto subType = getSingBoxSubType(doc);
            if (subType == SingBoxSubType::outboundObject) {
                auto ent = Configs::ProfilesRepo::NewProfile("custom");
                ent->Custom()->type = Configs::Custom::CustomOutbound;
                ent->Custom()->config = toQString(text);
                const auto tag = doc.object()["tag"].toString();
                if (!tag.isEmpty()) ent->Custom()->name = tag;
                accept(ent, true, {}, [&] { return singBoxSource(false, tag, 1); });
                return;
            }
            if (subType != SingBoxSubType::invalid) {
                singBox(doc, subType);
                return;
            }

            if (looksLikeSip008Array(doc)) {
                sip008(doc.array());
                return;
            }
            if (looksLikeTrustTunnelSubscription(doc)) {
                trustTunnelSubscription(doc.object());
                return;
            }
            const auto outlineObj = doc.object();
            QString outlineError;
            if (looksLikeOutlineErrorJson(outlineObj, outlineError)) {
                reportDocument(QCoreApplication::translate("Validation", "Outline subscription"), {parserError(outlineError)});
                return;
            }
            if (looksLikeOutlineTransportJson(outlineObj) || isOutlineDynamicJson(outlineObj)) {
                outlineJson(outlineObj, overrideName, wholeDocument);
                return;
            }
            if (const auto servers = outlineObj.value("servers"); servers.isArray() && text.find("version") != npos) {
                sip008(servers.toArray());
                return;
            }
            // mihomo loads JSON configs too: YAML is a superset of JSON.
            if (doc.object()["proxies"].isArray()) {
                clash(text);
                return;
            }
            reportDocument({}, {parserError(QCoreApplication::translate("Validation", "Not a sing-box, Xray, SIP008 or Clash config."))});
        }

        void Parser::singBox(const QJsonDocument &doc, SingBoxSubType type) {
            QJsonArray outbounds, endpoints;
            if (type == SingBoxSubType::outboundInJson) {
                const auto json = doc.object();
                outbounds = json["outbounds"].toArray();
                endpoints = json["endpoints"].toArray();
            } else if (type == SingBoxSubType::outboundJsonArray) {
                outbounds = doc.array();
            } else {
                return;
            }

            const auto handle = [&](const QJsonValue &value, bool endpoint, int index) {
                if (!value.isObject()) return;
                const auto out = value.toObject();
                const auto source = [&] { return singBoxSource(endpoint, out["tag"].toString(), index); };
                if (out.isEmpty()) {
                    report(source, false, {parserWarning(QCoreApplication::translate("Validation", "Empty object."))});
                    return;
                }
                const auto type = out["type"].toString();
                const auto *protocol = Configs::Protocols::ForSingBox(type);
                if (protocol == nullptr) {
                    if (isSingBoxInfraType(type)) return;
                    report(source, false, {parserWarning(type.isEmpty()
                        ? QCoreApplication::translate("Validation", "Missing \"type\".")
                        : QCoreApplication::translate("Validation", "Unsupported sing-box type \"%1\".").arg(type))});
                    return;
                }
                auto ent = Configs::ProfilesRepo::NewProfile(protocol->Id());
                Validation::Issues issues;
                const bool parsed = scoped([&] { return ent->outbound->ParseFromJson(out); }, issues);
                // PasarGuard marks every WireGuard endpoint system; a kernel interface needs privileges and is Throne's to choose.
                if (auto *wireguard = ent->Wireguard(); parsed && wireguard != nullptr) wireguard->system = false;
                if (parsed) singBoxReportUnmodelled(out, issues);
                accept(ent, parsed, std::move(issues), source);
            };
            int index = 0;
            for (const auto &outbound : outbounds) handle(outbound, false, ++index);
            index = 0;
            for (const auto &endpoint : endpoints) handle(endpoint, true, ++index);
        }

        void Parser::xray(const QJsonDocument &doc, XraySubType type) {
            // Each element is a self-contained config (balancers, dialerProxy chains) that must run verbatim.
            if (type == XraySubType::configJsonArray) {
                int index = 0;
                for (const auto &c : doc.array()) {
                    ++index;
                    if (!c.isObject()) continue;
                    auto cfg = c.toObject();
                    if (!cfg.contains("outbounds")) continue;
                    if (cfg["outbounds"].isArray()) cfg["outbounds"] = xrayProxySettingsToDialers(cfg["outbounds"].toArray());
                    // Throne runs its own bridge inbound in place of the client listener, kept for its tag and settings;
                    // the other inbounds only risk port-bind conflicts.
                    Configs::KeepXrayClientListener(cfg);
                    auto ent = Configs::ProfilesRepo::NewProfile("custom");
                    ent->Custom()->type = Configs::Custom::CustomXrayFullConfig;
                    ent->Custom()->config = QJsonObject2QString(cfg, false);
                    const auto remarks = cfg["remarks"].toString();
                    if (!remarks.isEmpty()) ent->Custom()->name = remarks;
                    accept(ent, true, {}, [&] { return xrayConfigSource(remarks, index); });
                }
                return;
            }

            QJsonArray outbounds;
            if (type == XraySubType::outboundInJson) {
                outbounds = doc.object()["outbounds"].toArray();
            } else if (type == XraySubType::outboundJsonArray) {
                outbounds = doc.array();
            } else {
                return;
            }
            outbounds = xrayProxySettingsToDialers(outbounds);
            // An outbound another one dials through is a link of that chain, not a server of its own.
            QHash<QString, qsizetype> byTag;
            QList<QStringList> dialers;
            QSet<QString> linked;
            for (qsizetype i = 0; i < outbounds.size(); ++i) {
                const auto out = outbounds[i].toObject();
                const auto tag = out["tag"].toString();
                dialers << Configs::XrayDialerProxyTags(out);
                for (const auto &next : std::as_const(dialers.last())) {
                    if (next != tag) linked.insert(next);
                }
                if (!tag.isEmpty() && !byTag.contains(tag)) byTag.insert(tag, i);
            }
            for (qsizetype i = 0; i < outbounds.size(); ++i) {
                const int index = static_cast<int>(i) + 1;
                const auto out = outbounds[i].toObject();
                const auto tag = out["tag"].toString();
                if (out.isEmpty() || Configs::IsXrayInfraProtocol(out["protocol"].toString())) continue;
                if (!tag.isEmpty() && linked.contains(tag)) continue;
                QJsonArray chain{out};
                QSet<QString> seen{tag};
                QStringList missing;
                auto pending = dialers[i];
                while (!pending.isEmpty()) {
                    const auto next = pending.takeFirst();
                    if (seen.contains(next)) continue;
                    seen.insert(next);
                    if (!byTag.contains(next)) {
                        missing << next;
                        continue;
                    }
                    const auto at = byTag.value(next);
                    chain.append(outbounds[at]);
                    pending << dialers[at];
                }
                const bool alone = chain.size() == 1;
                Validation::Issues notes;
                for (const auto &hop : std::as_const(missing)) {
                    // A full config cannot run behind another profile, so a chain profile is no way out there.
                    notes << parserWarning(alone ? missingHopMessage(hop)
                                                 : QCoreApplication::translate("Validation", "This chain connects without \"%1\", which is not in the imported text. To keep it, import the whole config.").arg(hop),
                                           QStringLiteral("dialerProxy"));
                }
                for (qsizetype at = 0; at < chain.size() && !missing.isEmpty(); ++at) {
                    auto hop = chain[at].toObject();
                    dropMissingXrayDialers(hop, byTag);
                    chain[at] = hop;
                }
                if (alone) {
                    xrayOutbound(chain.first().toObject(), index, std::move(notes));
                    continue;
                }
                // Only the outbounds go: with no routing Xray sends everything to the first one, the head of the chain.
                auto ent = Configs::ProfilesRepo::NewProfile("custom");
                ent->Custom()->type = Configs::Custom::CustomXrayFullConfig;
                ent->Custom()->config = QJsonObject2QString(QJsonObject{{"outbounds", chain}}, false);
                if (!tag.isEmpty()) ent->Custom()->name = tag;
                accept(ent, true, std::move(notes), [&] { return xraySource(tag, index); });
            }
        }

        void Parser::xrayOutbound(const QJsonObject &out, int index, Validation::Issues notes) {
            if (out.isEmpty() || Configs::IsXrayInfraProtocol(out["protocol"].toString())) return;
            const auto source = [&] { return xraySource(out["tag"].toString(), index); };
            if (out["protocol"].toString() == "vless") {
                Validation::Issues issues;
                if (const auto normalized = normalizeXrayVlessForParse(out, issues); !normalized.isEmpty()) {
                    auto ent = Configs::ProfilesRepo::NewProfile("xrayvless");
                    if (scoped([&] { return ent->XrayVLESS()->ParseFromJson(normalized); }, issues)) {
                        adoptXrayXDriveFront(*ent->XrayVLESS());
                        const auto unmodelled = xrayUnmodelledKeys(out);
                        Validation::Issues checked;
                        if (!unmodelled.isEmpty()) ent->outbound->Validate(checked);
                        // A verbatim copy keeps the original values, so it fits only when Xray accepts them and the typed parse fixed nothing.
                        if (unmodelled.isEmpty() || Validation::HasError(checked) || !issues.isEmpty()
                            || xrayTypedRepaired(out, *ent->XrayVLESS())) {
                            for (const auto &key : unmodelled) issues << xrayUnmodelledIssue(key);
                            accept(ent, true, notes + issues, source);
                            return;
                        }
                        QStringList paths;
                        for (const auto &key : unmodelled) paths << key.path;
                        notes << parserWarning(QCoreApplication::translate("Validation", "Imported as a custom Xray outbound to keep %1, which a VLESS profile would drop.")
                                                   .arg(paths.join(QStringLiteral(", "))));
                    }
                }
            }
            // Kept verbatim, so nothing was lost; the notes of a failed typed parse no longer apply.
            auto ent = Configs::ProfilesRepo::NewProfile("custom");
            ent->Custom()->type = Configs::Custom::CustomXrayOutbound;
            ent->Custom()->config = QJsonObject2QString(out, false);
            if (const auto tag = out["tag"].toString(); !tag.isEmpty()) ent->Custom()->name = tag;
            accept(ent, true, std::move(notes), source);
        }

        void Parser::trustTunnelSubscription(const QJsonObject &sub) {
            auto ent = Configs::ProfilesRepo::NewProfile("trusttunnel");
            Validation::Issues issues;
            const bool parsed = scoped([&] {
                if (!ent->outbound->ParseFromJson(trustTunnelSubscriptionOutbound(sub))) return false;
                // The deep link's mapping: chrome_canary, okhttp and boringssl have no fingerprint of their own name.
                if (const auto profile = sub["tls_profile"].toString().trimmed(); Configs::trustTunnelTlsProfiles.contains(profile.toLower())) {
                    ent->TrustTunnel()->ApplyTlsProfile(profile);
                }
                return true;
            }, issues);
            if (parsed && ent->outbound->name.isEmpty()) ent->outbound->name = sub["hostname"].toString().trimmed();
            accept(ent, parsed, std::move(issues), [&] { return QCoreApplication::translate("Validation", "TrustTunnel subscription"); });
        }

        void Parser::outlineJson(const QJsonObject &obj, const QString &overrideName, bool wholeDocument) {
            auto ent = Configs::ProfilesRepo::NewProfile("outline");
            Validation::Issues issues;
            const auto parsed = scoped([&] { return ent->Outline()->ParseFromOutlineJson(obj); }, issues);
            // A stable name lets reconcile update the profile in place when a dynamic key rotates; finish() names a lone one after fileName.
            if (parsed) {
                ent->outbound->name = ent->outbound->name.trimmed();
                if (ent->outbound->name.isEmpty()) {
                    if (!overrideName.isEmpty()) ent->outbound->name = overrideName;
                    else if (wholeDocument && fileName.isEmpty()) ent->outbound->name = QStringLiteral("Outline");
                }
            }
            accept(ent, parsed, std::move(issues), [&] { return QCoreApplication::translate("Validation", "Outline subscription"); });
        }

        void Parser::sip008(const QJsonArray &servers) {
            int index = 0;
            for (const auto &o : servers) {
                ++index;
                const auto source = [&] { return QCoreApplication::translate("Validation", "SIP008 server #%1").arg(index); };
                const auto out = o.toObject();
                if (out.isEmpty()) {
                    report(source, false, {parserWarning(QCoreApplication::translate("Validation", "Empty server object."))});
                    continue;
                }
                auto ent = Configs::ProfilesRepo::NewProfile("shadowsocks");
                Validation::Issues issues;
                const bool parsed = scoped([&] { return ent->ShadowSocks()->ParseFromSIP008(out); }, issues);
                accept(ent, parsed, std::move(issues), source);
            }
        }

        // The servers of a damaged Clash file beside the links must not go unnoticed.
        bool Parser::clashFailed(std::string_view text, const QString &reason) {
            const bool links = hasShareLinkLine(text);
            if (!links || hasClashKey(text, "type")) reportDocument({}, {parserError(reason)});
            return !links;
        }

        bool Parser::clash(std::string_view text) {
            try {
                const fkyaml::node root = parseClashYaml(text);
                ClashMerges merges(text);
                const bool mapping = root.is_mapping();
                const fkyaml::node *proxies = mapping ? merges.rootValue(root, "proxies") : nullptr;
                const fkyaml::node *providers = mapping ? merges.rootValue(root, "proxy-providers") : nullptr;
                Validation::Issues providerIssues;
                QList<LinkedSubscription> linked;
                if (providers != nullptr) {
                    for (const auto &provider : clash::ReadProxyProviders(*providers)) {
                        const auto name = QString::fromStdString(provider.name);
                        const auto url = QString::fromStdString(provider.url).trimmed();
                        const auto scheme = QUrl(url).scheme().toLower();
                        if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
                            providerIssues << parserWarning(QCoreApplication::translate("Validation", "The proxy-provider \"%1\" was not downloaded; add it as a subscription: %2").arg(name, url));
                            linked << LinkedSubscription{name, url};
                        } else {
                            providerIssues << parserWarning(QCoreApplication::translate("Validation", "The proxy-provider \"%1\" was not read.").arg(name));
                        }
                    }
                }
                if (proxies == nullptr || !proxies->is_sequence() || proxies->empty()) {
                    if (providers == nullptr) return clashFailed(text, QCoreApplication::translate("Validation", "This Clash config has no proxies list."));
                    providerIssues.prepend(parserError(QCoreApplication::translate("Validation", "This Clash config only lists proxy-providers, which are not downloaded. Add each provider's URL as a subscription instead.")));
                    reportDocument({}, std::move(providerIssues), std::move(linked));
                    return true;
                }
                if (!providerIssues.isEmpty()) reportDocument({}, std::move(providerIssues), std::move(linked));

                int index = 0;
                for (const auto &node : *proxies) {
                    ++index;
                    QString reason;
                    std::optional<fkyaml::node> merged;
                    try {
                        merged = merges.entry(node);
                        clashProxy(merged ? *merged : node, index);
                        continue;
                    } catch (const std::exception &ex) {
                        reason = QCoreApplication::translate("Validation", "Could not be read: %1").arg(QString::fromUtf8(ex.what()));
                    } catch (...) {
                        reason = QCoreApplication::translate("Validation", "Could not be read.");
                    }
                    report([&] { return clashSource(clashEntryName(merged ? *merged : node), index); }, false, {parserError(reason)});
                }
                return true;
            // fkYAML can throw beyond fkyaml::exception on hostile input (bad_alloc, length_error).
            } catch (const std::exception &ex) {
                return clashFailed(text, QCoreApplication::translate("Validation", "Could not read the Clash config: %1.").arg(QString::fromUtf8(ex.what())));
            } catch (...) {
                return clashFailed(text, QCoreApplication::translate("Validation", "Could not read the Clash config."));
            }
        }

        // One entry at a time: clash::Proxies is several KB even when empty.
        void Parser::clashProxy(const fkyaml::node &node, int index) {
            ProfilePtr ent;
            QString name;
            QString unsupported;
            bool infra = false;
            bool parsed = false;
            Validation::Issues issues;
            {
                Configs::ParseDiag::Scope scope;
                const auto out = node.get_value<clash::Proxies>();
                name = QString::fromStdString(out.name);
                if (const auto *protocol = Configs::Protocols::ForClash(out.type); protocol == nullptr) {
                    infra = isClashInfraType(out.type);
                    unsupported = QString::fromStdString(out.type);
                } else {
                    ent = Configs::ProfilesRepo::NewProfile(clashUsesXrayVless(out) ? QLatin1String("xrayvless") : protocol->Id());
                    parsed = ent->outbound->ParseFromClash(out);
                    if (const auto dialer = QString::fromStdString(out.dialer_proxy).trimmed(); !dialer.isEmpty()) {
                        Configs::ParseDiag::Warn(QStringLiteral("dialer-proxy"), missingHopMessage(dialer));
                    }
                }
                issues = scope.take();
            }
            const auto source = [&] { return clashSource(name, index); };
            if (ent == nullptr) {
                if (infra) return;
                issues << parserWarning(unsupported.isEmpty()
                    ? QCoreApplication::translate("Validation", "Missing \"type\".")
                    : QCoreApplication::translate("Validation", "Unsupported Clash type \"%1\".").arg(unsupported));
                report(source, false, std::move(issues));
                return;
            }
            accept(ent, parsed, std::move(issues), source);
        }

        void Parser::wireguardFile(std::string_view text, const QString &overrideName) {
            auto ent = Configs::ProfilesRepo::NewProfile("wireguard");
            Validation::Issues issues;
            const bool parsed = scoped([&] { return ent->Wireguard()->ParseFromLink(toQString(text)); }, issues);
            if (parsed) {
                const auto names = extractWireGuardNames(text);
                setNameIfEmpty(*ent, {overrideName, names.explicitName, names.peerComment});
            } else if (!Validation::HasError(issues)) {
                if (ent->Wireguard()->private_key.trimmed().isEmpty()) {
                    issues << parserError(QCoreApplication::translate("Validation", "The [Interface] section has no PrivateKey."), "PrivateKey");
                }
                if (ent->Wireguard()->peer->public_key.trimmed().isEmpty()) {
                    issues << parserError(QCoreApplication::translate("Validation", "The [Peer] section has no PublicKey."), "PublicKey");
                }
            }
            accept(ent, parsed, std::move(issues), [&] {
                return namedFileSource(QCoreApplication::translate("Validation", "WireGuard config"),
                                       parsed ? ent->outbound->name : overrideName);
            });
        }

        // fallbackName is set before the parse: the config's friendly name overrides it, the server host only fills an empty one.
        void Parser::openVpnFile(std::string_view text, const QString &fallbackName) {
            QStringList problems;
            auto ent = Configs::ProfilesRepo::NewProfile("openvpn");
            ent->outbound->name = fallbackName;
            Validation::Issues issues;
            const bool ok = scoped([&] { return Configs::ParseOvpnConfig(toQString(text), *ent->OpenVPN(), &problems, sink.offerAddresses); }, issues);
            appendImporterNotes(issues, problems, ok);
            accept(ent, ok, std::move(issues), [&] {
                return namedFileSource(QCoreApplication::translate("Validation", "OpenVPN config"), ent->outbound->name);
            });
        }

        void Parser::openConnectProfile(std::string_view text, const QString &fallbackName) {
            QStringList problems;
            const auto str = toQString(text);
            const auto kind = [] { return QCoreApplication::translate("Validation", "OpenConnect profile"); };
            if (text.find("<AnyConnectProfile") != npos || text.find("<ServerList") != npos) {
                QList<std::shared_ptr<Configs::openconnect>> hosts;
                Validation::Issues issues;
                const bool ok = scoped([&] { return Configs::ParseAnyConnectXml(str, hosts, &problems); }, issues);
                appendImporterNotes(issues, problems, ok);
                if (!ok) {
                    if (!Validation::HasError(issues)) issues << parserError(QCoreApplication::translate("Validation", "Could not be parsed."));
                    reportDocument(kind(), std::move(issues));
                    return;
                }
                if (!issues.isEmpty()) reportDocument(kind(), std::move(issues));
                for (const auto &host : hosts) {
                    auto ent = Configs::ProfilesRepo::NewProfile("openconnect");
                    ent->outbound = host;
                    accept(ent, true, {}, [&] { return namedFileSource(kind(), host->name); });
                }
                return;
            }

            auto ent = Configs::ProfilesRepo::NewProfile("openconnect");
            // As in openVpnFile: the server address only fills an empty name.
            ent->outbound->name = fallbackName;
            Validation::Issues issues;
            const bool ok = scoped([&] { return Configs::ParseOpenConnectProfile(str, *ent->OpenConnect(), &problems, sink.offerAddresses); }, issues);
            appendImporterNotes(issues, problems, ok);
            accept(ent, ok, std::move(issues), [&] { return namedFileSource(kind(), ent->outbound->name); });
        }

        void Parser::link(std::string_view line, int depth, const QString &overrideName) {
            if (line.starts_with("//") || line.starts_with("#") || line.size() < 2) return;

            if (line.starts_with("json://")) {
                jsonLink(toQString(line), false);
                return;
            }
            if (scan::startsWithNoCase(line, "throne://add/")) {
                jsonLink(toQString(line), true);
                return;
            }
            if (scan::startsWithNoCase(line, "vpn://")) {
                vpnLink(toQString(line), depth);
                return;
            }

            const auto *protocol = Configs::Protocols::ForLink(line);
            if (protocol == nullptr) {
                if (isRoutingLink(line)) return;
                if (const auto wrapped = UnwrapSubscriptionLink(toQString(line)); !wrapped.none()) {
                    const auto message = wrapped.refusal.isEmpty()
                        ? QCoreApplication::translate("Validation", "This link adds a subscription in another app; it was not added here.")
                        : wrapped.refusal;
                    QList<LinkedSubscription> linked;
                    if (!wrapped.url.isEmpty()) linked << LinkedSubscription{wrapped.name, wrapped.url};
                    reportDocument(linkSource(toQString(line), nullptr), {parserWarning(message)}, std::move(linked));
                    return;
                }
                if (const auto scheme = scan::linkScheme(line); !scheme.empty() && sink.report) {
                    const auto written = toQString(scheme);
                    const auto lower = written.toLower();
                    const bool known = lower == "json" || Configs::Protocols::ForLink((lower + "://").toStdString()) != nullptr;
                    const auto message = known
                        ? QCoreApplication::translate("Validation", "Write the link type in lower case: \"%1://\", not \"%2://\".").arg(lower, written)
                        : QCoreApplication::translate("Validation", "Unsupported link type \"%1://\".").arg(written);
                    report([&] { return linkSource(toQString(line), nullptr); }, false, {parserWarning(message)});
                }
                return;
            }
            const auto str = toQString(line);
            if (sink.offerAddresses && depth > 0) {
                if (const auto address = webAddress(str)) {
                    reportDocument(linkSource(str, nullptr),
                                   {parserWarning(QCoreApplication::translate("Validation", "This looks like a subscription address, so it was not added as a profile."))},
                                   {*address});
                    return;
                }
            }
            ProfilePtr ent;
            if (line.starts_with("vless://") && Configs::useXrayVless(str)) {
                ent = Configs::ProfilesRepo::NewProfile("xrayvless");
            } else if (line.starts_with("dnst://") && Configs::DnstLinkTransport(str) == QLatin1String("masterdns")) {
                ent = Configs::ProfilesRepo::NewProfile("masterdns");
            } else if (line.starts_with("masque://") && Configs::MasqueLinkIsGeneric(str)) {
                ent = Configs::ProfilesRepo::NewProfile("masque-client");
            } else if (line.starts_with("ss://") && Configs::IsOutlineShadowsocksLink(str)) {
                ent = Configs::ProfilesRepo::NewProfile("outline");
            } else {
                ent = Configs::ProfilesRepo::NewProfile(protocol->Id());
            }
            // Go splits the user-info at the last '@' and refuses a port QUrl would wrap; the DNS tunnel links are parsed by hand.
            const auto parseText = protocol->has(Configs::Protocols::DnsTunnel) ? str : Configs::StrictLinkAuthority(Configs::EscapeUserInfoAts(str));
            Validation::Issues issues;
            const bool parsed = scoped([&] { return ent->outbound->ParseFromLink(parseText); }, issues);

            if (parsed && protocol->id == "wireguard") setNameIfEmpty(*ent, {overrideName});

            // A refused TrustTunnel deep link may still name its subscription, which the report offers to add.
            QList<LinkedSubscription> linked;
            if (!parsed && protocol->id == "trusttunnel") {
                if (const auto url = Configs::trusttunnel::DeepLinkSubscription(str); !url.isEmpty()) {
                    linked << LinkedSubscription{ent->outbound->name.trimmed(), url};
                }
            }
            accept(ent, parsed, std::move(issues), [&] { return linkSource(str, ent->outbound.get()); }, std::move(linked));
        }

        void Parser::jsonLink(const QString &str, bool throneAdd) {
            QString type;
            QString name;
            const auto source = [&] {
                QString label = throneAdd ? QStringLiteral("throne://add/") : QStringLiteral("json://");
                label += type;
                if (const auto shown = parserElide(name); !shown.isEmpty()) label += QStringLiteral(" #") + shown;
                return label;
            };
            const auto damaged = [&](const QString &message) { report(source, false, {parserError(message)}); };

            const QUrl link(str);
            if (!link.isValid()) {
                damaged(QCoreApplication::translate("Validation", "The link is damaged: it is not a valid URL."));
                return;
            }
            auto dataBytes = throneAdd ? DecodeB64IfValid(link.path().mid(1))
                                       : DecodeB64IfValid(link.fragment(QUrl::FullyDecoded).toUtf8(), QByteArray::Base64UrlEncoding);
            // ExportJsonLink emits the url-safe alphabet, which the standard decoder rejects whenever '-' or '_' occurs.
            if (dataBytes.isEmpty() && throneAdd) dataBytes = DecodeB64IfValid(link.path().mid(1), QByteArray::Base64UrlEncoding);
            if (dataBytes.isEmpty()) {
                damaged(QCoreApplication::translate("Validation", "The link is damaged: its payload is not valid base64."));
                return;
            }
            const auto data = QJsonDocument::fromJson(dataBytes).object();
            if (data.isEmpty()) {
                damaged(QCoreApplication::translate("Validation", "The link is damaged: its payload is not a JSON object."));
                return;
            }
            name = data["tag"].toString();
            ProfilePtr ent;
            if (isXrayOutbound(data)) {
                type = "xray" + data["protocol"].toString();
                ent = Configs::ProfilesRepo::NewProfile(type);
            } else {
                type = data["type"].toString();
                if (const auto refusal = Configs::RefusedForeignType(type); !refusal.isEmpty()) {
                    damaged(refusal);
                    return;
                }
                ent = Configs::ProfilesRepo::NewProfile(Configs::Protocols::Canonical(type));
            }
            if (ent->outbound->invalid) {
                damaged(type.isEmpty() ? QCoreApplication::translate("Validation", "Missing \"type\".")
                                       : QCoreApplication::translate("Validation", "Unsupported profile type \"%1\".").arg(type));
                return;
            }
            // xrayVless::ParseFromJson reads flat settings: a vnext outbound is flattened first, silently as on Android.
            Validation::Issues flattenNotes;
            const auto flattened = normalizeXrayVlessForParse(data, flattenNotes);
            Validation::Issues issues;
            for (const auto &hop : Configs::XrayDialerProxyTags(data)) issues << parserWarning(missingHopMessage(hop), QStringLiteral("dialerProxy"));
            const bool parsed = scoped([&] { return ent->outbound->ParseFromJson(flattened.isEmpty() ? data : flattened); }, issues);
            accept(ent, parsed, std::move(issues), source);
        }

        void Parser::vpnLink(const QString &str, int depth) {
            auto raw = str.mid(6);
            QString fragmentName;
            if (const auto frag = raw.indexOf('#'); frag != -1) {
                fragmentName = QUrl::fromPercentEncoding(raw.mid(frag + 1).toUtf8()).trimmed();
                raw = raw.left(frag);
            }
            const auto source = [&] { return namedFileSource(QStringLiteral("vpn://"), fragmentName); };
            raw = QUrl::fromPercentEncoding(raw.toUtf8());
            auto dataBytes = DecodeB64IfValid(raw);
            if (dataBytes.isEmpty()) dataBytes = DecodeB64IfValid(raw, QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
            if (dataBytes.isEmpty()) {
                report(source, false, {parserError(QCoreApplication::translate("Validation", "The vpn:// link could not be decoded."))});
                return;
            }
            if (const auto uncompressed = uncompressVpnPayload(dataBytes); !uncompressed.isEmpty()) dataBytes = uncompressed;

            const auto payload = scan::trim(scan::view(dataBytes));
            QJsonObject root;
            // A JSON payload is the export itself, so a broken one reports why instead of being read as a config.
            if (!payload.empty() && payload.front() == '{') {
                QJsonParseError error{};
                const auto doc = QJsonDocument::fromJson(QByteArray::fromRawData(payload.data(), static_cast<qsizetype>(payload.size())), &error);
                if (error.error != QJsonParseError::NoError) {
                    report(source, false, {parserError(jsonSyntaxMessage(payload, error))});
                    return;
                }
                root = doc.object();
            }
            const int before = produced;
            const int reportedBefore = reported;
            if (root.contains("containers")) {
                QString jsonName = root["description"].toString().trimmed();
                if (jsonName.isEmpty()) jsonName = root["name"].toString().trimmed();
                const QString targetName = !fragmentName.isEmpty() ? fragmentName : jsonName;

                struct ConfigEntry {
                    QByteArray bytes;
                    QString containerType;
                    bool isWireGuard;
                };
                QList<ConfigEntry> entries;
                int wgCount = 0;

                for (const auto &cVal : root["containers"].toArray()) {
                    if (!cVal.isObject()) continue;
                    const auto cObj = cVal.toObject();
                    const QString containerType = cObj["container"].toString().trimmed();

                    for (const auto &key : cObj.keys()) {
                        if (!cObj[key].isObject()) continue;
                        const auto protoObj = cObj[key].toObject();
                        QString conf;
                        QJsonObject settings;
                        if (protoObj["last_config"].isString()) {
                            const auto lc = protoObj["last_config"].toString();
                            settings = QJsonDocument::fromJson(lc.toUtf8()).object();
                            conf = settings.contains("config") ? settings["config"].toString() : lc;
                        } else if (protoObj["last_config"].isObject()) {
                            settings = protoObj["last_config"].toObject();
                            conf = settings["config"].toString();
                        }
                        if (conf.isEmpty()) continue;

                        auto bytes = conf.toUtf8();
                        const bool isWg = hasWireGuardSections(scan::view(bytes));
                        if (isWg) bytes = withLastConfigMtu(conf, settings["mtu"]).toUtf8();
                        wgCount += isWg;
                        entries.push_back(ConfigEntry{std::move(bytes), containerType, isWg});
                    }
                }

                for (const auto &e : entries) {
                    // Several WireGuard confs in one export would share a single name, so tag each with its container type.
                    QString name = targetName;
                    if (e.isWireGuard && wgCount > 1 && !name.isEmpty() && !e.containerType.isEmpty()) {
                        name += " (" + e.containerType + ")";
                    }
                    document(scan::view(e.bytes), false, true, depth + 1, name);
                }
            } else {
                document(scan::view(dataBytes), false, true, depth + 1, fragmentName);
            }
            // Inner items that failed already said why.
            if (produced == before && reported == reportedBefore) {
                report(source, false, {parserError(QCoreApplication::translate("Validation", "No importable profile was found in the vpn:// link."))});
            }
        }
    }

    void ParseDocument(QByteArray body, const ParseSink &sink, const QString &fileName) {
        scan::unwrapDocument(body);
        if (body.isEmpty()) return;

        Parser parser(sink, fileName);
        parser.document(scan::view(body), false, true, 0);
        parser.finish();
    }

    QString ShippedRoutingLink(QByteArray body) {
        scan::unwrapDocument(body);
        QString found;
        const auto search = [&found](std::string_view line) {
            line = scan::trim(line);
            if (isRoutingLink(line)) found = toQString(line);
            return found.isEmpty();
        };
        scan::forEachLine(scan::view(body), [&](std::string_view line) {
            // One of several base64 blobs.
            if (const auto blob = scan::decodeBlob(scan::trim(line)); !blob.isEmpty()) scan::forEachLine(scan::view(blob), search);
            return search(line);
        });
        return found;
    }

    namespace {
        QString wrappedHttpUrl(const QString &candidate) {
            const auto text = candidate.trimmed();
            const QUrl url(text);
            const auto scheme = url.scheme().toLower();
            if (!url.isValid() || url.host().isEmpty() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) return {};
            return text;
        }

        // The url parameter: percent-encoded up to the next '&', or raw to the end of the query (Remnawave appends it last)
        // unless an '&' comes before the raw URL's own '?' (Marzban pages append &name= after it).
        QString wrappedQueryUrl(const QString &query, QString &name) {
            qsizetype start = query.startsWith(QLatin1String("url="), Qt::CaseInsensitive) ? 0 : -1;
            if (start < 0) {
                if (const auto found = query.indexOf(QLatin1String("&url="), 0, Qt::CaseInsensitive); found >= 0) start = found + 1;
            }
            if (start < 0) return {};
            const auto readName = [&name](const QString &params) {
                for (const auto &param : params.split('&')) {
                    if (name.isEmpty() && param.startsWith(QLatin1String("name="), Qt::CaseInsensitive)) {
                        name = QUrl::fromPercentEncoding(param.mid(5).toUtf8()).trimmed();
                    }
                }
            };
            readName(query.left(start));
            const auto value = query.mid(start + 4);
            if (value.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) || value.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
                const auto cut = value.indexOf('&');
                const auto ownQuery = value.indexOf('?');
                if (cut < 0 || (ownQuery >= 0 && ownQuery < cut)) return value;
                readName(value.mid(cut + 1));
                return value.left(cut);
            }
            const auto amp = value.indexOf('&');
            if (amp >= 0) readName(value.mid(amp + 1));
            return QUrl::fromPercentEncoding(value.left(amp < 0 ? value.size() : amp).toUtf8());
        }
    }

    WrappedSubscription UnwrapSubscriptionLink(const QString &link) {
        WrappedSubscription result;
        const auto text = link.trimmed();
        const auto sep = text.indexOf(QLatin1String("://"));
        if (sep <= 0 || text.contains('\n')) return result;
        const auto scheme = text.left(sep).toLower();
        // A share link of a protocol Throne imports is never a wrapper, whatever its host is called.
        if (const auto utf8 = text.toUtf8(); Configs::Protocols::ForLink(std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size()))) != nullptr) {
            return result;
        }
        auto rest = text.mid(sep + 3);
        // The fragment names the subscription (hiddify, sing-box); it is never sent to the server.
        QString fragment;
        if (const auto hash = rest.indexOf('#'); hash >= 0) {
            fragment = QUrl::fromPercentEncoding(rest.mid(hash + 1).toUtf8()).trimmed();
            rest.truncate(hash);
        }
        // ssconf://host/path: a dynamic access key shorthand for https://host/path.
        if (scheme == QLatin1String("ssconf")) {
            result.url = wrappedHttpUrl(QStringLiteral("https://") + rest);
            if (result.url.isEmpty()) {
                result.refusal = QCoreApplication::translate("Validation", "This ssconf:// link carries no http or https subscription URL.");
                return result;
            }
            result.name = fragment;
            return result;
        }

        qsizetype end = 0;
        while (end < rest.size() && rest[end] != '/' && rest[end] != '?') ++end;
        const auto command = rest.left(end).toLower();
        const auto tail = rest.mid(end);

        // happ://crypt/ to crypt5/, v2raytun://crypt/: encrypted with the app's own key.
        static const QRegularExpression cryptRe(QStringLiteral("^crypt\\d*$"));
        QString name;
        QString candidate;
        if (scheme == QLatin1String("throne")) {
            if (command != QLatin1String("addsub")) return result;
            const auto payload = tail.startsWith('/') ? tail.mid(1) : QString();
            // A plain URL, else base64 (which never starts with "http") of the URL with its name as the fragment.
            if (payload.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) {
                candidate = payload;
            } else {
                // As QUrl::path() gave it before: without the link's own query, percent-decoded.
                const auto query = payload.indexOf('?');
                const auto encoded = QUrl::fromPercentEncoding(payload.left(query < 0 ? payload.size() : query).toUtf8());
                auto decoded = QString::fromUtf8(DecodeB64IfValid(encoded));
                if (decoded.isEmpty()) decoded = QString::fromUtf8(DecodeB64IfValid(encoded, QByteArray::Base64UrlEncoding));
                const QUrl inner(decoded.trimmed());
                name = inner.fragment();
                candidate = inner.toString(QUrl::RemoveFragment);
            }
        } else if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
            return result;
        } else if (cryptRe.match(command).hasMatch()) {
            result.refusal = QCoreApplication::translate("Validation", "This %1:// link is encrypted for that app, so Throne cannot read it. Ask your provider for the plain subscription URL.").arg(scheme);
            return result;
        } else if (command == QLatin1String("add") || command == QLatin1String("import")) {
            // happ://add/<url>, streisand://import/<url>, hiddify://import/<url>#name
            if (tail.startsWith('?') || tail.startsWith(QLatin1String("/?"))) candidate = wrappedQueryUrl(tail.mid(tail.indexOf('?') + 1), name);
            else if (tail.startsWith('/')) candidate = tail.mid(1);
        } else if (command == QLatin1String("install-config") || command == QLatin1String("import-remote-profile") || command == QLatin1String("subscription")) {
            if (tail.startsWith('?') || tail.startsWith(QLatin1String("/?"))) candidate = wrappedQueryUrl(tail.mid(tail.indexOf('?') + 1), name);
        } else {
            return result;
        }

        if (candidate.startsWith(QLatin1String("http%3a"), Qt::CaseInsensitive) || candidate.startsWith(QLatin1String("https%3a"), Qt::CaseInsensitive)) {
            candidate = QUrl::fromPercentEncoding(candidate.toUtf8());
        }
        result.url = wrappedHttpUrl(candidate);
        if (result.url.isEmpty()) {
            result.refusal = QCoreApplication::translate("Validation", "This %1:// link carries no http or https subscription URL.").arg(scheme);
            return result;
        }
        result.name = name.isEmpty() ? fragment : name;
        return result;
    }
}
