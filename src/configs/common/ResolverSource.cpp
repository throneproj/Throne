#include "include/configs/common/ResolverSource.h"

#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <limits>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/TLS.h"
#include "include/configs/common/utils.h"
#include "include/database/DatabaseManager.h"
#include "include/database/IpListsRepo.h"
#include "include/global/Utils.hpp"
#include "include/global/Validation.hpp"

namespace Configs {
    struct ResolverSourceList {
        bool missing = true;
        bool truncated = false;
        QString name;
        QList<IpListEntry> entries;
    };

    struct ResolverSourceCache {
        QHash<int, ResolverSourceList> lists;
        QSet<int> logged;
    };

    namespace {
        constexpr qint64 kResolverSourceDnsttRangeHosts = 256;
        constexpr qint64 kResolverSourceMasterDnsRangeHosts = 65536;
        constexpr int kResolverSourceMaxExpanded = 4096;
        // VayDNS runs up to 100 exchange workers per UDP resolver.
        constexpr int kResolverSourceMaxVayDns = 256;
        // Xray's xdns client opens a socket and a reader goroutine per resolver when it starts.
        constexpr int kResolverSourceMaxXdns = 256;
        // The core's cap on domain and resolver pairs, each a connection of its balancer.
        constexpr int kResolverSourceMaxMasterDnsPairs = 65536;
        constexpr int kResolverSourceMaxListEntries = 65536;
        constexpr int kResolverSourceMaxImportLines = 4096;

        thread_local ResolverSourceCache *resolverSourceCache = nullptr;

        struct ResolverSourceLine {
            enum class Kind { Skip, System, Host, Range, Url };
            Kind kind = Kind::Skip;
            QString scheme;
            QString host;
            int port = 0;
            QString path;
            int bits = 0;
            bool v6 = false;
            QString serverName;
            bool insecure = false;
            QString fingerprint;
            QStringList alpn;
            QString error;
        };

        bool resolverSourceDnstt(ResolverFlavor flavor) {
            return flavor == ResolverFlavor::Dnstt || flavor == ResolverFlavor::VayDns;
        }

        QString resolverSourceShapeMessage(ResolverFlavor flavor) {
            switch (flavor) {
                case ResolverFlavor::Dnstt:
                case ResolverFlavor::VayDns:
                    return QCoreApplication::translate("Validation", "Use system, an IP address with an optional port, a range such as 192.0.2.0/24, or a udp://, tcp://, tls:// or https:// address.");
                case ResolverFlavor::MasterDns:
                    return QCoreApplication::translate("Validation", "Use system, an IP address or a range such as 192.0.2.0/24, each with an optional :port.");
                case ResolverFlavor::Xdns:
                    break;
            }
            return QCoreApplication::translate("Validation", "Use an IP address with an optional port, or a udp://, tcp:// or https:// address.");
        }

        QString resolverSourceCanonicalIp(const QString &ip) {
            const QHostAddress address(ip);
            return address.isNull() ? ip : address.toString();
        }

        bool resolverSourceTarget(const QString &text, ResolverSourceLine &line) {
            if (text.contains(u'/')) {
                if (!Validation::Cidr(text).isEmpty()) return false;
                const auto slash = text.lastIndexOf(u'/');
                line.kind = ResolverSourceLine::Kind::Range;
                line.host = resolverSourceCanonicalIp(text.left(slash));
                line.bits = text.mid(slash + 1).toInt();
            } else {
                if (!Validation::Ip(text).isEmpty()) return false;
                line.kind = ResolverSourceLine::Kind::Host;
                line.host = resolverSourceCanonicalIp(text);
            }
            line.v6 = line.host.contains(u':');
            return true;
        }

        bool resolverSourceFingerprint(const QString &fingerprint) {
            // "custom" needs the padding settings of a whole TLS profile.
            return fingerprint != QLatin1String("custom") && Checks::SingBoxFingerprint(fingerprint).isEmpty();
        }

