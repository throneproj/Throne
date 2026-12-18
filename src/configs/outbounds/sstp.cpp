#include "include/configs/outbounds/sstp.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // sing-box listables accept a bare string as well as an array; the editors keep PEM as lines.
        QStringList sstpPem(const QJsonValue& value, const QString& field)
        {
            QStringList lines;
            for (const auto& item : JsonStringList(value, field)) {
                for (const auto& line : item.split('\n', Qt::SkipEmptyParts)) {
                    if (const auto trimmed = line.trimmed(); !trimmed.isEmpty()) lines << trimmed;
                }
            }
            return lines;
        }

        // Import only: an optional value the core would refuse is dropped with a warning; DB loads and clones keep it.
        bool sstpKeep(const QString& field, const QString& value, const Validation::Rule& rule)
        {
            return !ParseDiag::Active() || AcceptOptional(field, rule(value), value);
        }

        bool sstpEmitsEapTls(const sstp& profile)
        {
            return !profile.client_certificate.isEmpty() || !profile.client_key.isEmpty() || !profile.eap_server_name.isEmpty() ||
                   !profile.eap_certificate.isEmpty() || profile.eap_insecure;
        }

        QString sstpInnerTls(const sstp& profile)
        {
            const bool ownVerification = !profile.eap_server_name.isEmpty() || !profile.eap_certificate.isEmpty() || profile.eap_insecure;
            const bool clientCertificate = !profile.client_certificate.isEmpty() || !profile.client_key.isEmpty();
            const auto& tls = *profile.tls;
            const bool outerVerification = tls.insecure || !tls.certificate.isEmpty() || !tls.certificate_sha256.isEmpty() ||
                                           !tls.certificate_public_key_sha256.isEmpty();
            if (!clientCertificate || ownVerification || !outerVerification) return {};
            return QCoreApplication::translate("Validation", "With a client certificate the inner TLS no longer uses the TLS certificate, pin or insecure settings; set its own in Advanced.");
        }

        void sstpWriteFields(const sstp& profile, QJsonObject& object)
        {
            if (!profile.host.isEmpty()) object["host"] = toAceHost(profile.host);
            if (!profile.username.isEmpty()) object["username"] = profile.username;
            if (!profile.password.isEmpty()) object["password"] = profile.password;
            if (!profile.identity.isEmpty()) object["identity"] = profile.identity;
            if (!profile.auth_methods.isEmpty()) object["auth_methods"] = QListStr2QJsonArray(profile.auth_methods);
            if (profile.mppe) object["mppe"] = true;
            if (profile.mtu > 0) object["mtu"] = profile.mtu;
            if (!sstpEmitsEapTls(profile)) return;
            QJsonObject eap;
            if (!profile.eap_server_name.isEmpty()) eap["server_name"] = toAceHost(profile.eap_server_name);
            if (profile.eap_insecure) eap["insecure"] = true;
            if (!profile.eap_certificate.isEmpty()) eap["certificate"] = QListStr2QJsonArray(profile.eap_certificate);
            if (!profile.client_certificate.isEmpty()) eap["client_certificate"] = QListStr2QJsonArray(profile.client_certificate);
            if (!profile.client_key.isEmpty()) eap["client_key"] = QListStr2QJsonArray(profile.client_key);
            object["eap_tls"] = eap;
        }
    }

    namespace Checks {
        // sing-sstp tunnelMTU: from the IPv4 minimum up to what one SSTP packet carries.
        QString SSTPMtu(const QString& text)
        {
            const auto value = text.trimmed();
            if (value.isEmpty() || value == "0") return {};
            return Validation::Int(value, 68, 4087);
        }

        // sing-sstp auth.Config.Validate, client side.
        QString SSTPAuthMethods(const sstp& profile)
        {
            const bool password = !profile.username.isEmpty() || !profile.password.isEmpty();
            const bool certificate = !profile.client_certificate.isEmpty();
            for (const auto& method : profile.auth_methods) {
                if (method == "eap-tls") {
                    if (!certificate) return QCoreApplication::translate("Validation", "EAP-TLS needs a client certificate.");
                } else if (method == "peap") {
                    if (!password && !certificate) return QCoreApplication::translate("Validation", "PEAP needs a username and password or a client certificate.");
                } else if (kSSTPAuthMethods.contains(method) && !password) {
                    return QCoreApplication::translate("Validation", "Methods other than EAP-TLS and PEAP need a username and password.");
                }
            }
            return {};
        }
    }

    bool sstp::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty()) return false;
        const auto type = object["type"].toString();
        if (type != "sstp" && type != "sstp-client") return false;
        outbound::ParseFromJson(object);

        if (object.contains("host")) {
            const auto value = object["host"].toString().trimmed();
            if (sstpKeep("host", value, [](const QString& text) { return Checks::HostHeader(text, false); })) host = value;
        }
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("identity")) identity = object["identity"].toString();
        if (object.contains("auth_methods")) {
            auth_methods.clear();
            for (const auto& item : JsonStringList(object["auth_methods"], "auth_methods")) {
                const auto method = item.trimmed();
                if (sstpKeep("auth_methods", method, Validation::Rules::OneOf(kSSTPAuthMethods, Validation::Empty::Required))) auth_methods << method;
            }
        }
        if (object.contains("mppe")) mppe = object["mppe"].toBool();
        if (object.contains("mtu")) {
            const auto value = object["mtu"].toInt();
            if (sstpKeep("mtu", QString::number(value), Checks::SSTPMtu)) mtu = value;
        }

        const auto eap = object["eap_tls"].toObject();
        if (object["eap_tls"].isObject()) {
            if (eap.contains("server_name")) {
                const auto value = eap["server_name"].toString().trimmed();
                if (sstpKeep("eap_tls.server_name", value, Checks::ServerName)) eap_server_name = value;
            }
            if (eap.contains("insecure")) eap_insecure = eap["insecure"].toBool();
            if (eap.contains("certificate")) eap_certificate = sstpPem(eap["certificate"], "eap_tls.certificate");
            if (eap.contains("client_certificate")) client_certificate = sstpPem(eap["client_certificate"], "eap_tls.client_certificate");
            if (eap.contains("client_key")) client_key = sstpPem(eap["client_key"], "eap_tls.client_key");
        }

        const auto tlsObject = object["tls"].toObject();
        if (object.contains("tls")) tls->ParseFromJson(tlsObject);
        if (!tlsObject["enabled"].toBool()) ParseDiag::Warn("tls", QCoreApplication::translate("Validation", "SSTP always runs over TLS, so TLS was turned on."));
        tls->enabled = true;

        if (ParseDiag::Active()) {
            // An elevated core would read any file it is pointed at, so only inline material is taken.
            QStringList paths;
            const auto collectPaths = [&paths](const QJsonObject& source, const QString& prefix) {
                for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
                    if (it.key().endsWith(QLatin1String("_path")) && !it.value().toString().trimmed().isEmpty()) paths << prefix + it.key();
                }
            };
            collectPaths(tlsObject, QStringLiteral("tls."));
            collectPaths(tlsObject["ech"].toObject(), QStringLiteral("tls.ech."));
            collectPaths(eap, QStringLiteral("eap_tls."));
            if (!paths.isEmpty()) {
                tls->certificate_path.clear();
                tls->client_certificate_path.clear();
                tls->client_key_path.clear();
                tls->ech->config_path.clear();
                ParseDiag::Warn(paths.join(", "), QCoreApplication::translate("Validation", "File paths are not imported; paste the certificate or key into the profile instead."));
            }
        }

        if (object.contains("only_advertised_routes")) only_advertised_routes = object["only_advertised_routes"].toBool();
        if (object.contains("tunnel_dns")) tunnel_dns = object["tunnel_dns"].toString();
        return true;
    }

    QString sstp::ExportToLink()
    {
        return {};
    }

    QJsonObject sstp::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "sstp";
        mergeJsonObjects(object, outbound::ExportToJson());
        sstpWriteFields(*this, object);
        object["tls"] = tls->ExportToJson();
        object["only_advertised_routes"] = only_advertised_routes;
        object["tunnel_dns"] = tunnel_dns;
        return object;
    }

    QJsonObject sstp::ExportIdentity()
    {
        // Accounts on one server share its address; the user name tells them apart.
        auto object = outbound::ExportIdentity();
        if (!username.isEmpty()) object["username"] = username;
        return object;
    }

    BuildResult sstp::Build()
    {
        tls->enabled = true;
        QJsonObject object;
        object["type"] = "sstp-client";
        if (!name.isEmpty()) object["tag"] = name;
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        sstpWriteFields(*this, object);
        const auto tlsResult = tls->Build();
        if (!tlsResult.error.isEmpty()) return {{}, tlsResult.error};
        object["tls"] = tlsResult.object;
        return {object, ""};
    }

    QString sstp::DisplayType()
    {
        return "SSTP";
    }

    bool sstp::IsEndpoint()
    {
        return true;
    }

    bool sstp::SupportsCredentialStrip() const
    {
        return true;
    }

    void sstp::StripCredentials()
    {
        username.clear();
        password.clear();
        client_key.clear();
        tls->client_key.clear();
        tls->client_key_path.clear();
    }

    void sstp::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        const auto report = [&issues](const QString& field, const QString& message, const QString& value = {},
                                      Severity severity = Severity::Error) {
            if (!message.isEmpty()) issues << Validation::Issue{severity, field, message, value};
        };

        report("host", Checks::HostHeader(host, false), host);
        // A client certificate alone signs in through EAP-TLS.
        if (client_certificate.isEmpty()) {
            if (username.isEmpty()) report("username", QCoreApplication::translate("Validation", "Enter the username."));
            if (password.isEmpty()) report("password", QCoreApplication::translate("Validation", "Enter the password."));
        }
        report("auth_methods", Validation::EachItem(auth_methods.join(','), Validation::Split::Comma, Validation::Rules::OneOf(kSSTPAuthMethods)));
        report("auth_methods", Checks::SSTPAuthMethods(*this));
        report("eap_tls.client_certificate", Checks::PemCertificates(client_certificate));
        report("eap_tls.client_key", Checks::PemPrivateKey(client_key));
        report("eap_tls.client_key", Checks::ClientCertificatePair(!client_certificate.isEmpty(), !client_key.isEmpty()));
        report("eap_tls.server_name", Checks::ServerName(eap_server_name), eap_server_name);
        report("eap_tls.certificate", Checks::PemCertificates(eap_certificate));
        const auto mtuText = QString::number(mtu);
        report("mtu", Checks::SSTPMtu(mtuText), mtuText);
        report("eap_tls", sstpInnerTls(*this), {}, Severity::Warning);
    }
}
