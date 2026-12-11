#include "include/configs/outbounds/trusttunnel.h"

#include <QCoreApplication>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // RFC 9000 variable-length integer, as used by the TrustTunnel deep link TLV payload.
        bool readVarInt(const QByteArray& data, int& pos, quint64& value)
        {
            if (pos >= data.size()) return false;
            const auto first = static_cast<quint8>(data[pos]);
            const int length = 1 << (first >> 6);
            if (pos + length > data.size()) return false;
            value = first & 0x3f;
            for (int i = 1; i < length; i++) value = (value << 8) | static_cast<quint8>(data[pos + i]);
            pos += length;
            return true;
        }

        QByteArray deepLinkPayload(const QString& payload)
        {
            return QByteArray::fromBase64(payload.toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        }

        // Calls visit(tag, value) for each TLV; false when the payload is malformed or visit refuses a value.
        template <typename Visit>
        bool forEachDeepLinkTlv(const QByteArray& data, Visit&& visit)
        {
            int pos = 0;
            while (pos < data.size()) {
                quint64 tag, length;
                if (!readVarInt(data, pos, tag) || !readVarInt(data, pos, length)) return false;
                if (length > static_cast<quint64>(data.size() - pos)) return false;
                const auto value = data.mid(pos, static_cast<int>(length));
                pos += static_cast<int>(length);
                if (!visit(tag, value)) return false;
            }
            return true;
        }

        // The subscription URL as the import report may show it: without the credentials it carries.
        QString redactedSubscription(const QString& url)
        {
            QUrl shown(url);
            shown.setUserInfo({});
            return shown.toString();
        }

        // Splits concatenated DER certificates and returns them as PEM lines.
        QStringList derChainToPem(const QByteArray& chain)
        {
            QStringList lines;
            int pos = 0;
            while (pos + 2 <= chain.size() && static_cast<quint8>(chain[pos]) == 0x30) {
                int headerLength = 2;
                quint64 length = static_cast<quint8>(chain[pos + 1]);
                if (length & 0x80) {
                    const int lengthBytes = static_cast<int>(length & 0x7f);
                    if (lengthBytes == 0 || lengthBytes > 4 || pos + 2 + lengthBytes > chain.size()) return {};
                    length = 0;
                    for (int i = 0; i < lengthBytes; i++) length = (length << 8) | static_cast<quint8>(chain[pos + 2 + i]);
                    headerLength += lengthBytes;
                }
                const auto total = static_cast<qint64>(headerLength) + static_cast<qint64>(length);
                if (pos + total > chain.size()) return {};
                lines << "-----BEGIN CERTIFICATE-----";
                const auto encoded = chain.mid(pos, static_cast<int>(total)).toBase64();
                for (int i = 0; i < encoded.size(); i += 64) lines << QString::fromLatin1(encoded.mid(i, 64));
                lines << "-----END CERTIFICATE-----";
                pos += static_cast<int>(total);
            }
            return pos == chain.size() ? lines : QStringList{};
        }

        // Older builds saved translated combo text ("CUBIC", "Reno"), which sing-trusttunnel silently ran as bbr.
        QString canonicalTrustTunnelCongestion(const QString& value)
        {
            return LegacyComboValue(value, trustTunnelCongestionControls);
        }

        // Import only: an unknown name runs as BBR in the core, so it is dropped with a warning.
        QString trustTunnelImportCongestion(const QString& value, const QString& field = QStringLiteral("quic_congestion_control"))
        {
            const auto congestion = canonicalTrustTunnelCongestion(value);
            const auto message = Validation::OneOf(congestion, trustTunnelCongestionControls);
            if (!ParseDiag::Active() || AcceptOptional(field, message, congestion)) return congestion;
            return {};
        }

        // mihomo's names: new_reno is reno, and bbr_meta_v1 / bbr_meta_v2 are its BBR variants.
        QString trustTunnelClashCongestion(const QString& raw)
        {
            const auto name = raw.trimmed().toLower();
            if (name == "new_reno") return QStringLiteral("reno");
            if (name == "bbr_meta_v1" || name == "bbr_meta_v2") return QStringLiteral("bbr");
            return trustTunnelImportCongestion(name, QStringLiteral("congestion-controller"));
        }
    }

    namespace Checks {
        // sing-box-throne protocol/trusttunnel/client_random.go parseClientRandom.
        QString TrustTunnelClientRandom(const QString& text)
        {
            const auto value = text.trimmed();
            if (value.isEmpty()) return {};
            const auto slash = value.indexOf('/');
            const auto prefix = slash < 0 ? value : value.left(slash);
            bool ok = !prefix.isEmpty() && Validation::Hex(prefix, 2, 64).isEmpty();
            if (ok && slash >= 0) {
                const auto mask = value.mid(slash + 1);
                ok = mask.size() == prefix.size() && Validation::Hex(mask, 0, 0).isEmpty();
            }
            if (ok) return {};
            return QCoreApplication::translate("Validation", "Use 1 to 32 bytes in hex, optionally followed by /mask of the same length, for example a0b0/f0f0.");
        }

        QString TrustTunnelClientRandomAuthKey(const QString& text)
        {
            return Validation::Hex(text, 0, 0);
        }

        QString TrustTunnelClientRandomPair(bool clientRandom, bool authKey)
        {
            if (!clientRandom || !authKey) return {};
            return QCoreApplication::translate("Validation", "Use either Client Random or Client Random Key, not both.");
        }

        QString TrustTunnelClientRandomAuthKeySni(bool disableSni, bool mixedCaseSni, const QString& serverName)
        {
            if (disableSni) return QCoreApplication::translate("Validation", "Client Random Key cannot be combined with Disable SNI.");
            if (mixedCaseSni) return QCoreApplication::translate("Validation", "Client Random Key cannot be combined with mixed-case SNI.");
            auto name = serverName.trimmed();
            while (name.endsWith('.')) name.chop(1);
            if (name.isEmpty() || IsIpAddress(name)) {
                return QCoreApplication::translate("Validation", "Client Random Key needs a domain name as the SNI; set Custom SNI or the TLS server name.");
            }
            return {};
        }

        QString TrustTunnelCredentials(const QString& username, const QString& password)
        {
            if (!username.trimmed().isEmpty() && !password.isEmpty()) return {};
            return QCoreApplication::translate("Validation", "TrustTunnel needs both a username and a password.");
        }

        QString TrustTunnelTlsConflict(bool clientRandom, bool customSni, bool quic, bool ech, bool reality, bool disableSni,
                                       const QString& utlsFingerprint)
        {
            if (clientRandom && ech) return QCoreApplication::translate("Validation", "Client random cannot be combined with ECH.");
            if (customSni && ech) return QCoreApplication::translate("Validation", "Custom SNI cannot be combined with ECH.");
            if (customSni && disableSni) return QCoreApplication::translate("Validation", "Custom SNI cannot be combined with Disable SNI.");
            if (quic) return {};
            if ((clientRandom || customSni) && reality) {
                return QCoreApplication::translate("Validation", "Client random and custom SNI cannot be combined with REALITY.");
            }
            if (clientRandom && utlsFingerprint == "custom") {
                return QCoreApplication::translate("Validation", "Client random cannot be combined with the custom uTLS fingerprint.");
            }
            return {};
        }
    }

    // Official deep link: tt://?<base64url TLV payload>, see DEEP_LINK.md in TrustTunnel/TrustTunnel (version 2).
    bool trusttunnel::ParseFromDeepLink(const QString& payload)
    {
        const auto data = deepLinkPayload(payload);
        if (data.isEmpty()) return false;
        bool haveAddress = false;
        int extraAddresses = 0;
        QString subscription;
        const bool wellFormed = forEachDeepLinkTlv(data, [&](quint64 tag, const QByteArray& value) {
            const auto text = QString::fromUtf8(value);
            const bool flag = !value.isEmpty() && value[0] != 0;
            switch (tag) {
                case 0x00: {
                    int at = 0;
                    quint64 version = 0;
                    return readVarInt(value, at, version) && version <= 2;
                }
                case 0x01: tls->server_name = text; break;
                case 0x02: {
                    // Only the first address is kept: a profile has one server.
                    if (haveAddress) {
                        ++extraAddresses;
                        break;
                    }
                    const QUrl address("tt://" + text);
                    if (!address.isValid() || address.host().isEmpty()) return false;
                    server = address.host(QUrl::FullyEncoded);
                    server_port = address.port(443);
                    haveAddress = true;
                    break;
                }
                case 0x03: custom_sni = text.trimmed(); break;
                case 0x05: username = text; break;
                case 0x06: password = text; break;
                case 0x07: tls->insecure = flag; break;
                case 0x08:
                    tls->certificate = derChainToPem(value);
                    return !tls->certificate.isEmpty();
                case 0x09: quic = !value.isEmpty() && value[0] == 2; break;
                case 0x0A:
                    // anti_dpi slows the handshake writes down so the ClientHello spans several segments.
                    if (flag) tls->saveFragmentState(1);
                    break;
                case 0x0B: client_random = text.trimmed(); break;
                case 0x0C: name = text; break;
                case 0x0E:
                    if (!text.startsWith("https://")) return false;
                    subscription = text;
                    break;
                case 0x0F: client_random_auth_key = text.trimmed(); break;
                case 0x10: {
                    // One byte; the spec refuses the string form of a withdrawn pre-release.
                    const int code = value.size() == 1 ? static_cast<quint8>(value[0]) : -1;
                    if (code >= 0 && code < trustTunnelTlsProfiles.size()) return ApplyTlsProfile(trustTunnelTlsProfiles[code]);
                    ParseDiag::Error("tls_profile", QCoreApplication::translate("Validation", "Unknown TLS profile."), code >= 0 ? QString::number(code) : text);
                    return false;
                }
                default: break; // has_ipv6, dns_upstreams and unknown tags
            }
            return true;
        });
        if (!wellFormed) return false;
        // The auth key takes priority over client_random_prefix, as in the official client.
        if (!client_random_auth_key.isEmpty()) client_random.clear();
        tls->enabled = true;
        // Version 2 may leave the server out and name only the subscription, which lists it.
        if (!haveAddress || tls->server_name.isEmpty() || username.isEmpty() || password.isEmpty()) {
            if (!subscription.isEmpty()) {
                ParseDiag::Error("subscription_url", QCoreApplication::translate("Validation", "This link holds only a subscription address; add that address as a subscription, or ask your provider for a full link."),
                                 redactedSubscription(subscription));
            }
            return false;
        }
        if (extraAddresses > 0) {
            ParseDiag::Warn("address", QCoreApplication::translate("Validation", "The link lists %n more server address(es); only the first one was imported.", nullptr, extraAddresses));
        }
        return true;
    }

    QString trusttunnel::DeepLinkSubscription(const QString& link)
    {
        const QUrl url(link);
        if (!url.isValid() || url.scheme() != "tt" || !url.host().isEmpty() || !url.hasQuery()) return {};
        QString subscription;
        forEachDeepLinkTlv(deepLinkPayload(url.query(QUrl::FullyEncoded)), [&subscription](quint64 tag, const QByteArray& value) {
            if (tag == 0x0E) subscription = QString::fromUtf8(value);
            return true;
        });
        return subscription.startsWith("https://") ? subscription : QString();
    }

    bool trusttunnel::ApplyTlsProfile(const QString& profile)
    {
        const auto name = profile.trimmed().toLower();
        QString fingerprint;
        if (name == "chrome" || name == "chrome_canary") fingerprint = QStringLiteral("chrome");
        else if (name == "safari" || name == "firefox") fingerprint = name;
        // uTLS's android hello is OkHttp's.
        else if (name == "okhttp") fingerprint = QStringLiteral("android");
        // BoringSSL without mimicry: Go's own TLS stack is the plain-library equivalent.
        else if (name == "boringssl") fingerprint = tlsUnsafeFingerprint;
        else if (name == "openssl") {
            ParseDiag::Warn("tls_profile", QCoreApplication::translate("Validation", "Throne has no OpenSSL fingerprint, so the default one is used."), profile);
            return true;
        } else {
            ParseDiag::Error("tls_profile", QCoreApplication::translate("Validation", "Unknown TLS profile."), profile);
            return false;
        }
        tls->utls->enabled = true;
        tls->utls->fingerPrint = fingerprint;
        return true;
    }

    bool trusttunnel::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        if (url.host().isEmpty() && url.hasQuery()) return ParseFromDeepLink(url.query(QUrl::FullyEncoded));
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        username = url.userName();
        password = url.password();
        
        if (query.hasQueryItem("health_check")) health_check = query.queryItemValue("health_check", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("congestion_control")) {
            quic = true;
            congestion_control = trustTunnelImportCongestion(query.queryItemValue("congestion_control", QUrl::FullyDecoded));
        }
        if (query.hasQueryItem("custom_sni")) custom_sni = query.queryItemValue("custom_sni", QUrl::FullyDecoded).trimmed();
        if (query.hasQueryItem("client_random")) client_random = query.queryItemValue("client_random", QUrl::FullyDecoded).trimmed();
        if (query.hasQueryItem("client_random_auth_key")) client_random_auth_key = query.queryItemValue("client_random_auth_key", QUrl::FullyDecoded).trimmed();
        
        tls->ParseFromLink(link);
        tls->enabled = true; // TrustTunnel always uses tls
        
        if (server_port == 0) server_port = 443;

        return !(username.isEmpty() || password.isEmpty() || server.isEmpty());
    }

    bool trusttunnel::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "trusttunnel") return false;
        outbound::ParseFromJson(object);
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("health_check")) health_check = object["health_check"].toBool();
        if (object.contains("quic")) quic = object["quic"].toBool();
        if (object.contains("quic_congestion_control")) congestion_control = trustTunnelImportCongestion(object["quic_congestion_control"].toString());
        if (object.contains("custom_sni")) custom_sni = object["custom_sni"].toString();
        if (object.contains("client_random")) client_random = object["client_random"].toString();
        if (object.contains("client_random_auth_key")) client_random_auth_key = object["client_random_auth_key"].toString();
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        return true;
    }

    bool trusttunnel::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "trusttunnel") return false;
        outbound::ParseFromClash(object);
        username = QString::fromStdString(object.username);
        password = QString::fromStdString(object.password);
        health_check = object.health_check;
        quic = object.quic;
        if (quic) {
            congestion_control = trustTunnelClashCongestion(QString::fromStdString(object.congestion_controller));
            if (object.cwnd > 0 || !object.bbr_profile.empty()) {
                ParseDiag::Warn("cwnd", QCoreApplication::translate("Validation", "Throne's TrustTunnel has no cwnd or bbr-profile option, so the core's defaults are used."));
            }
        }

        tls->ParseFromClash(object);
        tls->enabled = true;
        // mihomo verifies the certificate against name-cert-verify and keeps the SNI (sni, else server), which is what custom_sni does.
        const auto sent = tls->server_name.isEmpty() ? server : tls->server_name;
        const auto verify = toAceHost(QString::fromStdString(object.name_cert_verify).trimmed());
        if (!verify.isEmpty() && verify.compare(sent, Qt::CaseInsensitive) != 0) {
            // Go sends no SNI for an IP address.
            if (IsIpAddress(sent)) tls->disable_sni = true;
            else custom_sni = sent;
            tls->server_name = verify;
        }
        // mihomo checks this name even under skip-cert-verify; a pin stands in for it.
        if (!verify.isEmpty() && tls->insecure && tls->certificate_sha256.isEmpty()) {
            ParseDiag::Warn("name-cert-verify", QCoreApplication::translate("Validation", "With skip-cert-verify on, the certificate is not checked at all. Turn off Allow insecure to check it against this name."), verify);
        }
        return true;
    }

    QString trusttunnel::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setScheme("tt");
        url.setUserName(username);
        url.setPassword(password);
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        if (health_check) query.addQueryItem("health_check", "true");
        // The link carries QUIC only through congestion_control; sing-trusttunnel treats "" and "bbr" the same.
        if (quic) query.addQueryItem("congestion_control", congestion_control.isEmpty() ? QStringLiteral("bbr") : queryText(congestion_control));
        if (!custom_sni.isEmpty()) query.addQueryItem("custom_sni", queryText(custom_sni));
        if (!client_random.isEmpty()) query.addQueryItem("client_random", queryText(client_random));
        if (!client_random_auth_key.isEmpty()) query.addQueryItem("client_random_auth_key", queryText(client_random_auth_key));
        
        mergeUrlQuery(query, tls->ExportToLink());
        mergeUrlQuery(query, outbound::ExportToLink());
        
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject trusttunnel::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "trusttunnel";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (health_check) object["health_check"] = health_check;
        if (quic) {
            object["quic"] = quic;
            if (!congestion_control.isEmpty()) object["quic_congestion_control"] = congestion_control;
        }
        if (!custom_sni.isEmpty()) object["custom_sni"] = toAceHost(custom_sni);
        if (!client_random.isEmpty()) object["client_random"] = client_random;
        if (!client_random_auth_key.isEmpty()) object["client_random_auth_key"] = client_random_auth_key;
        if (tls->enabled) object["tls"] = tls->ExportToJson();
        return object;
    }

    BuildResult trusttunnel::Build()
    {
        QJsonObject object;
        object["type"] = "trusttunnel";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (health_check) object["health_check"] = health_check;
        if (quic) {
            object["quic"] = quic;
            if (const auto congestion = canonicalTrustTunnelCongestion(congestion_control); !congestion.isEmpty()) object["quic_congestion_control"] = congestion;
        }
        if (!custom_sni.isEmpty()) object["custom_sni"] = toAceHost(custom_sni);
        if (!client_random.isEmpty()) object["client_random"] = client_random;
        if (!client_random_auth_key.isEmpty()) object["client_random_auth_key"] = client_random_auth_key;
        if (tls->enabled) {
            const auto tlsResult = tls->Build();
            if (!tlsResult.error.isEmpty()) return {{}, tlsResult.error};
            auto tlsObject = tlsResult.object;
            // QUIC dials through qtls, which needs a std TLS config: uTLS and Reality fail there on every connection.
            if (quic) {
                tlsObject.remove("utls");
                tlsObject.remove("reality");
            }
            // The official client mimics Chrome by default; QUIC dials through qtls without uTLS, and "unsafe" (own or global) asks for Go's TLS.
            const auto& own = tls->utls;
            const auto fingerprint = own->enabled && !own->fingerPrint.isEmpty() ? own->fingerPrint : dataManager->settingsRepo->utlsFingerprint;
            if (!quic && !tlsObject.contains("utls") && fingerprint != tlsUnsafeFingerprint) {
                tlsObject["utls"] = QJsonObject{{"enabled", true}, {"fingerprint", "chrome"}};
            }
            // Only the global mixed-case default can reach here with an auth key; the core rejects the pair.
            if (!client_random_auth_key.isEmpty()) tlsObject.remove("tls_tricks");
            object["tls"] = tlsObject;
        }
        return {object, ""};
    }

    QString trusttunnel::DisplayType()
    {
        return "TrustTunnel";
    }

    SecurityInfo trusttunnel::GetSecurity()
    {
        return SecurityFromTLS(quic ? "QUIC" : QString());
    }

    void trusttunnel::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        const auto report = [&issues](const QString& field, const QString& message, const QString& value = {}) {
            if (!message.isEmpty()) issues << Validation::Issue{Validation::Severity::Error, field, message, value};
        };
        report("username", Checks::TrustTunnelCredentials(username, password));
        report("custom_sni", Checks::ServerName(custom_sni), custom_sni);
        // The server grants access by this prefix, so it is not echoed.
        report("client_random", Checks::TrustTunnelClientRandom(client_random));
        report("client_random_auth_key", Checks::TrustTunnelClientRandomAuthKey(client_random_auth_key));
        report("client_random_auth_key", Checks::TrustTunnelClientRandomPair(!client_random.isEmpty(), !client_random_auth_key.isEmpty()));
        if (!client_random_auth_key.isEmpty()) {
            const auto sni = !custom_sni.isEmpty() ? custom_sni : !tls->server_name.isEmpty() ? tls->server_name : server;
            report("client_random_auth_key", Checks::TrustTunnelClientRandomAuthKeySni(tls->disable_sni, tls->tls_tricks, sni));
        }
        report("tls", Checks::TrustTunnelTlsConflict(!client_random.isEmpty() || !client_random_auth_key.isEmpty(), !custom_sni.isEmpty(), quic, tls->ech->enabled,
                                                     tls->reality->enabled, tls->disable_sni,
                                                     tls->utls->enabled ? tls->utls->fingerPrint : QString()));
    }
}