        // The options of a tls:// or https:// dnstt line, named as in share links.
        QString resolverSourceTlsOptions(const QString &query, ResolverSourceLine &line) {
            static const QStringList keys = {QStringLiteral("sni"), QStringLiteral("insecure"), QStringLiteral("fp"), QStringLiteral("alpn")};
            QSet<QString> seen;
            for (const auto &pair : query.split(u'&', Qt::SkipEmptyParts)) {
                const auto eq = pair.indexOf(u'=');
                const auto key = PercentDecodeLenient(eq < 0 ? pair : pair.left(eq)).trimmed().toLower();
                const auto raw = eq < 0 ? QString() : pair.mid(eq + 1);
                const auto value = PercentDecodeLenient(raw).trimmed();
                if (!keys.contains(key)) return QCoreApplication::translate("Validation", "Unknown option \"%1\": use sni, insecure, fp or alpn.").arg(key);
                if (seen.contains(key)) return QCoreApplication::translate("Validation", "The option \"%1\" appears more than once.").arg(key);
                seen.insert(key);
                if (key == QLatin1String("sni")) {
                    if (const auto message = Validation::Host(value, Validation::Empty::Allowed); !message.isEmpty()) return message;
                    line.serverName = toAceHost(value);
                    if (line.serverName.startsWith(u'[')) line.serverName = line.serverName.mid(1, line.serverName.size() - 2);
                } else if (key == QLatin1String("insecure")) {
                    const auto flag = value.toLower();
                    if (flag == QLatin1String("1") || flag == QLatin1String("true")) line.insecure = true;
                    else if (!flag.isEmpty() && flag != QLatin1String("0") && flag != QLatin1String("false")) return QCoreApplication::translate("Validation", "Use true or false.");
                } else if (key == QLatin1String("fp")) {
                    if (!resolverSourceFingerprint(value.toLower())) {
                        return QCoreApplication::translate("Validation", "Unknown fingerprint \"%1\". Use chrome, firefox, safari, ios, android, edge, 360, qq, random, randomized or unsafe.").arg(value);
                    }
                    line.fingerprint = value.toLower();
                } else {
                    // Split before decoding, so an escaped comma stays inside its protocol.
                    for (const auto &item : raw.split(u',')) {
                        if (const auto protocol = PercentDecodeLenient(item).trimmed(); !protocol.isEmpty()) line.alpn << protocol;
                    }
                }
            }
            return {};
        }

        ResolverSourceLine resolverSourceParseUrl(const QString &text, ResolverFlavor flavor) {
            ResolverSourceLine line;
            const auto invalid = [&line, flavor] {
                line.error = resolverSourceShapeMessage(flavor);
                return line;
            };
            const auto sep = text.indexOf(QLatin1String("://"));
            const auto scheme = text.left(sep).toLower();
            static const QStringList schemes = {QStringLiteral("udp"), QStringLiteral("tcp"), QStringLiteral("tls"), QStringLiteral("https")};
            if (!schemes.contains(scheme) || (flavor == ResolverFlavor::Xdns && scheme == QLatin1String("tls"))) return invalid();
            auto authority = text.mid(sep + 3);
            QString options;
            const auto mark = resolverSourceDnstt(flavor) ? authority.indexOf(u'?') : -1;
            if (mark >= 0) {
                options = authority.mid(mark + 1);
                authority = authority.left(mark);
            }
            QString path;
            if (const auto slash = authority.indexOf(u'/'); slash >= 0) {
                path = authority.mid(slash);
                authority = authority.left(slash);
            }
            const auto bad = [](QChar c) { return c.isSpace() || c == u'?' || c == u'#' || c == u'@'; };
            if (authority.isEmpty() || std::any_of(authority.begin(), authority.end(), bad) || std::any_of(path.begin(), path.end(), bad) ||
                std::any_of(options.begin(), options.end(), bad))
                return invalid();
            if (!path.isEmpty() && path != QLatin1String("/") && scheme != QLatin1String("https")) {
                line.error = QCoreApplication::translate("Validation", "Only https:// addresses take a path.");
                return line;
            }
            QString host = authority;
            QString port;
            if (authority.startsWith(u'[')) {
                const auto close = authority.indexOf(u']');
                if (close < 0) return invalid();
                host = authority.mid(1, close - 1);
                const auto after = authority.mid(close + 1);
                if (!after.isEmpty()) {
                    if (!after.startsWith(u':')) return invalid();
                    port = after.mid(1);
                }
                if (!Validation::Ip(host, Validation::Family::V6).isEmpty()) return invalid();
            } else if (const auto colon = authority.lastIndexOf(u':'); colon >= 0) {
                if (authority.indexOf(u':') != colon) return invalid();
                host = authority.left(colon);
                port = authority.mid(colon + 1);
            }
            if (const auto message = Validation::Host(host); !message.isEmpty()) {
                line.error = message;
                return line;
            }
            if (!port.isNull()) {
                if (port.isEmpty()) return invalid();
                if (const auto message = Validation::Port(port); !message.isEmpty()) {
                    line.error = message;
                    return line;
                }
                line.port = port.toInt();
            }
            line.kind = ResolverSourceLine::Kind::Url;
            line.scheme = scheme;
            line.host = Validation::Ip(host).isEmpty() ? resolverSourceCanonicalIp(host) : toAceHost(host);
            line.v6 = host.contains(u':');
            line.path = path == QLatin1String("/") ? QString() : path;
            if (mark >= 0) {
                if (scheme != QLatin1String("tls") && scheme != QLatin1String("https"))
                    line.error = QCoreApplication::translate("Validation", "Only tls:// and https:// addresses take options.");
                else
                    line.error = resolverSourceTlsOptions(options, line);
            }
            return line;
        }

