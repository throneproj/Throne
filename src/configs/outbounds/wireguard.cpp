#include "include/configs/outbounds/wireguard.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>

namespace Configs {
    namespace {
        constexpr qint64 kWireguardIntMax = std::numeric_limits<int>::max();
        constexpr qint64 kWireguardUint32Max = std::numeric_limits<quint32>::max();

        // Cloudflare's WARP peer, the same for every account, and the endpoint Throne's registration falls back to.
        constexpr auto kWireguardWarpPeerKey = "bmXOC+F1FxEMF9dyiK2H5/1SUtzH0JuVo51h2wPfgyo=";
        constexpr auto kWireguardWarpEndpoint = "engage.cloudflareclient.com";
        constexpr int kWireguardWarpPort = 2408;

        // S1-S4 must match the server's, so a bad one refuses the profile; Jc, Jmin and Jmax only shape what this side sends.
        int wireguardAmneziaInt(const QString& field, const QString& value, qint64 max, bool mustMatchServer) {
            const auto message = Validation::Int(value, 0, max);
            if (message.isEmpty()) return value.trimmed().toInt();
            if (mustMatchServer) ParseDiag::Error(field, message, value);
            else AcceptOptional(field, message, value);
            return 0;
        }

        void wireguardReport(Validation::Issues& issues, const QString& field, const QString& message,
                             Validation::Severity severity = Validation::Severity::Error, const QString& value = {}) {
            if (!message.isEmpty()) issues << Validation::Issue{severity, field, message, value};
        }

        // Full tunnels also come as halves (0.0.0.0/1 + 128.0.0.0/1) or as "everything but the LAN" lists.
        bool wireguardFullTunnel(const QStringList& allowedIps) {
            double v4 = 0, v6 = 0;
            for (const auto& cidr : allowedIps) {
                const auto [network, prefix] = QHostAddress::parseSubnet(cidr);
                if (prefix < 0) continue;
                (network.protocol() == QAbstractSocket::IPv4Protocol ? v4 : v6) += std::ldexp(1.0, -prefix);
            }
            return v4 >= 0.5 || v6 >= 0.5;
        }

        // Go decodes a JSON string into []uint8 as base64.
        bool wireguardReservedBase64(const QString& text, QList<int>& bytes) {
            if (!Validation::Base64Key(text, 3).isEmpty()) return false;
            bytes.clear();
            for (const auto byte : QByteArray::fromBase64(text.toLatin1())) bytes << uchar(byte);
            return true;
        }

        bool wireguardNumberList(const QString& text) {
            return std::all_of(text.cbegin(), text.cend(), [](QChar c) {
                return (c >= u'0' && c <= u'9') || c == u',' || c == u'-' || c == u';' || c == u'[' || c == u']' || c.isSpace();
            });
        }

        // The core needs all three bytes, so a partial list is dropped rather than kept; WARP generators also write base64.
        void wireguardReadReserved(const QString& field, const QString& raw, QList<int>& bytes) {
            if (const auto message = Checks::WireguardReserved(raw, &bytes);
                !message.isEmpty() && (wireguardNumberList(raw) || !wireguardReservedBase64(raw, bytes))) {
                AcceptOptional(field, message, raw);
            }
        }

        bool wireguardClashHasReserved(const std::optional<clash::WgReserved>& reserved) {
            return reserved && (!reserved->value.empty() || !reserved->text.empty());
        }

        // As in Peer::ParseFromJson, a value that is not exactly three bytes is dropped.
        void wireguardClashReserved(const clash::WgReserved& reserved, QList<int>& bytes) {
            QStringList values;
            for (const auto byte : reserved.value) values << QString::number(byte);
            const QString text = values.isEmpty() ? QString::fromStdString(reserved.text) : values.join(',');
            if (const auto message = Checks::WireguardReserved(text, &bytes); !message.isEmpty()) AcceptOptional("reserved", message, text);
        }

        // GFW-knocker Xray sends no noise for "none" or for a custom header that is not hex.
        bool wireguardNoiseOn(const QString& wnoise) {
            if (wnoise.isEmpty() || wnoise == QLatin1String("none")) return false;
            for (const auto preset : {"quic", "quicv1", "quicinit", "random"}) {
                if (wnoise == QLatin1String(preset)) return true;
            }
            return Validation::Hex(wnoise.left(100), 0, 0, false, Validation::Empty::Required).isEmpty();
        }

        // GFW-knocker Xray's "n" or "lo-hi" in either order, capped as it caps them; anything else is its default.
        std::pair<int, int> wireguardNoiseRange(const std::string& text, qint64 low, qint64 high, qint64 cap) {
            if (const QStringList parts = QString::fromStdString(text).split(u'-'); parts.size() <= 2) {
                const auto from = Validation::ToInt(parts.first());
                const auto to = Validation::ToInt(parts.last());
                if (from && to && *from >= 0 && *to >= 0) low = *from, high = *to;
            }
            return {int(std::min({low, high, cap})), int(std::min(std::max(low, high), cap))};
        }

        void wireguardSplitTunnelWarn(const QString& field, const QStringList& allowedIps) {
            if (allowedIps.isEmpty() || wireguardFullTunnel(allowedIps)) return;
            ParseDiag::Warn(field, QCoreApplication::translate("Validation", "Ignored; Throne sends all traffic of this profile through the tunnel."), allowedIps.join(", "));
        }

        // A number, "n" or "lo-hi", or sing-box-extended's {"from": lo, "to": hi}.
        QString wireguardJsonRange(const QJsonValue& value) {
            if (value.isUndefined() || value.isNull()) return {};
            if (value.isString()) return value.toString().trimmed();
            if (value.isDouble()) return value.toVariant().toString();
            if (value.isObject()) {
                const auto range = value.toObject();
                const auto from = range.value(QLatin1String("from")).toVariant().toString();
                const auto to = range.value(QLatin1String("to")).toVariant().toString();
                return from == to ? from : from + u'-' + to;
            }
            return {};
        }

        // Hiddify's sing-box writes the key as 64 hex digits; the core takes base64.
        QString wireguardHeaderKey(const QString& key) {
            if (key.size() != 64 || !Validation::Hex(key, 64, 64).isEmpty()) return key;
            return QString::fromLatin1(QByteArray::fromHex(key.toLatin1()).toBase64());
        }

        const QRegularExpression& wireguardCounterTag() {
            static const QRegularExpression counter(QStringLiteral("<\\s*c\\s*>"), QRegularExpression::CaseInsensitiveOption);
            return counter;
        }

        // AmneziaWG 1.5's <c> packet counter is unknown to the core; I-packets are decoys the server never reads.
        void wireguardCounterTags(wireguard& bean, const QString& prefix) {
            if (!ParseDiag::Active()) return;
            const QList<QString*> signatures = {&bean.i1, &bean.i2, &bean.i3, &bean.i4, &bean.i5};
            for (qsizetype i = 0; i < signatures.size(); ++i) {
                if (!signatures[i]->contains(wireguardCounterTag())) continue;
                signatures[i]->replace(wireguardCounterTag(), QStringLiteral("<r 4>"));
                ParseDiag::Warn(prefix + QStringLiteral("i%1").arg(i + 1),
                                QCoreApplication::translate("Validation", "The <c> counter tag became <r 4>, four random bytes: the core has no counter, and the server does not check these packets."));
            }
        }

