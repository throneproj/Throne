#include "include/configs/outbounds/ikev2.h"

#include <algorithm>

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        const QStringList kIKEv2Transports = {"udp", "udp_encapsulation", "tcp"};
        const QStringList kIKEv2Auths = {kIKEv2AuthPsk, kIKEv2AuthEapMschapv2, kIKEv2AuthCertificate, kIKEv2AuthEapTls};
        const QStringList kIKEv2PathKeys = {"certificate_path", "client_certificate_path", "client_key_path"};

        enum class IKEv2Algorithm { Cbc, Aead, Integrity, Prf, KeyExchange, KeyExchangeNone, Kem, Esn };

        // sing-ikev2 proposal_parse.go proposalKeywords.
        const QHash<QString, IKEv2Algorithm>& ikev2Keywords()
        {
            using A = IKEv2Algorithm;
            static const QHash<QString, IKEv2Algorithm> keywords = {
                {"aes", A::Cbc}, {"aes128", A::Cbc}, {"aes192", A::Cbc}, {"aes256", A::Cbc},
                {"aes128gcm", A::Aead}, {"aes128gcm16", A::Aead}, {"aes128gcm128", A::Aead},
                {"aes192gcm", A::Aead}, {"aes192gcm16", A::Aead}, {"aes192gcm128", A::Aead},
                {"aes256gcm", A::Aead}, {"aes256gcm16", A::Aead}, {"aes256gcm128", A::Aead},
                {"chacha20poly1305", A::Aead},
                {"sha", A::Integrity}, {"sha1", A::Integrity}, {"sha256", A::Integrity}, {"sha2_256", A::Integrity},
                {"sha384", A::Integrity}, {"sha2_384", A::Integrity}, {"sha512", A::Integrity}, {"sha2_512", A::Integrity},
                {"prfsha1", A::Prf}, {"prfsha256", A::Prf}, {"prfsha384", A::Prf}, {"prfsha512", A::Prf},
                {"none", A::KeyExchangeNone}, {"modpnone", A::KeyExchangeNone},
                {"modp1024", A::KeyExchange}, {"modp2048", A::KeyExchange}, {"modp3072", A::KeyExchange}, {"modp4096", A::KeyExchange},
                {"ecp256", A::KeyExchange}, {"ecp384", A::KeyExchange}, {"ecp521", A::KeyExchange},
                {"curve25519", A::KeyExchange}, {"x25519", A::KeyExchange},
                {"mlkem768", A::Kem}, {"mlkem1024", A::Kem},
                {"noesn", A::Esn},
            };
            return keywords;
        }

        // ke1_ to ke7_ in front of a key exchange method makes it an additional one.
        QString ikev2AdditionalMethod(const QString& token)
        {
            static const QRegularExpression pattern(QStringLiteral("^ke[1-7]_(.+)$"));
            const auto match = pattern.match(token);
            return match.hasMatch() ? match.captured(1) : QString();
        }

        // sing-box listables accept a bare string as well as an array; the editors keep PEM as lines.
        QStringList ikev2Pem(const QJsonValue& value, const QString& field)
        {
            QStringList lines;
            for (const auto& item : JsonStringList(value, field)) {
                for (const auto& line : item.split('\n', Qt::SkipEmptyParts)) {
                    if (const auto trimmed = line.trimmed(); !trimmed.isEmpty()) lines << trimmed;
                }
            }
            return lines;
        }

        QStringList ikev2Items(const QJsonValue& value, const QString& field)
        {
            QStringList items;
            for (const auto& item : JsonStringList(value, field)) {
                if (const auto trimmed = item.trimmed(); !trimmed.isEmpty()) items << trimmed;
            }
            return items;
        }

        // Import only: an optional value the core would refuse is dropped with a warning; DB loads and clones keep it.
        void ikev2ReadChecked(const QJsonObject& object, const QString& key, QString& target, const Validation::Rule& rule)
        {
            if (!object.contains(key)) return;
            const auto value = object[key].toString().trimmed();
            if (!ParseDiag::Active() || AcceptOptional(key, rule(value), value)) target = value;
        }

        void ikev2ReadCheckedInt(const QJsonObject& object, const QString& key, int& target, const Validation::Rule& rule)
        {
            if (!object.contains(key)) return;
            const auto value = object[key].toInt();
            const auto text = QString::number(value);
            if (!ParseDiag::Active() || AcceptOptional(key, rule(text), text)) target = value;
        }

        QString ikev2OptionalPort(const QString& port)
        {
            return port == "0" ? QString() : Validation::Port(port);
        }

        bool ikev2UdpTransport(const QString& transport)
        {
            return transport.isEmpty() || transport == "udp";
        }

        void ikev2WriteCredentials(const ikev2& profile, QJsonObject& object)
        {
            if (profile.auth == kIKEv2AuthPsk) {
                if (!profile.pre_shared_key.isEmpty()) object["pre_shared_key"] = profile.pre_shared_key;
            } else if (profile.auth == kIKEv2AuthEapMschapv2) {
                if (!profile.username.isEmpty()) object["username"] = profile.username;
                if (!profile.password.isEmpty()) object["password"] = profile.password;
            } else if (profile.auth == kIKEv2AuthCertificate) {
                if (!profile.client_certificate.isEmpty()) object["client_certificate"] = QListStr2QJsonArray(profile.client_certificate);
                if (!profile.client_key.isEmpty()) object["client_key"] = QListStr2QJsonArray(profile.client_key);
            } else if (profile.auth == kIKEv2AuthEapTls) {
                // The object's presence alone selects EAP-TLS in the core.
                QJsonObject eap;
                if (!profile.eap_identity.isEmpty()) eap["identity"] = profile.eap_identity;
                if (!profile.eap_server_name.isEmpty()) eap["server_name"] = toAceHost(profile.eap_server_name);
                if (!profile.eap_certificate.isEmpty()) eap["certificate"] = QListStr2QJsonArray(profile.eap_certificate);
                if (!profile.client_certificate.isEmpty()) eap["client_certificate"] = QListStr2QJsonArray(profile.client_certificate);
                if (!profile.client_key.isEmpty()) eap["client_key"] = QListStr2QJsonArray(profile.client_key);
                object["eap_tls"] = eap;
            }
        }

        void ikev2WriteProtocol(const ikev2& profile, QJsonObject& object)
        {
            if (!profile.local_id.isEmpty()) object["local_id"] = profile.local_id;
            if (!profile.remote_id.isEmpty()) object["remote_id"] = profile.remote_id;
            if (!profile.certificate.isEmpty()) object["certificate"] = QListStr2QJsonArray(profile.certificate);
            if (!profile.ike_proposals.isEmpty()) object["ike_proposals"] = QListStr2QJsonArray(profile.ike_proposals);
            if (!profile.esp_proposals.isEmpty()) object["esp_proposals"] = QListStr2QJsonArray(profile.esp_proposals);
            if (!profile.post_quantum.isEmpty()) object["post_quantum"] = profile.post_quantum;
            if (profile.mtu > 0) object["mtu"] = profile.mtu;
            if (!profile.dpd_interval.isEmpty()) object["dpd_interval"] = profile.dpd_interval;
            if (!profile.ike_lifetime.isEmpty()) object["ike_lifetime"] = profile.ike_lifetime;
            if (!profile.child_lifetime.isEmpty()) object["child_lifetime"] = profile.child_lifetime;
        }
    }

    namespace Checks {
        QString IKEv2Proposal(const QString& text, bool ike)
        {
            using A = IKEv2Algorithm;
            bool cbc = false, aead = false, integrity = false, prf = false, keyExchange = false, kem = false, esn = false;
            for (const auto& token : text.trimmed().toLower().split('-')) {
                const auto found = ikev2Keywords().constFind(token);
                if (found == ikev2Keywords().constEnd()) {
                    const auto method = ikev2AdditionalMethod(token);
                    const auto additional = ikev2Keywords().constFind(method);
                    const bool known = additional != ikev2Keywords().constEnd() &&
                                       (*additional == A::KeyExchange || *additional == A::KeyExchangeNone || *additional == A::Kem);
                    if (method.isEmpty() || !known) {
                        return QCoreApplication::translate("Validation", "Unknown algorithm \"%1\".").arg(token);
                    }
                    continue;
                }
                switch (*found) {
                    case A::Cbc: cbc = true; break;
                    case A::Aead: aead = true; break;
                    case A::Integrity: integrity = true; break;
                    case A::Prf: prf = true; break;
                    case A::KeyExchange: keyExchange = true; break;
                    case A::KeyExchangeNone: break;
                    case A::Kem: kem = true; break;
                    case A::Esn: esn = true; break;
                }
            }
            if (!cbc && !aead) return QCoreApplication::translate("Validation", "Add an encryption algorithm, such as aes256gcm16.");
            if (cbc && aead) return QCoreApplication::translate("Validation", "AEAD and non-AEAD encryption algorithms cannot be combined.");
            if (!aead && !integrity) return QCoreApplication::translate("Validation", "Non-AEAD encryption needs an integrity algorithm, such as sha256.");
            if (!ike) return {};
            // An AEAD proposal drops its integrity algorithms, so only an explicit PRF is left to derive from.
            if (!prf && aead) return QCoreApplication::translate("Validation", "Add a PRF, such as prfsha256.");
            if (esn) return QCoreApplication::translate("Validation", "noesn applies only to ESP proposals.");
            if (!keyExchange && !kem) return QCoreApplication::translate("Validation", "Add a key exchange method, such as curve25519.");
            if (kem) return QCoreApplication::translate("Validation", "ML-KEM can only be an additional key exchange here, as in ke1_mlkem768.");
            return {};
        }

        QString IKEv2LegacyProposal(const QString& text)
        {
            static const QStringList legacy = {"sha", "sha1", "prfsha1", "modp1024"};
            for (const auto& token : text.trimmed().toLower().split('-')) {
                const auto method = ikev2AdditionalMethod(token);
                if (legacy.contains(token) || method == "modp1024") {
                    return QCoreApplication::translate("Validation", "%1 is a weak algorithm; use it only for a server that needs it.").arg(token);
                }
            }
            return {};
        }

        // sing-ikev2 parseConfiguredIdentification and validateIdentificationSemantics.
        QString IKEv2Identity(const QString& text)
        {
            const auto value = text.trimmed();
            if (value.isEmpty() || value == "%null") return {};
            const auto printable = [](const QString& data) {
                return !data.isEmpty() && std::all_of(data.cbegin(), data.cend(), [](QChar c) { return c.unicode() >= 0x21 && c.unicode() <= 0x7e; });
            };
            if (value.startsWith("dn:")) {
                const auto message = QCoreApplication::translate("Validation", "Write the distinguished name as attribute=value pairs, as in dn:CN=vpn.example.com, O=Example.");
                static const QStringList types = {"CN", "SN", "SERIALNUMBER", "C", "L", "ST", "STREET", "O", "OU", "T", "TITLE",
                                                  "POSTALCODE", "GN", "GIVENNAME", "DC", "UID", "E", "EMAILADDRESS"};
                static const QRegularExpression oid(QStringLiteral("^\\d+(\\.\\d+)+$"));
                // Attributes end at an unescaped ',' or '+'; only each one's type is checked, as sing-ikev2 parses it.
                QStringList attributes{QString()};
                const auto dn = value.mid(3);
                for (qsizetype i = 0; i < dn.size(); ++i) {
                    if (dn[i] == '\\' && i + 1 < dn.size()) {
                        attributes.last() += dn.mid(i, 2);
                        ++i;
                    } else if (dn[i] == ',' || dn[i] == '+') {
                        attributes << QString();
                    } else {
                        attributes.last() += dn[i];
                    }
                }
                for (const auto& attribute : attributes) {
                    const auto separator = attribute.indexOf('=');
                    if (separator < 0) return message;
                    const auto type = attribute.left(separator).trimmed();
                    if (!types.contains(type.toUpper()) && !oid.match(type).hasMatch()) return message;
                }
                return {};
            }
            if (value.startsWith("@#")) {
                static const QRegularExpression hex(QStringLiteral("^([0-9A-Fa-f]{2})+$"));
                if (!hex.match(value.mid(2)).hasMatch()) return QCoreApplication::translate("Validation", "After @# write the key ID as an even number of hexadecimal digits.");
                return {};
            }
            if (value.startsWith("@@")) {
                if (value.size() == 2) return QCoreApplication::translate("Validation", "Write the identity after @@.");
                return {};
            }
            if (value.startsWith('@')) {
                if (!printable(value.mid(1))) return QCoreApplication::translate("Validation", "Use a domain name of ASCII characters without spaces.");
                return {};
            }
            if (Validation::Ip(value).isEmpty() || value.contains('@')) return {};
            if (!printable(value)) return QCoreApplication::translate("Validation", "Use a domain name of ASCII characters without spaces.");
            return {};
        }

        QString IKEv2PostQuantum(const ikev2& profile)
        {
            if (profile.post_quantum.isEmpty() || profile.ike_proposals.isEmpty()) return {};
            return QCoreApplication::translate("Validation", "Post-quantum key exchange brings its own IKE proposals; clear the IKE proposals or turn it off.");
        }
    }

    int ikev2::DefaultPort(const QString& transport)
    {
        return ikev2UdpTransport(transport) ? 500 : 4500;
    }

    bool ikev2::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty()) return false;
        const auto type = object["type"].toString();
        if (type != "ikev2" && type != "ikev2-client") return false;
        outbound::ParseFromJson(object);
        // An absent port is the transport's default, so the constructor's 500 must not survive a tcp import.
        server_port = object["server_port"].toInt();

        ikev2ReadChecked(object, "transport", transport, [](const QString& value) { return Validation::OneOf(value, kIKEv2Transports); });
        ikev2ReadCheckedInt(object, "nat_traversal_port", nat_traversal_port, ikev2OptionalPort);
        if (object.contains("tcp_fallback")) tcp_fallback = object["tcp_fallback"].toBool();
        ikev2ReadCheckedInt(object, "tcp_fallback_port", tcp_fallback_port, ikev2OptionalPort);
        ikev2ReadChecked(object, "local_id", local_id, Checks::IKEv2Identity);
        ikev2ReadChecked(object, "remote_id", remote_id, Checks::IKEv2Identity);
        if (object.contains("certificate")) certificate = ikev2Pem(object["certificate"], "certificate");

        if (object.contains("pre_shared_key")) pre_shared_key = object["pre_shared_key"].toString();
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("client_certificate")) client_certificate = ikev2Pem(object["client_certificate"], "client_certificate");
        if (object.contains("client_key")) client_key = ikev2Pem(object["client_key"], "client_key");
        const bool topLevelCertificate = !client_certificate.isEmpty() || !client_key.isEmpty() ||
                                         !object["client_certificate_path"].toString().trimmed().isEmpty() ||
                                         !object["client_key_path"].toString().trimmed().isEmpty();
        const bool hasEapTls = object["eap_tls"].isObject();
        const auto eap = object["eap_tls"].toObject();
        if (hasEapTls) {
            if (eap.contains("identity")) eap_identity = eap["identity"].toString().trimmed();
            ikev2ReadChecked(eap, "server_name", eap_server_name, Checks::ServerName);
            if (eap.contains("certificate")) eap_certificate = ikev2Pem(eap["certificate"], "eap_tls.certificate");
            if (eap.contains("client_certificate")) client_certificate = ikev2Pem(eap["client_certificate"], "eap_tls.client_certificate");
            if (eap.contains("client_key")) client_key = ikev2Pem(eap["client_key"], "eap_tls.client_key");
        }

        if (object.contains("ike_proposals")) ike_proposals = ikev2Items(object["ike_proposals"], "ike_proposals");
        if (object.contains("esp_proposals")) esp_proposals = ikev2Items(object["esp_proposals"], "esp_proposals");
        ikev2ReadChecked(object, "post_quantum", post_quantum, [](const QString& value) { return Validation::OneOf(value, {"preferred", "required"}); });
        ikev2ReadCheckedInt(object, "mtu", mtu, [](const QString& value) { return Validation::Int(value, 0, 65535); });
        const auto duration = [](const QString& value) { return Validation::Duration(value); };
        ikev2ReadChecked(object, "dpd_interval", dpd_interval, duration);
        ikev2ReadChecked(object, "ike_lifetime", ike_lifetime, duration);
        ikev2ReadChecked(object, "child_lifetime", child_lifetime, duration);

        // An elevated core would read any file it is pointed at, so only inline material is taken.
        QStringList paths;
        for (const auto& key : kIKEv2PathKeys) {
            if (!object[key].toString().trimmed().isEmpty()) paths << key;
            if (!eap[key].toString().trimmed().isEmpty()) paths << "eap_tls." + key;
        }
        if (!paths.isEmpty()) {
            ParseDiag::Warn(paths.join(", "), QCoreApplication::translate("Validation", "File paths are not imported; paste the certificate or key into the profile instead."));
        }

        if (object.contains("auth")) {
            auth = object["auth"].toString();
        } else {
            QStringList methods;
            if (!pre_shared_key.isEmpty()) methods << kIKEv2AuthPsk;
            if (!username.isEmpty() || !password.isEmpty()) methods << kIKEv2AuthEapMschapv2;
            if (topLevelCertificate) methods << kIKEv2AuthCertificate;
            if (hasEapTls) methods << kIKEv2AuthEapTls;
            if (methods.size() > 1) {
                ParseDiag::Error("auth", QCoreApplication::translate("Validation", "Set only one way to sign in: a pre-shared key, a username and password, a certificate or EAP-TLS."));
            }
            if (!methods.isEmpty()) auth = methods.first();
        }

        if (object.contains("only_advertised_routes")) only_advertised_routes = object["only_advertised_routes"].toBool();
        if (object.contains("tunnel_dns")) tunnel_dns = object["tunnel_dns"].toString();
        return true;
    }

    QString ikev2::ExportToLink()
    {
        return {};
    }

    QJsonObject ikev2::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "ikev2";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!transport.isEmpty()) object["transport"] = transport;
        if (nat_traversal_port > 0) object["nat_traversal_port"] = nat_traversal_port;
        if (tcp_fallback) object["tcp_fallback"] = true;
        if (tcp_fallback_port > 0) object["tcp_fallback_port"] = tcp_fallback_port;
        ikev2WriteCredentials(*this, object);
        ikev2WriteProtocol(*this, object);

        object["auth"] = auth;
        object["only_advertised_routes"] = only_advertised_routes;
        object["tunnel_dns"] = tunnel_dns;
        return object;
    }

    BuildResult ikev2::Build()
    {
        QJsonObject object;
        object["type"] = "ikev2-client";
        if (!name.isEmpty()) object["tag"] = name;
        const auto dial = dialFields->Build();
        if (!dial.error.isEmpty()) return {{}, dial.error};
        mergeJsonObjects(object, dial.object);
        if (!server.isEmpty()) object["server"] = server;
        if (server_port > 0) object["server_port"] = server_port;

        // The core refuses each of these outside its transport; Validate() warns that they are ignored.
        const bool udp = ikev2UdpTransport(transport);
        if (!transport.isEmpty()) object["transport"] = transport;
        if (udp && nat_traversal_port > 0) object["nat_traversal_port"] = nat_traversal_port;
        if (transport != "tcp" && tcp_fallback) {
            object["tcp_fallback"] = true;
            if (tcp_fallback_port > 0) object["tcp_fallback_port"] = tcp_fallback_port;
        }
        ikev2WriteCredentials(*this, object);
        ikev2WriteProtocol(*this, object);
        return {object, ""};
    }

    QString ikev2::DisplayAddress()
    {
        return ::DisplayAddress(server, server_port > 0 ? server_port : DefaultPort(transport));
    }

    QString ikev2::DisplayType()
    {
        return "IKEv2";
    }

    SecurityInfo ikev2::GetSecurity()
    {
        for (const auto& proposal : ike_proposals + esp_proposals) {
            if (!Checks::IKEv2LegacyProposal(proposal).isEmpty()) return {QObject::tr("Weak Cipher"), {}, SecurityLevel::Weak};
        }
        return {QObject::tr("IPsec"), {}, SecurityLevel::Secure};
    }

    bool ikev2::IsEndpoint()
    {
        return true;
    }

    bool ikev2::SupportsCredentialStrip() const
    {
        return true;
    }

    void ikev2::StripCredentials()
    {
        pre_shared_key.clear();
        username.clear();
        password.clear();
        client_key.clear();
    }

    void ikev2::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        const auto report = [&issues](const QString& field, const QString& message, const QString& value = {},
                                      Severity severity = Severity::Error) {
            if (!message.isEmpty()) issues << Validation::Issue{severity, field, message, value};
        };
        const auto missing = [&report](const QString& field, bool empty, const char* message) {
            if (empty) report(field, QCoreApplication::translate("Validation", message));
        };

        report("transport", Validation::OneOf(transport, kIKEv2Transports), transport);
        report("auth", Validation::OneOf(auth, kIKEv2Auths, Validation::Empty::Required), auth);
        if (auth == kIKEv2AuthPsk) {
            missing("pre_shared_key", pre_shared_key.isEmpty(), QT_TRANSLATE_NOOP("Validation", "Enter the pre-shared key."));
        } else if (auth == kIKEv2AuthEapMschapv2) {
            missing("username", username.isEmpty(), QT_TRANSLATE_NOOP("Validation", "Enter the username."));
            missing("password", password.isEmpty(), QT_TRANSLATE_NOOP("Validation", "Enter the password."));
        } else if (auth == kIKEv2AuthCertificate || auth == kIKEv2AuthEapTls) {
            const QString prefix = auth == kIKEv2AuthEapTls ? "eap_tls." : "";
            missing(prefix + "client_certificate", client_certificate.isEmpty(), QT_TRANSLATE_NOOP("Validation", "Add the client certificate."));
            missing(prefix + "client_key", client_key.isEmpty(), QT_TRANSLATE_NOOP("Validation", "Add the client key."));
            report(prefix + "client_certificate", Checks::PemCertificates(client_certificate));
            report(prefix + "client_key", Checks::PemPrivateKey(client_key));
            if (auth == kIKEv2AuthEapTls) report("eap_tls.certificate", Checks::PemCertificates(eap_certificate));
        }
        report("certificate", Checks::PemCertificates(certificate));
        report("eap_tls.server_name", Checks::ServerName(eap_server_name), eap_server_name);
        report("local_id", Checks::IKEv2Identity(local_id), local_id);
        report("remote_id", Checks::IKEv2Identity(remote_id), remote_id);

        if (nat_traversal_port != 0) {
            report("nat_traversal_port", ikev2OptionalPort(QString::number(nat_traversal_port)), QString::number(nat_traversal_port));
            if (!ikev2UdpTransport(transport)) {
                report("nat_traversal_port", QCoreApplication::translate("Validation", "Only the UDP transport uses this port, so it is ignored."), {}, Severity::Warning);
            }
        }
        if (tcp_fallback_port != 0) {
            report("tcp_fallback_port", ikev2OptionalPort(QString::number(tcp_fallback_port)), QString::number(tcp_fallback_port));
        }
        if (tcp_fallback && transport == "tcp") {
            report("tcp_fallback", QCoreApplication::translate("Validation", "The TCP transport has nothing to fall back from, so this is ignored."), {}, Severity::Warning);
        } else if (!tcp_fallback && tcp_fallback_port != 0) {
            report("tcp_fallback_port", QCoreApplication::translate("Validation", "Only TCP fallback uses this port, so it is ignored."), {}, Severity::Warning);
        }

        const auto proposals = [&report](const QString& field, const QStringList& list, bool ike) {
            for (const auto& proposal : list) {
                if (const auto message = Checks::IKEv2Proposal(proposal, ike); !message.isEmpty()) {
                    report(field, message, proposal);
                    break;
                }
            }
            for (const auto& proposal : list) {
                if (const auto message = Checks::IKEv2LegacyProposal(proposal); !message.isEmpty()) {
                    report(field, message, proposal, Severity::Warning);
                    break;
                }
            }
        };
        proposals("ike_proposals", ike_proposals, true);
        proposals("esp_proposals", esp_proposals, false);
        report("post_quantum", Validation::OneOf(post_quantum, {"preferred", "required"}), post_quantum);
        report("post_quantum", Checks::IKEv2PostQuantum(*this), post_quantum);
        report("mtu", Validation::Int(QString::number(mtu), 0, 65535), QString::number(mtu));
        report("dpd_interval", Validation::Duration(dpd_interval), dpd_interval);
        report("ike_lifetime", Validation::Duration(ike_lifetime), ike_lifetime);
        report("child_lifetime", Validation::Duration(child_lifetime), child_lifetime);
    }
}