        // MasterDnsVPN config/client_resolvers.go parseResolverEntry: the bare form first, then host and port split at "]:" or the last ':'.
        ResolverSourceLine resolverSourceParse(const QString &raw, ResolverFlavor flavor) {
            ResolverSourceLine line;
            const auto text = raw.trimmed();
            if (text.isEmpty() || text.startsWith(u'#')) return line;
            if (text.compare(QLatin1String("system"), Qt::CaseInsensitive) == 0) {
                line.kind = ResolverSourceLine::Kind::System;
                return line;
            }
            if (text.contains(QLatin1String("://"))) {
                if (resolverSourceDnstt(flavor)) return resolverSourceParseUrl(text, flavor);
                line.error = resolverSourceShapeMessage(flavor);
                return line;
            }
            if (resolverSourceTarget(text, line)) return line;
            QString hostPart;
            QString portPart;
            if (text.startsWith(u'[')) {
                if (const auto close = text.indexOf(u']'); close > 0 && text.mid(close + 1, 1) == QLatin1String(":")) {
                    hostPart = text.mid(1, close - 1).trimmed();
                    portPart = text.mid(close + 2).trimmed();
                }
            } else if (const auto colon = text.lastIndexOf(u':'); colon > 0) {
                hostPart = text.left(colon).trimmed();
                portPart = text.mid(colon + 1).trimmed();
            }
            ResolverSourceLine target;
            if (hostPart.isEmpty() || portPart.isEmpty() || !resolverSourceTarget(hostPart, target)) {
                line = {};
                line.error = resolverSourceShapeMessage(flavor);
                return line;
            }
            if (const auto message = Validation::Port(portPart); !message.isEmpty()) {
                line = {};
                line.error = message;
                return line;
            }
            target.port = portPart.toInt();
            return target;
        }

        // Xray's xdns mask reads an address without a scheme as udp://, and Go's URL parser splits a bare IPv6 at its last colon.
        ResolverSourceLine resolverSourceParseXdns(const QString &raw) {
            ResolverSourceLine line;
            const auto text = raw.trimmed();
            if (text.isEmpty() || text.startsWith(u'#')) return line;
            if (text.contains(QLatin1String("://"))) return resolverSourceParseUrl(text, ResolverFlavor::Xdns);
            if (text.compare(QLatin1String("system"), Qt::CaseInsensitive) == 0) {
                line.error = QCoreApplication::translate("Validation", "XDNS has no system resolver: enter the address of a DNS resolver.");
                return line;
            }
            if (const auto slash = text.indexOf(u'/'); slash >= 0) {
                auto head = text.left(slash);
                head.remove(u'[');
                line.error = Validation::Ip(head).isEmpty()
                                 ? QCoreApplication::translate("Validation", "Enter single addresses here; a range works only from an IP list.")
                                 : resolverSourceShapeMessage(ResolverFlavor::Xdns);
                return line;
            }
            if (Validation::Ip(text, Validation::Family::V6).isEmpty()) {
                line.error = QCoreApplication::translate("Validation", "Put an IPv6 address in brackets, for example [2001:db8::1]:53.");
                return line;
            }
            line = resolverSourceParseUrl(QStringLiteral("udp://") + text, ResolverFlavor::Xdns);
            if (line.error.isEmpty() && !Validation::Ip(line.host).isEmpty()) {
                line = {};
                line.error = resolverSourceShapeMessage(ResolverFlavor::Xdns);
            }
            return line;
        }

        // Usable addresses as MasterDnsVPN counts them: an IPv4 range below /31 loses its network and broadcast addresses, IPv6 below /127 the first.
        qint64 resolverSourceRangeHosts(const ResolverSourceLine &line) {
            const int hostBits = (line.v6 ? 128 : 32) - line.bits;
            if (hostBits > 40) return std::numeric_limits<qint64>::max();
            const qint64 total = qint64(1) << hostBits;
            if (!line.v6) return line.bits < 31 ? total - 2 : total;
            return line.bits < 127 ? total - 1 : total;
        }