        // GFW-knocker Xray noise datagrams precede each handshake, as AmneziaWG junk packets do; explicit junk settings win.
        void wireguardXrayNoise(wireguard& bean, const QString& wnoise, const std::string& count, const std::string& size, bool explicitJunk) {
            if (!wireguardNoiseOn(wnoise)) return;
            const int packets = wireguardNoiseRange(count, 1, 2, 50).second;
            if (packets <= 0) return;
            if (wnoise == QLatin1String("quicinit")) bean.dialFields->quic_opener = true;
            if (explicitJunk) return;
            std::tie(bean.jmin, bean.jmax) = wireguardNoiseRange(size, 5, 10, 100);
            bean.jc = packets;
            bean.enable_amnezia = true;
        }

        // Hiddify's fake packets: templates in the I1-I5 syntax become I-packets, and a count with sizes becomes junk.
        void wireguardHiddifyNoise(wireguard& bean, const QString& modeField, const QString& packetsField, QString count, QString size,
                                   const QString& mode, const QStringList& packets) {
            // Its random preset is Xray's noise; the other presets mimic a protocol, which junk does not. Any other mode is plain junk.
            static const QStringList mimics = {"quic", "dns", "dns-google", "dns-cloudflare", "dns-www-cloudflare", "quic-mimic", "sip", "stun"};
            const auto preset = mode.trimmed().toLower();
            if (preset == QLatin1String("random") || preset == QLatin1String("xray-random")) {
                if (count.trimmed().isEmpty()) count = QStringLiteral("5");
                if (size.trimmed().isEmpty()) size = QStringLiteral("5-10");
            } else if (mimics.contains(preset)) {
                ParseDiag::Warn(modeField, QCoreApplication::translate("Validation", "This noise mode is not available, so it was ignored."), mode);
            }

            QList<QString*> free;
            for (auto* signature : {&bean.i1, &bean.i2, &bean.i3, &bean.i4, &bean.i5}) {
                if (signature->isEmpty()) free << signature;
            }
            bool overflow = false;
            for (const auto& packet : packets) {
                const auto text = packet.trimmed();
                // A <c> counter is rewritten later; a packet the core cannot build is a decoy the server does without.
                if (text.isEmpty() || !AcceptOptional(packetsField, Checks::AmneziaSignature(QString(text).replace(wireguardCounterTag(), "<r 4>")), text)) continue;
                if (free.isEmpty()) {
                    overflow = true;
                    continue;
                }
                *free.takeFirst() = text;
                bean.enable_amnezia = true;
            }
            if (overflow) {
                ParseDiag::Warn(packetsField, QCoreApplication::translate("Validation", "Throne sends at most five special packets, as I1 to I5; the rest were ignored."));
            }

            // Without both a count and a size, Hiddify sends no junk either.
            const int junk = wireguardNoiseRange(count.toStdString(), 0, 0, 50).second;
            const auto sizes = wireguardNoiseRange(size.toStdString(), 0, 0, 1280);
            if (junk <= 0 || sizes.second <= 0 || bean.jc > 0 || bean.jmin > 0 || bean.jmax > 0) return;
            std::tie(bean.jmin, bean.jmax) = sizes;
            bean.jc = junk;
            bean.enable_amnezia = true;
        }

        // Karing and Shadowrocket links carry the AmneziaWG settings in obfs=amneziawg&obfsParam=: a JSON object, or Shadowrocket's Jc,Jmin,Jmax,S1,S2,H1,H2,H3,H4.
        bool wireguardObfsParam(QUrlQuery& query) {
            QString obfs, paramKey;
            for (const auto& [key, value] : query.queryItems(QUrl::FullyDecoded)) {
                if (key.compare(QLatin1String("obfs"), Qt::CaseInsensitive) == 0) obfs = value.trimmed();
                else if (paramKey.isEmpty() && key.compare(QLatin1String("obfsParam"), Qt::CaseInsensitive) == 0) paramKey = key;
            }
            if (!obfs.isEmpty() && obfs.compare(QLatin1String("amneziawg"), Qt::CaseInsensitive) != 0 && obfs.compare(QLatin1String("none"), Qt::CaseInsensitive) != 0) {
                ParseDiag::Warn("obfs", QCoreApplication::translate("Validation", "Unknown obfuscation, ignored; the server may not accept the connection without it."), obfs);
            }
            if (paramKey.isEmpty()) return true;
            QJsonObject values;
            bool parsed = false;
            for (const auto& text : queryValueDecodings(query, paramKey, false)) {
                const auto document = QJsonDocument::fromJson(text.toUtf8());
                if (!document.isObject()) continue;
                values = document.object();
                parsed = true;
                break;
            }
            if (!parsed) {
                static const QStringList listed = {"jc", "jmin", "jmax", "s1", "s2", "h1", "h2", "h3", "h4"};
                static const QRegularExpression numbers(QStringLiteral("^\\d+(,\\d+){0,8}$"));
                auto list = query.queryItemValue(paramKey, QUrl::FullyDecoded);
                list.remove(u' ');
                if (list.isEmpty()) return true;
                if (!numbers.match(list).hasMatch()) {
                    ParseDiag::Error(paramKey, QCoreApplication::translate("Validation", "Not a JSON object, so the AmneziaWG settings in it cannot be read."));
                    return false;
                }
                // A 0 in the list leaves that setting unset.
                const auto items = list.split(u',');
                for (qsizetype i = 0; i < items.size(); ++i) {
                    if (items[i].count(u'0') != items[i].size() && !query.hasQueryItem(listed[i])) query.addQueryItem(listed[i], items[i]);
                }
                return true;
            }
            for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
                const auto* option = FindAmneziaOption(it.key());
                if (option == nullptr) {
                    ParseDiag::Warn(paramKey + u'.' + it.key(), QCoreApplication::translate("Validation", "Unknown setting, ignored."));
                    continue;
                }
                if (query.hasQueryItem(option->key)) continue;
                const auto value = it.value();
                const QString text = value.isBool() ? QString(value.toBool() ? "true" : "false") : wireguardJsonRange(value);
                query.addQueryItem(option->key, queryText(text));
            }
            return true;
        }