        // A MasterDNS line's addresses as the core walks them. IPv4 sits in the IPv4-mapped space, as the core unmaps it.
        struct ResolverSourceSpan {
            quint64 high = 0;
            quint64 first = 0;
            quint64 last = 0;
        };

        bool resolverSourceSpan(const ResolverSourceLine &line, ResolverSourceSpan &span) {
            const QHostAddress address(line.host);
            if (address.isNull()) return false;
            const int hostBits = line.kind == ResolverSourceLine::Kind::Range ? (line.v6 ? 128 : 32) - line.bits : 0;
            if (hostBits < 0 || hostBits > 16) return false;
            bool v4 = address.protocol() == QAbstractSocket::IPv4Protocol;
            if (v4) {
                span.first = quint64(0xFFFF) << 32 | address.toIPv4Address();
            } else {
                const auto bytes = address.toIPv6Address();
                for (int i = 0; i < 8; ++i) span.high = span.high << 8 | bytes[i];
                for (int i = 8; i < 16; ++i) span.first = span.first << 8 | bytes[i];
                v4 = span.high == 0 && span.first >> 32 == 0xFFFF;
            }
            const quint64 hostMask = (quint64(1) << hostBits) - 1;
            span.first &= ~hostMask;
            span.last = span.first | hostMask;
            if (hostBits > 1) {
                ++span.first;
                if (v4) --span.last;
            }
            return true;
        }

        // The core keeps the first resolvers by IP, whatever their port, so overlaps count once.
        qint64 resolverSourceDistinct(QList<ResolverSourceSpan> spans) {
            std::sort(spans.begin(), spans.end(), [](const ResolverSourceSpan &a, const ResolverSourceSpan &b) {
                return a.high != b.high ? a.high < b.high : a.first < b.first;
            });
            qint64 count = 0;
            for (qsizetype i = 0; i < spans.size();) {
                const auto high = spans[i].high;
                const auto first = spans[i].first;
                auto last = spans[i].last;
                for (++i; i < spans.size() && spans[i].high == high && spans[i].first <= last; ++i) last = std::max(last, spans[i].last);
                count += qint64(last - first) + 1;
            }
            return count;
        }

        QString resolverSourceRangeLimit(const ResolverSourceLine &line, qint64 limit) {
            if (line.kind != ResolverSourceLine::Kind::Range || resolverSourceRangeHosts(line) <= limit) return {};
            const bool small = limit <= kResolverSourceDnsttRangeHosts;
            return QCoreApplication::translate("Validation", "A range may hold at most %1 addresses: use /%2 or longer for IPv4 and /%3 or longer for IPv6.")
                .arg(QString::number(limit), small ? QStringLiteral("24") : QStringLiteral("16"), small ? QStringLiteral("120") : QStringLiteral("112"));
        }

        // Only for ranges within kResolverSourceDnsttRangeHosts, whose host bits all sit in the last byte.
        QStringList resolverSourceRangeAddresses(const ResolverSourceLine &line) {
            const QHostAddress base(line.host);
            const int hostBits = (line.v6 ? 128 : 32) - line.bits;
            if (base.isNull() || hostBits < 0 || hostBits > 8) return {};
            const int count = 1 << hostBits;
            const bool dropFirst = line.v6 ? line.bits < 127 : line.bits < 31;
            const bool dropLast = !line.v6 && line.bits < 31;
            QStringList addresses;
            if (line.v6) {
                auto bytes = base.toIPv6Address();
                const auto network = quint8(bytes[15] & quint8(0xFF << hostBits));
                for (int i = dropFirst ? 1 : 0; i < count; ++i) {
                    bytes[15] = quint8(network | i);
                    addresses << QHostAddress(bytes).toString();
                }
            } else {
                const quint32 network = base.toIPv4Address() & ~quint32(count - 1);
                for (int i = dropFirst ? 1 : 0; i < (dropLast ? count - 1 : count); ++i) addresses << QHostAddress(network + quint32(i)).toString();
            }
            return addresses;
        }

        QString resolverSourceHostPort(const QString &host, bool v6, int port) {
            if (port <= 0) return host;
            return (v6 ? QLatin1Char('[') + host + QLatin1Char(']') : host) + QLatin1Char(':') + QString::number(port);
        }

        QString resolverSourceXdnsAddress(const ResolverSourceLine &line) {
            const auto host = line.host.toLower();
            if (line.scheme != QLatin1String("https")) return line.scheme + QStringLiteral("://") + resolverSourceHostPort(host, line.v6, line.port > 0 ? line.port : 53);
            const auto authority = line.v6 ? QLatin1Char('[') + host + QLatin1Char(']') : host;
            return QStringLiteral("https://") + (line.port > 0 ? authority + QLatin1Char(':') + QString::number(line.port) : authority) + line.path;
        }

        QJsonObject resolverSourceUdp(const QString &host, int port) {
            QJsonObject object{{"type", "udp"}, {"server", host}};
            if (port > 0) object["server_port"] = port;
            return object;
        }

        QJsonObject resolverSourceUrlObject(const ResolverSourceLine &line) {
            QJsonObject object{{"type", line.scheme}, {"server", line.host}};
            if (line.port > 0) object["server_port"] = line.port;
            if (line.scheme == QLatin1String("https") && !line.path.isEmpty()) object["path"] = line.path;
            if (line.scheme == QLatin1String("tls") || line.scheme == QLatin1String("https")) {
                QJsonObject tls{{"enabled", true}};
                if (!line.serverName.isEmpty()) tls["server_name"] = line.serverName;
                else if (!Validation::Ip(line.host).isEmpty()) tls["server_name"] = line.host;
                if (line.insecure) tls["insecure"] = true;
                if (!line.alpn.isEmpty()) tls["alpn"] = QListStr2QJsonArray(line.alpn);
                // uTLS::Build's rule: the line's fingerprint, else the global one, never "unsafe".
                auto fingerprint = line.fingerprint;
                if (fingerprint.isEmpty() && dataManager != nullptr) fingerprint = dataManager->settingsRepo->utlsFingerprint.trimmed();
                if (!fingerprint.isEmpty() && fingerprint != tlsUnsafeFingerprint) {
                    tls["utls"] = QJsonObject{{"enabled", true}, {"fingerprint", fingerprint}};
                }
                object["tls"] = tls;
            }
            return object;
        }

        QString resolverSourceKey(const QJsonObject &object) {
            auto key = QStringLiteral("%1|%2|%3|%4").arg(object.value("type").toString(), object.value("server").toString(),
                                                        QString::number(object.value("server_port").toInt()), object.value("path").toString());
            if (const auto tls = object.value("tls"); tls.isObject()) key += QLatin1Char('|') + QString::fromUtf8(QJsonDocument(tls.toObject()).toJson(QJsonDocument::Compact));
            return key;
        }

        bool resolverSourceJsonSet(const QJsonValue &value) {
            switch (value.type()) {
                case QJsonValue::Bool:
                    return value.toBool();
                case QJsonValue::Double:
                    return value.toDouble() != 0;
                case QJsonValue::String:
                    return !value.toString().trimmed().isEmpty();
                case QJsonValue::Array:
                    return !value.toArray().isEmpty();
                case QJsonValue::Object: {
                    const auto object = value.toObject();
                    return object.contains("enabled") ? object.value("enabled").toBool() : !object.isEmpty();
                }
                default:
                    return false;
            }
        }

        // A sing-box resolver's TLS settings as line options; set ones a line cannot carry go to dropped.
        QString resolverSourceTlsLine(const QJsonObject &tls, const QString &server, QStringList &dropped) {
            QStringList options;
            if (const auto name = toAceHost(tls.value("server_name").toString().trimmed()); !name.isEmpty() && name.compare(server, Qt::CaseInsensitive) != 0) {
                if (Validation::Host(name).isEmpty()) options << QStringLiteral("sni=") + QString::fromLatin1(QUrl::toPercentEncoding(name));
                else dropped << QStringLiteral("server_name");
            }
            if (tls.value("insecure").toBool()) options << QStringLiteral("insecure=1");
            if (const auto utls = tls.value("utls").toObject(); utls.value("enabled").toBool()) {
                // sing-box's own default when uTLS is on without a fingerprint.
                auto fingerprint = utls.value("fingerprint").toString().trimmed().toLower();
                if (fingerprint.isEmpty()) fingerprint = QStringLiteral("chrome");
                if (resolverSourceFingerprint(fingerprint)) options << QStringLiteral("fp=") + fingerprint;
                else dropped << QStringLiteral("utls");
            }
            QStringList protocols;
            const auto alpn = tls.value("alpn");
            for (const auto &item : alpn.isArray() ? alpn.toArray() : QJsonArray{alpn}) {
                if (const auto protocol = item.toString().trimmed(); !protocol.isEmpty()) protocols << QString::fromLatin1(QUrl::toPercentEncoding(protocol, "/"));
            }
            if (!protocols.isEmpty()) options << QStringLiteral("alpn=") + protocols.join(u',');
            static const QStringList kept = {QStringLiteral("enabled"), QStringLiteral("server_name"), QStringLiteral("insecure"), QStringLiteral("utls"),
                                             QStringLiteral("alpn")};
            for (auto it = tls.constBegin(); it != tls.constEnd(); ++it) {
                if (!kept.contains(it.key()) && resolverSourceJsonSet(it.value())) dropped << it.key();
            }
            return options.join(u'&');
        }