        // warp:// leaves the peer to WARP: its fixed key, and the default endpoint when the host is a word such as auto.
        void wireguardWarpPeer(Peer& peer, const QUrl& url) {
            if (peer.public_key.isEmpty()) peer.public_key = QString::fromLatin1(kWireguardWarpPeerKey);
            if (url.port() < 0) peer.port = kWireguardWarpPort;
            if (QHostAddress().setAddress(peer.address) || peer.address.contains(u'.')) return;
            // Hiddify scans for a working endpoint on these.
            static const QStringList scans = {"auto", "auto4", "auto6", "random"};
            if (scans.contains(peer.address.toLower())) {
                ParseDiag::Warn("server", QCoreApplication::translate("Validation", "The link lets the app pick a WARP endpoint; Throne uses %1:%2. If it does not connect, use Find WARP endpoint in the editor.")
                                              .arg(QString::fromLatin1(kWireguardWarpEndpoint))
                                              .arg(kWireguardWarpPort),
                                peer.address);
            }
            peer.address = QString::fromLatin1(kWireguardWarpEndpoint);
            peer.port = kWireguardWarpPort;
        }
    }

    namespace Checks {
        QString WireguardReserved(const QString& text, QList<int>* bytes) {
            if (bytes != nullptr) bytes->clear();
            QString t = text.trimmed();
            if (t.startsWith(u'[') && t.endsWith(u']')) t = t.mid(1, t.size() - 2).trimmed();
            if (t.isEmpty()) return {};
            static const QRegularExpression separators(QStringLiteral("[\\s,;-]+"));
            QList<int> values;
            for (const auto& part : t.split(separators, Qt::SkipEmptyParts)) {
                const auto value = Validation::ToInt(part);
                if (!value || *value < 0 || *value > 255) {
                    values.clear();
                    break;
                }
                values << int(*value);
            }
            if (values.size() != 3) return QCoreApplication::translate("Validation", "Use three numbers from 0 to 255, for example 12,34,56.");
            if (bytes != nullptr) *bytes = values;
            return {};
        }

        QString WireguardKeepalive(const QString& text) {
            return Validation::IntOrRange(text, 0, kWireguardIntMax);
        }

        QString AmneziaRange(const QString& text) {
            return Validation::IntOrRange(text, 0, kWireguardUint32Max);
        }

        QString AmneziaHeaders(const QStringList& headers) {
            QList<std::pair<qint64, qint64>> ranges;
            for (qsizetype i = 0; i < 4; ++i) {
                const QString text = headers.value(i).trimmed();
                if (text.isEmpty()) {
                    ranges.append({i + 1, i + 1});
                    continue;
                }
                if (!AmneziaRange(text).isEmpty()) return {};
                const qsizetype dash = text.indexOf(u'-');
                const qint64 lo = *Validation::ToInt(dash < 0 ? text : text.left(dash));
                ranges.append({lo, dash < 0 ? lo : *Validation::ToInt(text.mid(dash + 1))});
            }
            for (qsizetype i = 0; i < ranges.size(); ++i) {
                for (qsizetype j = i + 1; j < ranges.size(); ++j) {
                    if (ranges[i].first <= ranges[j].second && ranges[j].first <= ranges[i].second) {
                        return QCoreApplication::translate("Validation", "H%1 and H%2 overlap; each magic header needs its own number or range (unset ones are 1, 2, 3 and 4).")
                            .arg(i + 1)
                            .arg(j + 1);
                    }
                }
            }
            return {};
        }

        QString AmneziaHeaderProtection(const QString& key, const QList<qint64>& paddings) {
            if (key.trimmed().isEmpty()) return {};
            for (qsizetype i = 0; i < paddings.size(); ++i) {
                if (paddings[i] < 12) {
                    return QCoreApplication::translate("Validation", "Header protection needs S1 to S4 of at least 12 each; S%1 is %2.").arg(i + 1).arg(paddings[i]);
                }
            }
            return {};
        }

        QString AmneziaJunkSizes(qint64 jmin, qint64 jmax) {
            if (jmin <= jmax) return {};
            return QCoreApplication::translate("Validation", "Jmin is larger than Jmax, so every junk packet will be Jmin bytes.");
        }

        QString AmneziaSignature(const QString& spec) {
            // A .conf file holds each value on one line, so a line break splits it.
            if (spec.contains(u'\n') || spec.contains(u'\r')) return QCoreApplication::translate("Validation", "Must not contain line breaks.");
            qsizetype pos = 0;
            while (true) {
                const qsizetype start = spec.indexOf(u'<', pos);
                if (start < 0) return {};
                const qsizetype end = spec.indexOf(u'>', start);
                if (end < 0) return QCoreApplication::translate("Validation", "A tag is missing its closing >.");
                const QStringList parts = spec.mid(start + 1, end - start - 1).simplified().split(u' ', Qt::SkipEmptyParts);
                pos = end + 1;
                if (parts.isEmpty()) {
                    return QCoreApplication::translate("Validation", "Empty tag <>. Use <b 0x...>, <r N>, <rc N>, <rd N>, <dz N>, <t>, <d> or <ds>.");
                }
                const QString tag = parts.first();
                const QString argument = parts.value(1);
                if (tag == QLatin1String("b")) {
                    const QString hex = argument.startsWith(QLatin1String("0x")) ? argument.mid(2) : argument;
                    if (hex.isEmpty() || !Validation::Hex(hex, 0, 0).isEmpty()) {
                        return QCoreApplication::translate("Validation", "<b> needs an even number of hex digits, for example <b 0x1a2b>.");
                    }
                } else if (tag == QLatin1String("r") || tag == QLatin1String("rc") || tag == QLatin1String("rd") || tag == QLatin1String("dz")) {
                    const auto length = Validation::ToInt(argument.startsWith(u'+') ? argument.mid(1) : argument);
                    if (!length || *length < 0) {
                        return QCoreApplication::translate("Validation", "<%1> needs a whole number of bytes, for example <%1 16>.").arg(tag);
                    }
                } else if (tag != QLatin1String("t") && tag != QLatin1String("d") && tag != QLatin1String("ds")) {
                    return QCoreApplication::translate("Validation", "Unknown tag <%1>. Use <b 0x...>, <r N>, <rc N>, <rd N>, <dz N>, <t>, <d> or <ds>.").arg(tag);
                }
            }
        }
    }

    // The core and mihomo use 1408 when the MTU is left out.
    static int wireguardMtu(int mtu) {
        return mtu > 0 ? mtu : 1408;
    }

    // QUrlQuery defaults to PrettyDecoded, which keeps %2F/%2B/%2C encoded and corrupts base64 keys and CIDRs.
    static QString QueryValue(const QUrlQuery& query, const QString& key) {
        return query.queryItemValue(key, QUrl::FullyDecoded);
    }

    const QList<AmneziaOption>& AmneziaOptions() {
        using Option = AmneziaOption;
        static const QList<Option> options = {
            {"jc", Option::Integer, &wireguard::jc, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Junk Packet Count (Jc)"), kWireguardIntMax},
            {"jmin", Option::Integer, &wireguard::jmin, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Junk Packet Min Size (Jmin)"), kWireguardIntMax},
            {"jmax", Option::Integer, &wireguard::jmax, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Junk Packet Max Size (Jmax)"), kWireguardIntMax},
            {"s1", Option::Integer, &wireguard::s1, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Init Packet Junk Size (S1)"), Checks::kAmneziaPaddingMax[0], true},
            {"s2", Option::Integer, &wireguard::s2, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Response Packet Junk Size (S2)"), Checks::kAmneziaPaddingMax[1], true},
            {"s3", Option::Integer, &wireguard::s3, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Cookie Reply Packet Junk Size (S3)"), Checks::kAmneziaPaddingMax[2], true},
            {"s4", Option::Integer, &wireguard::s4, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Transport Packet Junk Size (S4)"), Checks::kAmneziaPaddingMax[3], true},
            {"h1", Option::Range, &wireguard::h1, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Init Packet Magic Header (H1)")},
            {"h2", Option::Range, &wireguard::h2, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Response Packet Magic Header (H2)")},
            {"h3", Option::Range, &wireguard::h3, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Cookie Reply Packet Magic Header (H3)")},
            {"h4", Option::Range, &wireguard::h4, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Transport Packet Magic Header (H4)")},
            {"i1", Option::Signature, &wireguard::i1, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Signature Packet (I1)")},
            {"i2", Option::Signature, &wireguard::i2, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Signature Packet (I2)")},
            {"i3", Option::Signature, &wireguard::i3, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Signature Packet (I3)")},
            {"i4", Option::Signature, &wireguard::i4, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Signature Packet (I4)")},
            {"i5", Option::Signature, &wireguard::i5, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Signature Packet (I5)")},
            {"header_protection_key", Option::Key, &wireguard::header_protection_key, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Header Protection Key")},
            {"content_padding_addition", Option::Range, &wireguard::content_padding_addition, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Content Padding Addition")},
            {"rekey_after_time", Option::Range, &wireguard::rekey_after_time, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Rekey After Time")},
            {"rekey_timeout", Option::Range, &wireguard::rekey_timeout, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Rekey Timeout")},
            {"reject_after_time", Option::Range, &wireguard::reject_after_time, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Reject After Time")},
            {"keepalive_timeout", Option::Range, &wireguard::keepalive_timeout, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Keepalive Timeout")},
            {"max_handshake_attempts", Option::Range, &wireguard::max_handshake_attempts, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Max Handshake Attempts")},
            {"random_trailers", Option::Flag, &wireguard::random_trailers, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Random trailers")},
            {"disable_cookies", Option::Flag, &wireguard::disable_cookies, QT_TRANSLATE_NOOP("EditWireguardAmnezia", "Disable cookies")},
        };
        return options;
    }

    const AmneziaOption* FindAmneziaOption(const QString& name) {
        const auto folded = name.toLower().remove(u'_').remove(u'-');
        for (const auto& option : AmneziaOptions()) {
            if (QString(option.key).remove(u'_') == folded) return &option;
        }
        return nullptr;
    }

    QString AmneziaOption::check(const QString& value) const {
        if (kind == Integer) return Validation::Int(value, 0, max);
        if (kind == Range) return Checks::AmneziaRange(value);
        if (kind == Signature) return Checks::AmneziaSignature(value);
        return kind == Key ? Validation::Base64Key(value, 32, false, true, Validation::Empty::Allowed) : QString();
    }

    QString AmneziaOption::confKey() const {
        QString res;
        for (const auto& word : key.split(u'_')) res += word.left(1).toUpper() + word.mid(1);
        return res;
    }

    // value comes from a link, a .conf line or a Clash node.
    static void SetAmneziaOption(wireguard& bean, const AmneziaOption& option, const QString& field, const QString& value) {
        bean.enable_amnezia = true;
        if (auto* number = option.field<int>(bean)) *number = wireguardAmneziaInt(field, value, option.max, option.matchesServer);
        else if (auto* flag = option.field<bool>(bean)) *flag = IsLinkFlagOn(value);
        else *option.field<QString>(bean) = option.kind == AmneziaOption::Key ? wireguardHeaderKey(value) : value;
    }

    bool Peer::ParseFromLink(const QString& link) {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        address = url.host(QUrl::FullyEncoded);
        port = url.port(51820);
        // Hiddify writes peer_pk; its parser also reads peerpk, peerpublickey, pub and peerpub. Karing and Shadowrocket write publicKey.
        for (const auto key : {"public_key", "publickey", "publicKey", "peer_public_key", "peer_pk", "peerpk", "peerpublickey", "pub", "peerpub"}) {
            if (!query.hasQueryItem(key)) continue;
            public_key = QueryValue(query, key).trimmed();
            break;
        }
        for (const auto key : {"pre_shared_key", "preshared_key", "presharedkey", "presharedKey", "psk"}) {
            if (!query.hasQueryItem(key)) continue;
            pre_shared_key = QueryValue(query, key).trimmed();
            break;
        }

        if (query.hasQueryItem("reserved")) wireguardReadReserved("reserved", QueryValue(query, "reserved"), reserved);
        for (const auto key : {"persistent_keepalive_interval", "persistent_keepalive", "keepalive"}) {
            if (!query.hasQueryItem(key)) continue;
            const auto value = QueryValue(query, key).trimmed();
            if (KeepOnImport(key, value, Checks::WireguardKeepalive)) persistent_keepalive = value;
            break;
        }

        return true;
    }

    bool Peer::ParseFromJson(const QJsonObject& object) {
        if (object.isEmpty()) return false;
        if (object.contains("address")) address = toAceHost(object["address"].toString());
        if (object.contains("port")) port = object["port"].toInt();
        if (object.contains("public_key")) public_key = object["public_key"].toString().trimmed();
        if (object.contains("pre_shared_key")) pre_shared_key = object["pre_shared_key"].toString().trimmed();
        // Hiddify's awg endpoint spells it this way.
        else if (object.contains("preshared_key")) pre_shared_key = object["preshared_key"].toString().trimmed();
        if (object.contains("reserved")) {
            const auto value = object["reserved"];
            QString text;
            if (value.isString()) {
                text = value.toString();
                wireguardReservedBase64(text, reserved);
            } else {
                reserved = QJsonArray2QListInt(value.toArray());
            }
            if (ParseDiag::Active() && (!reserved.isEmpty() || !text.isEmpty())) {
                QStringList bytes;
                for (const auto byte : reserved) bytes << QString::number(byte);
                if (bytes.isEmpty()) bytes << text;
                if (const auto message = Checks::WireguardReserved(bytes.join(','), &reserved); !message.isEmpty()) {
                    AcceptOptional("reserved", message, bytes.join(','));
                }
            }
        }
        if (object.contains("persistent_keepalive_interval")) {
            auto value = object["persistent_keepalive_interval"];
            const auto text = value.isString() ? value.toString() : Int2String(value.toInt());
            if (KeepOnImport("persistent_keepalive_interval", text, Checks::WireguardKeepalive)) persistent_keepalive = text;
        }
        return true;
    }

    QString Peer::ExportToLink() {
        QUrlQuery query;
        if (!public_key.isEmpty()) query.addQueryItem("public_key", queryText(public_key));
        if (!pre_shared_key.isEmpty()) query.addQueryItem("pre_shared_key", queryText(pre_shared_key));
        if (!reserved.isEmpty()) {
            QStringList reservedStr;
            for (auto val : reserved) {
                reservedStr.append(QString::number(val));
            }
            query.addQueryItem("reserved", reservedStr.join("-"));
        }
        if (!persistent_keepalive.isEmpty()) query.addQueryItem("persistent_keepalive_interval", queryText(persistent_keepalive));
        return query.toString();
    }

    QJsonObject Peer::ExportToJson() {
        QJsonObject object;
        if (!address.isEmpty()) object["address"] = address;
        if (port > 0) object["port"] = port;
        if (!public_key.isEmpty()) object["public_key"] = public_key;
        if (!pre_shared_key.isEmpty()) object["pre_shared_key"] = pre_shared_key;
        if (!reserved.isEmpty()) object["reserved"] = QListInt2QJsonArray(reserved);
        WriteKeepalive(object);
        return object;
    }

    BuildResult Peer::Build() {
        return {ExportToJson(), ""};
    }

    // A range must be a string and a plain interval a number; anything else makes the core refuse to start.
    void Peer::WriteKeepalive(QJsonObject& object) const {
        if (persistent_keepalive.isEmpty()) return;
        bool numeric = false;
        int seconds = persistent_keepalive.toInt(&numeric);
        if (numeric) {
            if (seconds > 0) object["persistent_keepalive_interval"] = seconds;
            return;
        }
        static const QRegularExpression rangeRe("^\\d+-\\d+$");
        if (rangeRe.match(persistent_keepalive).hasMatch()) {
            object["persistent_keepalive_interval"] = persistent_keepalive;
        }
    }

    bool wireguard::ParseFromLink(const QString& link) {
        // wg(8) matches section names case-insensitively.
        if (link.contains("[Interface]", Qt::CaseInsensitive) && link.contains("[Peer]", Qt::CaseInsensitive)) {
            struct IniPeer {
                std::shared_ptr<Peer> peer = std::make_shared<Peer>();
                QStringList allowedIps;
            };
            QList<IniPeer> peers;
            int peerSections = 0;
            // Peer keys written before the first [Peer] belong to it.
            const auto current = [&peers]() -> IniPeer& {
                if (peers.isEmpty()) peers.append(IniPeer{});
                return peers.last();
            };
            auto lines = link.split("\n");
            for (const auto& line : lines) {
                // wg and wg-quick cut every line at '#'; keys and signature tags never contain one.
                const qsizetype comment = line.indexOf(u'#');
                QString trimmed = (comment < 0 ? line : line.left(comment)).trimmed();
                if (trimmed.isEmpty() || trimmed.startsWith(';')) continue;
                if (trimmed.compare("[Peer]", Qt::CaseInsensitive) == 0) {
                    if (peerSections++ > 0 || peers.isEmpty()) peers.append(IniPeer{});
                    continue;
                }
                if (trimmed.compare("[Interface]", Qt::CaseInsensitive) == 0) continue;
                if (!trimmed.contains("=")) continue;
                auto eqIdx = trimmed.indexOf("=");
                const QString rawKey = trimmed.left(eqIdx).trimmed();
                QString key = rawKey.toLower();
                QString value = trimmed.mid(eqIdx + 1).trimmed();

                if (key == "privatekey") private_key = value;
                // wg-quick allows the key to repeat, e.g. one line per address family.
                else if (key == "address") address << value.replace(" ", "").split(",", Qt::SkipEmptyParts);
                else if (key == "mtu") {
                    if (KeepOnImport(rawKey, value, Validation::Rules::Int(0, kWireguardIntMax))) mtu = value.toInt();
                }
                else if (key == "publickey") current().peer->public_key = value;
                else if (key == "presharedkey" || key == "preshared_key" || key == "psk") current().peer->pre_shared_key = value;
                else if (key == "persistentkeepalive" || key == "persistent_keepalive") {
                    if (KeepOnImport(rawKey, value, Checks::WireguardKeepalive)) current().peer->persistent_keepalive = value;
                }
                else if (key == "endpoint") {
                    int lastColon = value.lastIndexOf(':');
                    if (lastColon != -1) {
                        QString host = value.left(lastColon).trimmed();
                        if (host.startsWith('[') && host.endsWith(']')) {
                            host = host.mid(1, host.length() - 2);
                        }
                        const QString portText = value.mid(lastColon + 1).trimmed();
                        if (const auto message = Validation::Port(portText); !message.isEmpty()) ParseDiag::Error(rawKey, message, value);
                        int port = portText.toInt();
                        auto& endpointPeer = *current().peer;
                        // Go's resolver does no IDNA mapping.
                        endpointPeer.address = toAceHost(host);
                        endpointPeer.port = port > 0 ? port : 51820;
                    }
                }
                // Not wg-quick's, but WARP generators write the client id here.
                else if (key == "reserved") wireguardReadReserved(rawKey, value, current().peer->reserved);
                else if (const auto* option = FindAmneziaOption(key)) SetAmneziaOption(*this, *option, rawKey, value);
                else if (key == "allowedips") current().allowedIps << value.remove(' ').split(',', Qt::SkipEmptyParts);
                // wg-quick's host-side settings: Throne owns DNS and routing.
                else if (key != "dns" && key != "listenport" && key != "table" && key != "fwmark" && key != "saveconfig" &&
                         key != "preup" && key != "postup" && key != "predown" && key != "postdown") {
                    ParseDiag::Warn(rawKey, QCoreApplication::translate("Validation", "Unknown setting, ignored."));
                }
            }
            // One peer runs: the first that can be dialed, else the last, whose gaps the checks below report.
            if (!peers.isEmpty()) {
                const auto dialable = std::find_if(peers.cbegin(), peers.cend(), [](const IniPeer& candidate) {
                    return !candidate.peer->public_key.isEmpty() && !candidate.peer->address.isEmpty();
                });
                const auto& kept = dialable != peers.cend() ? *dialable : peers.constLast();
                peer = kept.peer;
                server = peer->address;
                server_port = peer->port;
                if (peers.size() > 1) {
                    ParseDiag::Warn("[Peer]", QCoreApplication::translate("Validation", "Only one of the %1 [Peer] sections is used.").arg(peers.size()),
                                    server.isEmpty() ? QString() : ::DisplayAddress(server, server_port));
                }
                wireguardSplitTunnelWarn("AllowedIPs", kept.allowedIps);
            }
            address = HostPrefixed(address);
            if (enable_amnezia) wireguardCounterTags(*this, {});
            if (private_key.isEmpty() || peer->public_key.isEmpty()) return false;
            if (server.isEmpty()) {
                ParseDiag::Error("Endpoint", QCoreApplication::translate("Validation", "The [Peer] section has no Endpoint such as vpn.example.com:51820."));
                return false;
            }
            return true;
        }
        
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());
        // Hiddify's warp:// names an endpoint and noise; its user info is a device id or a license, never a key.
        const bool warp = url.scheme().compare(QLatin1String("warp"), Qt::CaseInsensitive) == 0;
        if (!wireguardObfsParam(query)) return false;
        const bool masksOk = ReportXrayOnlyLinkKeys(query, XrayOnlyLinkLayer::Udp);

        outbound::ParseFromLink(link);

        if (query.hasQueryItem("private_key")) private_key = QueryValue(query, "private_key").trimmed();
        else if (query.hasQueryItem("privatekey")) private_key = QueryValue(query, "privatekey").trimmed();
        else if (query.hasQueryItem("privateKey")) private_key = QueryValue(query, "privateKey").trimmed();
        else if (query.hasQueryItem("pk")) private_key = QueryValue(query, "pk").trimmed();
        else if (!warp && !url.userName().isEmpty()) private_key = url.userName().trimmed();
        if (warp && private_key.isEmpty()) {
            ParseDiag::Error("private_key", QCoreApplication::translate("Validation", "This link has no WARP key: the app it was made for registers a WARP device itself. Create a WireGuard profile and use Generate WARP config instead."));
            return false;
        }

        peer->ParseFromLink(link);
        if (warp) wireguardWarpPeer(*peer, url);
        server = peer->address;
        server_port = peer->port;
        
        if (query.hasQueryItem("local_address")) {
            address = QueryValue(query, "local_address").replace(" ", "").replace('-', ',').split(",", Qt::SkipEmptyParts);
        } else if (query.hasQueryItem("address")) {
            address = QueryValue(query, "address").replace(" ", "").split(",", Qt::SkipEmptyParts);
        } else if (query.hasQueryItem("ip")) {
            address = QueryValue(query, "ip").replace(" ", "").split(",", Qt::SkipEmptyParts);
        } else if (query.hasQueryItem("localaddress")) {
            address = QueryValue(query, "localaddress").replace(" ", "").split(",", Qt::SkipEmptyParts);
        }
        // WARP gives every device this IPv4 address, and its tunnel 1280 bytes.
        if (warp && address.isEmpty()) address << QStringLiteral("172.16.0.2/32");
        if (warp) mtu = 1280;

        for (const auto &[key, target] : {std::pair{"mtu", &mtu}, std::pair{"workers", &worker_count}}) {
            if (!query.hasQueryItem(key)) continue;
            const auto value = QueryValue(query, key).trimmed();
            if (KeepOnImport(key, value, Validation::Rules::Int(0, kWireguardIntMax))) *target = value.toInt();
        }
        ReadQueryFlag(query, "use_system_interface", system);
        ReadChecked(query, "udp_timeout", udp_timeout, Validation::Rules::Duration());

        if (IsLinkFlagOn(QueryValue(query, "enable_amnezia"))) enable_amnezia = true;
        for (const auto& option : AmneziaOptions()) {
            // Panels' amneziawg:// links spell these without underscores, as the INI keys are.
            const auto name = query.hasQueryItem(option.key) ? option.key : QString(option.key).remove(u'_');
            if (!query.hasQueryItem(name)) continue;
            auto value = QueryValue(query, name);
            // Form encoders write the space inside <b 0x...> as '+', which no tag uses itself.
            SetAmneziaOption(*this, option, option.key, option.kind == AmneziaOption::Signature ? value.replace(u'+', u' ') : value.trimmed());
        }

        address = HostPrefixed(address);
        QStringList allowedIps;
        for (const auto& [key, value] : query.queryItems(QUrl::FullyDecoded)) {
            if (key.toLower().remove(u'_') == QLatin1String("allowedips")) allowedIps << QString(value).remove(u' ').split(u',', Qt::SkipEmptyParts);
        }
        wireguardSplitTunnelWarn("allowed_ips", allowedIps);
        const bool explicitJunk = query.hasQueryItem("jc") || query.hasQueryItem("jmin") || query.hasQueryItem("jmax");
        wireguardXrayNoise(*this, QueryValue(query, "wnoise").trimmed(), QueryValue(query, "wnoisecount").toStdString(),
                           QueryValue(query, "wpayloadsize").toStdString(), explicitJunk);
        if (query.hasQueryItem("ifp") || query.hasQueryItem("ifpm") || query.hasQueryItem("ifpp")) {
            wireguardHiddifyNoise(*this, "ifpm", "ifpp", QueryValue(query, "ifp"), QueryValue(query, "ifps"), QueryValue(query, "ifpm"),
                                  QueryValue(query, "ifpp").split(u',', Qt::SkipEmptyParts));
        }
        if (enable_amnezia) wireguardCounterTags(*this, {});

        return masksOk && !(private_key.isEmpty() || peer->public_key.isEmpty() || server.isEmpty());
    }

    bool wireguard::ParseFromJson(const QJsonObject& object) {
        // Hiddify's sing-box writes AmneziaWG as an endpoint type of its own.
        const auto type = object["type"].toString();
        if (object.isEmpty() || (type != "wireguard" && type != "awg")) return false;
        outbound::ParseFromJson(object);
        if (object.contains("private_key")) private_key = object["private_key"].toString().trimmed();
        // The sing-box < 1.11 outbound keys a peer by server and server_port, and without peers carries it at the top level.
        if (const auto peers = object["peers"].toArray(); !peers.isEmpty()) {
            auto first = peers[0].toObject();
            if (!first.contains("address")) {
                // value() copies before insert() shifts the sorted keys; a QJsonValueRef on the right would then read the wrong key.
                if (first.contains("server")) first.insert("address", first.value("server"));
                if (first.contains("server_port")) first.insert("port", first.value("server_port"));
            }
            peer->ParseFromJson(first);
            wireguardSplitTunnelWarn("peers[0].allowed_ips", JsonStringList(first.value("allowed_ips"), "peers[0].allowed_ips"));
            if (peers.size() > 1 && ParseDiag::Active()) {
                ParseDiag::Warn("peers", QCoreApplication::translate("Validation", "Only the first of the %1 peers is used.").arg(peers.size()));
            }
        } else {
            QJsonObject legacy;
            for (const auto &[from, to] : {std::pair{"server", "address"}, std::pair{"server_port", "port"}, std::pair{"peer_public_key", "public_key"},
                                           std::pair{"pre_shared_key", "pre_shared_key"}, std::pair{"reserved", "reserved"}}) {
                if (object.contains(from)) legacy[to] = object[from];
            }
            peer->ParseFromJson(legacy);
        }
        // Listable: the core accepts a bare string as well as an array.
        if (object.contains("address")) address = JsonStringList(object["address"], "address");
        else if (object.contains("local_address")) address = JsonStringList(object["local_address"], "local_address");
        mtu = wireguardMtu(object["mtu"].toInt());
        if (object.contains("system")) system = object["system"].toBool();
        if (object.contains("workers")) worker_count = object["workers"].toInt();
        else if (object.contains("worker_count")) worker_count = object["worker_count"].toInt();
        ReadChecked(object, "udp_timeout", udp_timeout, Validation::Rules::Duration());

        // Throne's amnezia_wg, Hiddify's awg, sing-box-extended's amnezia, or sing-box-lx's keys at the top level.
        QString block;
        for (const auto* name : {"amnezia_wg", "awg", "amnezia"}) {
            if (!object.value(QLatin1String(name)).isObject()) continue;
            block = QString::fromLatin1(name);
            break;
        }
        const QJsonObject source = block.isEmpty() ? object : object.value(block).toObject();
        AmneziaFromJson(source);
        const QString prefix = block.isEmpty() ? QString() : block + u'.';
        // Hiddify and sing-box-lx build I1 as a decoy of this protocol before every handshake.
        if (const auto masquerade = source.value("ip").toString().trimmed(); !masquerade.isEmpty()) {
            ParseDiag::Warn(prefix + "ip", QCoreApplication::translate("Validation", "Throne cannot build this masquerade packet, so none is sent; the server does not need it."), masquerade);
        }
        if (const auto fake = object.value("noise").toObject().value("fake_packet").toObject(); fake.value("enabled").toBool()) {
            wireguardHiddifyNoise(*this, "noise.fake_packet.mode", "noise.fake_packet.packets", wireguardJsonRange(fake.value("count")),
                                  wireguardJsonRange(fake.value("size")), fake.value("mode").toString(),
                                  JsonStringList(fake.value("packets"), "noise.fake_packet.packets"));
        }
        if (enable_amnezia) wireguardCounterTags(*this, prefix);

        address = HostPrefixed(address);
        return true;
    }

    bool wireguard::ParseFromClash(const clash::Proxies& object) {
        if (object.type != "wireguard") return false;
        outbound::ParseFromClash(object);
        private_key = QString::fromStdString(object.private_key).trimmed();

        // mihomo dials only the peers when there are any, and ignores the proxy-wide endpoint and keys.
        const QString peerField = object.peers.empty() ? QString() : QStringLiteral("peers[0].");
        if (object.peers.empty()) {
            peer->address = server;
            peer->port = server_port;
            peer->public_key = QString::fromStdString(object.public_key).trimmed();
            peer->pre_shared_key = QString::fromStdString(object.pre_shared_key).trimmed();
            if (wireguardClashHasReserved(object.reserved)) wireguardClashReserved(*object.reserved, peer->reserved);
        } else {
            const auto& first = object.peers.front();
            peer->address = toAceHost(QString::fromStdString(first.server));
            peer->port = first.port;
            peer->public_key = QString::fromStdString(first.public_key).trimmed();
            peer->pre_shared_key = QString::fromStdString(first.pre_shared_key).trimmed();
            // mihomo's bind falls back to the proxy-wide reserved for a peer without its own.
            const auto& reserved = wireguardClashHasReserved(first.reserved) ? first.reserved : object.reserved;
            if (wireguardClashHasReserved(reserved)) wireguardClashReserved(*reserved, peer->reserved);
            QStringList allowedIps;
            for (const auto& ip : first.allowed_ips) allowedIps << QString::fromStdString(ip).remove(' ').split(',', Qt::SkipEmptyParts);
            wireguardSplitTunnelWarn("peers[0].allowed-ips", allowedIps);
            if (object.peers.size() > 1) {
                ParseDiag::Warn("peers", QCoreApplication::translate("Validation", "Only the first of the %1 peers is used.").arg(object.peers.size()));
            }
            server = peer->address;
            server_port = peer->port;
        }

        const bool mihomoKeepalive = !object.persistent_keepalive.empty();
        const auto keepalive = QString::fromStdString(mihomoKeepalive ? object.persistent_keepalive : object.keepalive).trimmed();
        if (!keepalive.isEmpty() && KeepOnImport(mihomoKeepalive ? "persistent-keepalive" : "keepalive", keepalive, Checks::WireguardKeepalive)) {
            peer->persistent_keepalive = keepalive;
        }

        for (const auto* ip : {&object.ip, &object.ipv6}) address << QString::fromStdString(*ip).remove(' ').split(',', Qt::SkipEmptyParts);
        mtu = wireguardMtu(object.mtu);
        if (object.workers > 0) worker_count = object.workers;

        const auto& awg = object.amnezia_wg_option;
        if (awg) {
            enable_amnezia = true;
            for (const auto &[key, text] :
                 {std::pair{"jc", &awg->jc}, std::pair{"jmin", &awg->jmin}, std::pair{"jmax", &awg->jmax}, std::pair{"s1", &awg->s1}, std::pair{"s2", &awg->s2},
                  std::pair{"s3", &awg->s3}, std::pair{"s4", &awg->s4}, std::pair{"h1", &awg->h1}, std::pair{"h2", &awg->h2}, std::pair{"h3", &awg->h3},
                  std::pair{"h4", &awg->h4}, std::pair{"i1", &awg->i1}, std::pair{"i2", &awg->i2}, std::pair{"i3", &awg->i3}, std::pair{"i4", &awg->i4},
                  std::pair{"i5", &awg->i5}, std::pair{"header_protection_key", &awg->header_protection_key},
                  std::pair{"content_padding_addition", &awg->content_padding_addition}, std::pair{"rekey_after_time", &awg->rekey_after_time},
                  std::pair{"rekey_timeout", &awg->rekey_timeout}, std::pair{"reject_after_time", &awg->reject_after_time},
                  std::pair{"keepalive_timeout", &awg->keepalive_timeout}, std::pair{"max_handshake_attempts", &awg->max_handshake_attempts}}) {
                if (!text->empty()) SetAmneziaOption(*this, *FindAmneziaOption(key), QStringLiteral("amnezia-wg-option.") + key, QString::fromStdString(*text).trimmed());
            }
            random_trailers = awg->random_trailers;
            disable_cookies = awg->disable_cookies;
        }
        wireguardXrayNoise(*this, QString::fromStdString(object.wnoise).trimmed(), object.wnoisecount, object.wpayloadsize,
                           awg && (!awg->jc.empty() || !awg->jmin.empty() || !awg->jmax.empty()));

        address = HostPrefixed(address);
        if (enable_amnezia) wireguardCounterTags(*this, QStringLiteral("amnezia-wg-option."));
        if (private_key.isEmpty()) ParseDiag::Error("private-key", Validation::Required(private_key));
        if (peer->public_key.isEmpty()) ParseDiag::Error(peerField + "public-key", Validation::Required(peer->public_key));
        if (server.isEmpty()) ParseDiag::Error(peerField + "server", QCoreApplication::translate("Validation", "The server address is missing."));
        return !(private_key.isEmpty() || peer->public_key.isEmpty() || server.isEmpty());
    }

    QString wireguard::ExportToLink() {
        QUrl url;
        QUrlQuery query;
        url.setScheme("wg");
        url.setHost(peer->address);
        url.setPort(peer->port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        if (!private_key.isEmpty()) query.addQueryItem("private_key", queryText(private_key));

        if (!address.isEmpty()) query.addQueryItem("local_address", queryText(address.join("-")));
        // Written even at 1420: readers that default to 1280 would otherwise pick their own.
        query.addQueryItem("mtu", QString::number(wireguardMtu(mtu)));
        if (system) query.addQueryItem("use_system_interface", "true");
        if (worker_count > 0) query.addQueryItem("workers", QString::number(worker_count));
        if (!udp_timeout.isEmpty()) query.addQueryItem("udp_timeout", queryText(udp_timeout));

        if (enable_amnezia) {
            query.addQueryItem("enable_amnezia", "true");
            const auto values = AmneziaToJson();
            for (const auto& option : AmneziaOptions()) {
                if (values.contains(option.key)) query.addQueryItem(option.key, queryText(values[option.key].toVariant().toString()));
            }
        }

        mergeUrlQuery(query, outbound::ExportToLink());
        mergeUrlQuery(query, peer->ExportToLink());
        
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QString wireguard::ExportToConf(const QStringList& dns) const {
        QStringList lines;
        const auto add = [&lines](const QString& key, const QString& value) {
            // simplified() keeps a line break in a value from starting a line of its own.
            if (!value.isEmpty()) lines << key + QStringLiteral(" = ") + value.simplified();
        };

        lines << QStringLiteral("[Interface]");
        add("# Name", name);
        add("PrivateKey", private_key);
        add("Address", address.join(", "));
        add("DNS", dns.join(", "));
        add("MTU", QString::number(wireguardMtu(mtu)));
        const auto amnezia = AmneziaToJson();
        for (const auto& option : AmneziaOptions()) {
            const auto value = amnezia.value(option.key);
            add(option.confKey(), value.isBool() ? QStringLiteral("on") : value.toVariant().toString());
        }

        lines << QString() << QStringLiteral("[Peer]");
        add("PublicKey", peer->public_key);
        add("PresharedKey", peer->pre_shared_key);
        add("AllowedIPs", "0.0.0.0/0, ::/0");
        add("Endpoint", ::DisplayAddress(toAceHost(peer->address), peer->port));
        // Only AmneziaWG reads a range here.
        add("PersistentKeepalive", enable_amnezia ? peer->persistent_keepalive : peer->persistent_keepalive.section(u'-', 0, 0));
        // WARP's client id has no key in these files.
        add("# Reserved", QListInt2QListString(peer->reserved).join(", "));
        return lines.join(u'\n') + u'\n';
    }

    QJsonObject wireguard::Fields() const {
        QJsonObject object;
        object["type"] = "wireguard";
        if (!name.isEmpty()) object["tag"] = name;
        mergeJsonObjects(object, dialFields->ExportToJson());
        if (!private_key.isEmpty()) object["private_key"] = private_key;
        if (!address.isEmpty()) object["address"] = QListStr2QJsonArray(address);
        object["mtu"] = wireguardMtu(mtu);
        if (system) object["system"] = system;
        if (!udp_timeout.isEmpty()) object["udp_timeout"] = udp_timeout;

        auto amneziaObj = AmneziaToJson();
        if (!amneziaObj.isEmpty()) object["amnezia_wg"] = amneziaObj;

        auto peerObj = peer->ExportToJson();
        if (!peerObj.isEmpty()) {
            object["peers"] = QJsonArray({peerObj});
        }
        return object;
    }

    QJsonObject wireguard::ExportToJson() {
        auto object = Fields();
        if (worker_count > 0) object["worker_count"] = worker_count;
        return object;
    }

    // Keyed on the peer, which every parser fills; ParseFromJson leaves the base server empty.
    QJsonObject wireguard::ExportIdentity() {
        if (peer->address.isEmpty()) return ExportToJson();
        return {{"server", toAceHost(peer->address)}, {"server_port", peer->port}};
    }

    BuildResult wireguard::Build() {
        auto object = Fields();
        if (worker_count > 0) object["workers"] = worker_count;
        return {object, ""};
    }

    void wireguard::SetAddress(QString newAddr) {
        peer->address = newAddr;
    }

    QString wireguard::GetAddress() {
        return peer->address;
    }

    void wireguard::SetPort(int newPort) {
        peer->port = newPort;
    }

    QString wireguard::GetPort() {
        return QString::number(peer->port);
    }

    QString wireguard::DisplayAddress() {
        return ::DisplayAddress(peer->address, peer->port);
    }

    QString wireguard::DisplayType() {
        return "WireGuard";
    }

    SecurityInfo wireguard::GetSecurity() {
        return {QObject::tr("Encrypted"), enable_amnezia ? "AmneziaWG" : QString(), SecurityLevel::Secure};
    }

    bool wireguard::IsEndpoint() {
        return true;
    }

    // Key lengths and every AmneziaWG value are only checked when the endpoint first dials, so this is the early signal.
    void wireguard::Validate(Validation::Issues& issues) {
        outbound::Validate(issues);
        wireguardReport(issues, "private_key", Validation::Base64Key(private_key, 32));
        wireguardReport(issues, "public_key", Validation::Base64Key(peer->public_key, 32));
        wireguardReport(issues, "pre_shared_key", Validation::Base64Key(peer->pre_shared_key, 32, false, true, Validation::Empty::Allowed));
        if (!peer->reserved.isEmpty()) {
            wireguardReport(issues, "reserved", Checks::WireguardReserved(QListInt2QListString(peer->reserved).join(',')));
        }
        wireguardReport(issues, "persistent_keepalive_interval", Checks::WireguardKeepalive(peer->persistent_keepalive), Validation::Severity::Error,
                        peer->persistent_keepalive);
        if (address.isEmpty()) {
            wireguardReport(issues, "address", QCoreApplication::translate("Validation", "At least one local address is required, for example 10.0.0.2/32."));
        } else {
            wireguardReport(issues, "address", Validation::EachItem(address.join(','), Validation::Split::Comma, Validation::Rules::Cidr()));
        }
        wireguardReport(issues, "udp_timeout", Validation::Duration(udp_timeout));
        if (enable_amnezia) issues << AmneziaIssues();
    }

    Validation::Issues wireguard::AmneziaIssues() const {
        using Validation::Severity;
        Validation::Issues issues;
        for (const auto& option : AmneziaOptions()) {
            const auto* number = option.field<int>(*this);
            const auto* text = option.field<QString>(*this);
            // Only positive integers are emitted.
            const auto value = number != nullptr ? QString::number(std::max(*number, 0)) : text != nullptr ? *text : QString();
            wireguardReport(issues, option.key, option.check(value), Severity::Error, option.kind == AmneziaOption::Range ? value : QString());
        }
        wireguardReport(issues, "h1", Checks::AmneziaHeaders({h1, h2, h3, h4}));
        wireguardReport(issues, "header_protection_key", Checks::AmneziaHeaderProtection(header_protection_key, {s1, s2, s3, s4}));
        wireguardReport(issues, "jmin", Checks::AmneziaJunkSizes(jmin, jmax), Severity::Warning);
        return issues;
    }

    QJsonObject wireguard::AmneziaToJson() const {
        QJsonObject object;
        if (!enable_amnezia) return object;
        for (const auto& option : AmneziaOptions()) {
            if (const auto* number = option.field<int>(*this)) {
                if (*number > 0) object[option.key] = *number;
            } else if (const auto* flag = option.field<bool>(*this)) {
                if (*flag) object[option.key] = true;
            } else if (const auto* text = option.field<QString>(*this); !text->isEmpty()) {
                object[option.key] = *text;
            }
        }
        return object;
    }

    void wireguard::AmneziaFromJson(const QJsonObject& object) {
        for (const auto& option : AmneziaOptions()) {
            if (!object.contains(option.key)) continue;
            enable_amnezia = true;
            const auto value = object[option.key];
            if (auto* number = option.field<int>(*this)) *number = value.toInt();
            else if (auto* flag = option.field<bool>(*this)) *flag = value.toBool();
            // Ranges come as text, a number (uint32 headers fall outside QJsonValue::toInt's range) or a {from, to} object.
            else if (option.kind == AmneziaOption::Range) *option.field<QString>(*this) = wireguardJsonRange(value);
            else *option.field<QString>(*this) = option.kind == AmneziaOption::Key ? wireguardHeaderKey(value.toString().trimmed()) : value.toString();
        }
    }
}