        ResolverSourceList resolverSourceReadList(int id) {
            auto *cache = resolverSourceCache;
            if (cache != nullptr) {
                if (const auto it = cache->lists.constFind(id); it != cache->lists.constEnd()) return it.value();
            }
            ResolverSourceList list;
            if (dataManager != nullptr && dataManager->ipListsRepo != nullptr) {
                if (const auto header = dataManager->ipListsRepo->GetIpListHeader(id); header != nullptr && !header->IsHidden()) {
                    list.missing = false;
                    list.name = header->name;
                    list.entries = dataManager->ipListsRepo->GetEntries(id, 0, kResolverSourceMaxListEntries + 1);
                    if (list.entries.size() > kResolverSourceMaxListEntries) {
                        list.truncated = true;
                        list.entries.resize(kResolverSourceMaxListEntries);
                    }
                }
            }
            if (cache != nullptr) cache->lists.insert(id, list);
            return list;
        }

        void resolverSourceLog(int listId, const QString &line) {
            auto *cache = resolverSourceCache;
            if (cache == nullptr || cache->logged.contains(listId)) return;
            cache->logged.insert(listId);
            MW_show_log(line);
        }
    }

    bool ResolverSource::IsEmpty() const {
        return ipListId < 0 && std::all_of(lines.cbegin(), lines.cend(), [](const QString &raw) {
            const auto text = raw.trimmed();
            return text.isEmpty() || text.startsWith(u'#');
        });
    }

    int ResolverLimit(ResolverFlavor flavor, int domains) {
        switch (flavor) {
            case ResolverFlavor::Dnstt:
                return kResolverSourceMaxExpanded;
            case ResolverFlavor::VayDns:
                return kResolverSourceMaxVayDns;
            case ResolverFlavor::MasterDns:
                return std::max(kResolverSourceMaxMasterDnsPairs / std::max(domains, 1), 1);
            case ResolverFlavor::Xdns:
                break;
        }
        return kResolverSourceMaxXdns;
    }

    ResolverBuild BuildResolvers(const ResolverSource &source, ResolverFlavor flavor, const QString &owner, int domains) {
        ResolverBuild out;
        QSet<QString> seen;
        const bool masterDns = flavor == ResolverFlavor::MasterDns;
        // MasterDNS gets its ranges whole and the core keeps the first resolvers, so its build only counts them.
        const int cap = masterDns ? 0 : ResolverLimit(flavor);
        const bool dnstt = resolverSourceDnstt(flavor);
        QList<ResolverSourceSpan> masterDnsSpans;
        const auto full = [&out, cap] { return cap > 0 && out.resolvers.size() >= cap; };
        const auto add = [&out, &seen, &full](const QJsonValue &value, const QString &key) {
            if (seen.contains(key)) return true;
            if (full()) {
                ++out.skipped;
                return false;
            }
            seen.insert(key);
            out.resolvers.append(value);
            return true;
        };
        const auto addMasterDns = [&](const ResolverSourceLine &line) {
            const auto target = line.kind == ResolverSourceLine::Kind::Range ? line.host + QLatin1Char('/') + QString::number(line.bits) : line.host;
            const auto text = resolverSourceHostPort(target, line.v6, line.port);
            if (seen.contains(text)) return;
            add(text, text);
            if (ResolverSourceSpan span; resolverSourceSpan(line, span)) masterDnsSpans << span;
        };

        for (const auto &raw : source.lines) {
            if (flavor == ResolverFlavor::Xdns) {
                const auto line = resolverSourceParseXdns(raw);
                if (!line.error.isEmpty()) {
                    out.error = QObject::tr("%1: the resolver \"%2\" is invalid: %3").arg(owner, raw.trimmed(), line.error);
                    return out;
                }
                if (line.kind == ResolverSourceLine::Kind::Url) {
                    const auto text = resolverSourceXdnsAddress(line);
                    add(text, text);
                }
                continue;
            }
            const auto line = resolverSourceParse(raw, flavor);
            auto error = line.error;
            if (error.isEmpty()) error = resolverSourceRangeLimit(line, dnstt ? kResolverSourceDnsttRangeHosts : kResolverSourceMasterDnsRangeHosts);
            if (!error.isEmpty()) {
                out.error = QObject::tr("%1: the resolver \"%2\" is invalid: %3").arg(owner, raw.trimmed(), error);
                return out;
            }
            switch (line.kind) {
                case ResolverSourceLine::Kind::Skip:
                    break;
                case ResolverSourceLine::Kind::System:
                    if (dnstt) add(QJsonObject{{"type", "system"}}, QStringLiteral("system"));
                    else add(QStringLiteral("system"), QStringLiteral("system"));
                    break;
                case ResolverSourceLine::Kind::Url: {
                    const auto object = resolverSourceUrlObject(line);
                    add(object, resolverSourceKey(object));
                    break;
                }
                case ResolverSourceLine::Kind::Host:
                case ResolverSourceLine::Kind::Range:
                    if (!dnstt) {
                        addMasterDns(line);
                    } else if (line.kind == ResolverSourceLine::Kind::Host) {
                        const auto object = resolverSourceUdp(line.host, line.port);
                        add(object, resolverSourceKey(object));
                    } else if (full()) {
                        out.skipped += resolverSourceRangeHosts(line);
                    } else {
                        for (const auto &address : resolverSourceRangeAddresses(line)) {
                            const auto object = resolverSourceUdp(address, line.port);
                            add(object, resolverSourceKey(object));
                        }
                    }
                    break;
            }
        }

        if (source.ipListId >= 0) {
            const auto list = resolverSourceReadList(source.ipListId);
            qsizetype skipped = 0;
            for (const auto &entry : list.entries) {
                ResolverSourceLine line;
                if (!resolverSourceTarget(entry.cidr.trimmed(), line)) {
                    ++skipped;
                    continue;
                }
                line.port = entry.port > 0 && entry.port <= 65535 ? entry.port : 0;
                if (masterDns) {
                    if (!resolverSourceRangeLimit(line, kResolverSourceMasterDnsRangeHosts).isEmpty()) {
                        ++skipped;
                        continue;
                    }
                    addMasterDns(line);
                    continue;
                }
                if (!resolverSourceRangeLimit(line, kResolverSourceDnsttRangeHosts).isEmpty()) {
                    ++skipped;
                    continue;
                }
                if (line.kind == ResolverSourceLine::Kind::Range && full()) {
                    const auto hosts = resolverSourceRangeHosts(line);
                    out.skipped += hosts;
                    skipped += hosts;
                    continue;
                }
                const auto addresses = line.kind == ResolverSourceLine::Kind::Range ? resolverSourceRangeAddresses(line) : QStringList{line.host};
                for (const auto &address : addresses) {
                    bool kept;
                    if (dnstt) {
                        const auto object = resolverSourceUdp(address, line.port);
                        kept = add(object, resolverSourceKey(object));
                    } else {
                        const auto text = QStringLiteral("udp://") + resolverSourceHostPort(address, line.v6, line.port > 0 ? line.port : 53);
                        kept = add(text, text);
                    }
                    if (!kept) ++skipped;
                }
            }
            if (list.missing) {
                resolverSourceLog(source.ipListId, QStringLiteral("%1: %2").arg(owner, QObject::tr("the resolver IP list no longer exists")));
            } else if (list.entries.isEmpty()) {
                resolverSourceLog(source.ipListId, QStringLiteral("%1: %2").arg(owner, QObject::tr("the resolver IP list \"%1\" is empty").arg(list.name)));
            } else if (list.truncated) {
                resolverSourceLog(source.ipListId, QStringLiteral("%1: %2").arg(owner, QObject::tr("the resolver IP list \"%1\" holds more than %2 entries; the rest were skipped")
                                                                                         .arg(list.name, QString::number(kResolverSourceMaxListEntries))));
            } else if (skipped > 0) {
                resolverSourceLog(source.ipListId, QStringLiteral("%1: %2").arg(owner, QObject::tr("%n entries of the resolver IP list \"%1\" were skipped: ranges too large or past the resolver limit", nullptr, int(skipped))
                                                                                         .arg(list.name)));
            }
        }

        if (masterDns) out.skipped = std::max<qint64>(resolverSourceDistinct(std::move(masterDnsSpans)) - ResolverLimit(flavor, domains), 0);
        if (out.resolvers.isEmpty() && flavor != ResolverFlavor::Xdns) {
            if (dnstt) out.resolvers.append(QJsonObject{{"type", "system"}});
            else out.resolvers.append(QStringLiteral("system"));
        }
        return out;
    }

    QString DnsttResolverObjectLine(const QJsonObject &object, bool *tcpFallback, QString *why) {
        const auto type = object.value("type").toString().trimmed().toLower();
        if (type == QLatin1String("system")) return QStringLiteral("system");
        const auto server = toAceHost(object.value("server").toString().trimmed());
        static const QStringList types = {QStringLiteral("udp"), QStringLiteral("tcp"), QStringLiteral("tls"), QStringLiteral("https")};
        if (!types.contains(type) || server.isEmpty()) {
            if (why != nullptr) *why = QCoreApplication::translate("Validation", "Only system, udp, tcp, tls and https resolvers with a server are supported.");
            return {};
        }
        if (type == QLatin1String("udp") && tcpFallback != nullptr && object.value("tcp_fallback").toBool()) *tcpFallback = true;
        const int port = object.value("server_port").toInt(0);
        const bool v6 = server.contains(u':');
        QString line;
        if (type == QLatin1String("udp") && Validation::Ip(server).isEmpty()) {
            line = resolverSourceHostPort(server, v6, port);
        } else {
            line = type + QStringLiteral("://") + resolverSourceHostPort(v6 ? QLatin1Char('[') + server + QLatin1Char(']') : server, false, port);
            if (const auto path = object.value("path").toString().trimmed(); type == QLatin1String("https") && !path.isEmpty())
                line += path.startsWith(u'/') ? path : QLatin1Char('/') + path;
        }
        if (type == QLatin1String("tls") || type == QLatin1String("https")) {
            QStringList dropped;
            if (const auto options = resolverSourceTlsLine(object.value("tls").toObject(), server, dropped); !options.isEmpty()) line += QLatin1Char('?') + options;
            if (why != nullptr && !dropped.isEmpty())
                *why = QCoreApplication::translate("Validation", "These TLS settings of the resolver are not kept: %1.").arg(dropped.join(QStringLiteral(", ")));
        }
        return line;
    }

    QStringList ImportResolverLines(const QStringList &lines, ResolverFlavor flavor, const QString &field) {
        if (!ParseDiag::Active()) return lines;
        QStringList kept;
        bool truncated = false;
        for (const auto &raw : lines) {
            const auto line = raw.trimmed();
            if (line.isEmpty()) continue;
            if (kept.size() >= kResolverSourceMaxImportLines) {
                truncated = true;
                break;
            }
            QString message;
            if (resolverSourceDnstt(flavor)) message = Checks::DnsttResolverLine(line);
            else if (flavor == ResolverFlavor::MasterDns) message = Checks::MasterDnsResolverLine(line);
            else message = Checks::XdnsResolverLine(line);
            if (AcceptOptional(field, message, line)) kept << line;
        }
        if (truncated) {
            ParseDiag::Warn(field, QCoreApplication::translate("Validation", "Only the first %1 resolvers were kept.").arg(kResolverSourceMaxImportLines));
        }
        return kept;
    }

    ResolverSourceScope::ResolverSourceScope() : previous_(resolverSourceCache) {
        if (previous_ != nullptr) return;
        cache_ = std::make_unique<ResolverSourceCache>();
        resolverSourceCache = cache_.get();
    }

    ResolverSourceScope::~ResolverSourceScope() {
        resolverSourceCache = previous_;
    }

    QString XdnsResolverAddress(const QString &line) {
        const auto parsed = resolverSourceParseXdns(line);
        if (!parsed.error.isEmpty() || parsed.kind != ResolverSourceLine::Kind::Url) return {};
        return resolverSourceXdnsAddress(parsed);
    }

    namespace Checks {
        QString DnsttResolverLine(const QString &line) {
            const auto parsed = resolverSourceParse(line, ResolverFlavor::Dnstt);
            if (!parsed.error.isEmpty()) return parsed.error;
            return resolverSourceRangeLimit(parsed, kResolverSourceDnsttRangeHosts);
        }

        QString MasterDnsResolverLine(const QString &line) {
            const auto parsed = resolverSourceParse(line, ResolverFlavor::MasterDns);
            if (!parsed.error.isEmpty()) return parsed.error;
            return resolverSourceRangeLimit(parsed, kResolverSourceMasterDnsRangeHosts);
        }

        QString XdnsResolverLine(const QString &line) {
            return resolverSourceParseXdns(line).error;
        }
    }
}
