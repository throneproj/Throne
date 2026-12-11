#include "include/configs/outbounds/masque.h"

#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/Warp.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        const QStringList masqueHttpVersions = {"0", "2", "3"};

        // The edge Throne's WARP registration hands out; it serves both HTTP/3 and HTTP/2.
        constexpr auto kMasqueWarpEndpoint = "162.159.198.2";
        // WARP gives every device this IPv4 address.
        constexpr auto kMasqueWarpAddress = "172.16.0.2/32";
        // mihomo's h3-l4proxy default, an edge that only proxies TCP.
        constexpr auto kMasqueL4ProxySni = "consumer-masque-proxy.cloudflareclient.com";

        // Without a diagnostics scope (DB loads, clones) a parse keeps every value as it always did.
        bool masqueKeep(const QString& field, const QString& value, const Validation::Rule& rule)
        {
            return !ParseDiag::Active() || AcceptOptional(field, rule(value), value);
        }

        void masqueReport(Validation::Issues& issues, const QString& field, const QString& message, const QString& value = {})
        {
            if (!message.isEmpty()) issues << Validation::Issue{Validation::Severity::Error, field, message, value};
        }

        // Hiddify reads link keys in any case and without '_' or '-', so the same key comes in several spellings.
        QHash<QString, QString> masqueLinkParams(const QUrlQuery& query)
        {
            QHash<QString, QString> params;
            for (const auto& [key, value] : query.queryItems(QUrl::FullyDecoded)) {
                const auto name = key.toLower().remove(u'_').remove(u'-');
                if (!params.contains(name)) params.insert(name, value.trimmed());
            }
            return params;
        }

        // The core takes padded standard base64 of DER; links also carry PEM armour, line breaks, the URL-safe alphabet or no padding.
        QString masqueLinkKey(QString key)
        {
            static const QRegularExpression armour(QStringLiteral("-----(BEGIN|END)[^-]*-----"));
            static const QRegularExpression space(QStringLiteral("\\s+"));
            key.remove(armour).remove(space);
            key.replace(u'-', u'+').replace(u'_', u'/');
            while (key.endsWith(u'=')) key.chop(1);
            if (!key.isEmpty()) key += QString((4 - key.size() % 4) % 4, u'=');
            return key;
        }

        // The sign-in header of a generic MASQUE server, as 3x-ui writes it in place of a WARP key.
        bool masqueSignIn(const QUrlQuery& query)
        {
            for (const auto& text : queryValueDecodings(query, QStringLiteral("headers"), true)) {
                const auto headers = QJsonDocument::fromJson(text.toUtf8()).object();
                for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
                    if (it.key().compare(QLatin1String("authorization"), Qt::CaseInsensitive) == 0) return true;
                }
            }
            return false;
        }
    }

    namespace Checks {
        QString MasqueKey(const QString& text, Validation::Empty empty)
        {
            const QString t = text.trimmed();
            if (t.isEmpty()) return empty == Validation::Empty::Required ? Validation::Required(t) : QString();
            if (t.size() % 4 == 0 && Validation::Base64(t).isEmpty()) return {};
            return QCoreApplication::translate("Validation", "Must be the base64 key from WARP registration (standard base64 with = padding).");
        }
    }

    QStringList masque::HostPrefixed(const QStringList& addresses)
    {
        QStringList result;
        for (const auto& raw : addresses) {
            const auto address = raw.trimmed();
            if (address.isEmpty()) continue;
            if (address.contains('/')) result << address;
            else result << address + (address.contains(':') ? "/128" : "/32");
        }
        return result;
    }

    bool masque::ParseFromLink(const QString& link)
    {
        // Split by hand: a '/' left raw in a base64 key would end QUrl's authority.
        const qsizetype schemeEnd = link.indexOf(QStringLiteral("://"));
        if (schemeEnd < 0) return false;
        const qsizetype start = schemeEnd + 3;
        const qsizetype hash = link.indexOf(u'#', start);
        qsizetype authorityEnd = link.indexOf(u'?', start);
        if (authorityEnd < 0 || (hash >= 0 && hash < authorityEnd)) authorityEnd = hash < 0 ? link.size() : hash;
        const QString authority = link.mid(start, authorityEnd - start);
        const qsizetype at = authority.lastIndexOf(u'@');
        QString hostPort = authority.mid(at + 1);
        if (const qsizetype slash = hostPort.indexOf(u'/'); slash >= 0) hostPort.truncate(slash);
        const QString clean = link.left(start) + hostPort + link.mid(authorityEnd);

        const QUrl url(clean);
        if (!url.isValid()) return false;
        const QUrlQuery query(url.query());
        const auto params = masqueLinkParams(query);
        const auto param = [&params](std::initializer_list<const char*> names) {
            for (const auto* name : names) {
                if (const auto value = params.value(QString::fromLatin1(name)); !value.isEmpty()) return value;
            }
            return QString();
        };
        const auto defaultSni = tls->server_name;
        outbound::ParseFromLink(clean);

        // Hiddify passes the key as a parameter, with its device id in the user info; v2rayNG and MahsaNG put the key there.
        QString key = param({"privatekey", "key"});
        if (key.isEmpty() && at > 0) key = PercentDecodeLenient(authority.left(at)).trimmed();
        if (key.isEmpty()) {
            if (masqueSignIn(query)) {
                ParseDiag::Error("headers", QCoreApplication::translate("Validation", "This link is for a MASQUE server that signs in with a password, such as a 3x-ui panel. That needs a generic MASQUE client, which Throne does not have yet; Throne connects only to Cloudflare WARP."));
            } else {
                ParseDiag::Error("private_key", QCoreApplication::translate("Validation", "The link has no WARP device key. Create a MASQUE profile and use Generate WARP identity instead."));
            }
            return false;
        }
        private_key = masqueLinkKey(key);
        peer_public_key = masqueLinkKey(param({"publickey", "peer", "peerpublickey", "endpointpublickey"}));

        // Hiddify names a device by a host without a dot and puts the edge in a parameter.
        if (const auto endpoint = param({"endpoint", "endpoint6"}); !endpoint.isEmpty()) {
            SplitWarpEndpoint(endpoint, 443, server, server_port);
            server = toAceHost(server);
        } else if (!QHostAddress().setAddress(server) && !server.contains(u'.')) {
            server = QString::fromLatin1(kMasqueWarpEndpoint);
            server_port = 443;
        }
        if (server_port == 0) server_port = 443;

        QStringList addresses;
        for (const auto* name : {"address", "addr", "ip", "ipv4", "localaddress", "addr6", "ipv6addr"}) {
            addresses << params.value(QString::fromLatin1(name)).split(u',', Qt::SkipEmptyParts);
        }
        address = HostPrefixed(addresses);
        address.removeDuplicates();
        if (ParseDiag::Active()) {
            QStringList kept;
            for (const auto& item : std::as_const(address)) {
                if (AcceptOptional("address", Validation::Cidr(item), item)) kept << item;
            }
            address = kept;
        }
        if (address.isEmpty()) address << QString::fromLatin1(kMasqueWarpAddress);
        if (const auto value = param({"mtu"}); !value.isEmpty() && masqueKeep("mtu", value, Validation::Rules::Int(0, 65535))) mtu = value.toInt();

        // h2 or h3 alone pins that carrier, as the source apps do; anything else is HTTP/3 falling back to HTTP/2.
        QString carrier = param({"transport", "vhttp", "alpn"}).toLower();
        if (const auto h2 = param({"h2"}); carrier.isEmpty() && (h2 == "1" || h2.toLower() == "true")) carrier = QStringLiteral("h2");
        static const QRegularExpression listSeparators(QStringLiteral("[,\\s]+"));
        const auto carriers = carrier.split(listSeparators, Qt::SkipEmptyParts);
        if (carriers.contains("h2") && !carriers.contains("h3")) {
            http_version = 2;
            disable_version_fallback = false;
        } else if (carriers.contains("h3") && !carriers.contains("h2")) {
            http_version = 3;
            disable_version_fallback = true;
        }

        // TLS would read peer as the server name and alpn as its own; here they are the edge's key and the carrier.
        tls->ParseFromLink(clean);
        tls->enabled = true;
        tls->alpn.clear();
        const auto sni = param({"sni", "masquesni", "servername"});
        tls->server_name = sni.isEmpty() ? defaultSni : sni;
        if (const auto insecure = param({"masqueinsecure"}); !insecure.isEmpty()) tls->insecure = insecure == "1" || insecure.toLower() == "true";
        // The peer key already pins the edge, and the core refuses a second pin beside it.
        if (const auto pins = param({"pin", "pinnedpeerpublickeysha256", "certificatepublickeysha256"}); !pins.isEmpty() && peer_public_key.isEmpty()) {
            tls->certificate_public_key_sha256 = CertificatePinsFromHex(pins.split(u',', Qt::SkipEmptyParts));
        }

        if (auto keepalive = param({"keepalive", "keepaliveperiod", "udpkeepaliveperiod"}); !keepalive.isEmpty()) {
            // MahsaNG writes seconds.
            if (Validation::ToInt(keepalive)) keepalive += u's';
            if (masqueKeep("keepalive", keepalive, Validation::Rules::Duration())) quic->keep_alive_period = keepalive;
        }
        // MahsaNG's Xray noise goes ahead of the QUIC handshake, as the opener's decoy does.
        if (const auto noise = param({"wnoise"}).toLower(); http_version != 2 && !noise.isEmpty() && noise != "none") dialFields->quic_opener = true;

        QStringList generic;
        if (!params.value("headers").isEmpty()) generic << "headers";
        if (const auto path = params.value("path"); !path.isEmpty() && path != "/") generic << "path";
        if (const auto host = params.value("host"); !host.isEmpty() && host.compare(QLatin1String("cloudflareaccess.com"), Qt::CaseInsensitive) != 0) generic << "host";
        if (!generic.isEmpty()) {
            ParseDiag::Warn(generic.join(", "), QCoreApplication::translate("Validation", "Ignored; Throne opens a WARP tunnel with Cloudflare's own request, without custom headers, host or path."));
        }

        const bool masksOk = ReportXrayOnlyLinkKeys(query, http_version == 2 ? XrayOnlyLinkLayer::Tcp : XrayOnlyLinkLayer::Quic);
        return masksOk && !private_key.isEmpty() && !server.isEmpty();
    }

    bool masque::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "masque") return false;
        outbound::ParseFromJson(object);
        if (object.contains("private_key")) private_key = object["private_key"].toString();
        if (object.contains("peer_public_key")) peer_public_key = object["peer_public_key"].toString();
        // Listable: the core accepts a bare string as well as an array.
        if (object.contains("address")) address = HostPrefixed(JsonStringList(object["address"], "address"));
        if (ParseDiag::Active()) {
            QStringList kept;
            for (const auto& item : std::as_const(address)) {
                if (AcceptOptional("address", Validation::Cidr(item), item)) kept << item;
            }
            address = kept;
        }
        if (object.contains("mtu")) mtu = object["mtu"].toInt();
        if (object.contains("http_version")) {
            const int version = object["http_version"].toInt();
            if (masqueKeep("http_version", QString::number(version), Validation::Rules::OneOf(masqueHttpVersions))) http_version = version;
        }
        if (object.contains("disable_version_fallback")) disable_version_fallback = object["disable_version_fallback"].toBool();
        if (object.contains("tls")) {
            auto tlsObject = object["tls"].toObject();
            tls->ParseFromJson(tlsObject);
            // An absent SNI means the server address (as in sing-box), not the constructor's WARP default.
            if (!tlsObject.contains("server_name")) tls->server_name.clear();
        }
        tls->enabled = true;
        quic->ParseFromJson(object);
        return true;
    }

    bool masque::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "masque") return false;
        const auto defaultSni = tls->server_name;
        outbound::ParseFromClash(object);
        if (server_port == 0) server_port = 443;

        private_key = QString::fromStdString(object.private_key);
        peer_public_key = QString::fromStdString(object.public_key);
        address << HostPrefixed({QString::fromStdString(object.ip), QString::fromStdString(object.ipv6)});
        if (object.mtu > 0) mtu = object.mtu;

        if (!object.sni.empty()) tls->server_name = QString::fromStdString(object.sni);
        tls->insecure = object.skip_cert_verify;
        tls->enabled = true;

        // mihomo never falls back between carriers.
        if (object.network == "h2") {
            http_version = 2;
            disable_version_fallback = false;
        } else {
            http_version = 3;
            disable_version_fallback = true;
        }

        // h3-l4proxy sends one TCP CONNECT per connection to a proxy-only edge; the same WARP device also runs the full tunnel.
        if (object.network == "h3-l4proxy") {
            ParseDiag::Warn("network", QCoreApplication::translate("Validation", "Throne has no TCP-only proxy mode, so this runs as a full MASQUE tunnel, UDP included."),
                            QString::fromStdString(object.network));
            // The proxy mode needs no tunnel address, so the entry may have none.
            if (address.isEmpty()) address << QString::fromLatin1(kMasqueWarpAddress);
            if (tls->server_name.compare(QLatin1String(kMasqueL4ProxySni), Qt::CaseInsensitive) == 0) tls->server_name = defaultSni;
        }
        // The core always opens the tunnel at mihomo's default, https://cloudflareaccess.com.
        if (const auto uri = QString::fromStdString(object.uri).trimmed(); !uri.isEmpty()) {
            const QUrl target(uri);
            const bool standard = target.host().compare(QLatin1String("cloudflareaccess.com"), Qt::CaseInsensitive) == 0 && target.port(443) == 443 &&
                                  (target.path().isEmpty() || target.path() == "/") && !target.hasQuery();
            if (!standard) {
                ParseDiag::Warn("uri", QCoreApplication::translate("Validation", "Throne always opens the tunnel at https://cloudflareaccess.com, so a server that needs this address refuses it."), uri);
            }
        }
        return !private_key.isEmpty();
    }

    void masque::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        masqueReport(issues, "private_key", Checks::MasqueKey(private_key, Validation::Empty::Required));
        masqueReport(issues, "peer_public_key", Checks::MasqueKey(peer_public_key, Validation::Empty::Allowed));
        if (address.isEmpty()) {
            masqueReport(issues, "address", QCoreApplication::translate("Validation", "At least one local address is required, for example 10.0.0.2/32."));
        } else {
            masqueReport(issues, "address", Validation::EachItem(address.join(','), Validation::Split::Comma, Validation::Rules::Cidr()));
        }
        const auto version = QString::number(http_version);
        masqueReport(issues, "http_version", Validation::OneOf(version, masqueHttpVersions), version);
    }

    QString masque::ExportToLink()
    {
        return {};
    }

    QJsonObject masque::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "masque";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!private_key.isEmpty()) object["private_key"] = private_key;
        if (!peer_public_key.isEmpty()) object["peer_public_key"] = peer_public_key;
        if (!address.isEmpty()) object["address"] = QListStr2QJsonArray(address);
        if (mtu > 0) object["mtu"] = mtu;
        if (http_version != 0) object["http_version"] = http_version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        object["tls"] = tls->ExportToJson();
        mergeJsonObjects(object, quic->ExportToJson());
        return object;
    }

    QJsonObject masque::ExportIdentity()
    {
        // WARP identities share one server address; the key is what tells them apart.
        auto object = outbound::ExportIdentity();
        object["private_key"] = private_key;
        return object;
    }

    BuildResult masque::Build()
    {
        if (private_key.isEmpty()) return {{}, QObject::tr("%1: the private key is empty").arg(DisplayTypeAndName())};
        if (address.isEmpty()) return {{}, QObject::tr("%1: no address is set").arg(DisplayTypeAndName())};

        tls->enabled = true;
        QJsonObject object;
        object["type"] = "masque";
        if (!name.isEmpty()) object["tag"] = name;
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        object["private_key"] = private_key;
        if (!peer_public_key.isEmpty()) object["peer_public_key"] = peer_public_key;
        object["address"] = QListStr2QJsonArray(address);
        if (mtu > 0) object["mtu"] = mtu;
        if (http_version != 0) object["http_version"] = http_version;
        if (disable_version_fallback) object["disable_version_fallback"] = true;
        // TLS::Build fails only on REALITY, which is dropped here.
        auto tlsObject = tls->Build().object;
        tlsObject.remove("reality");
        object["tls"] = tlsObject;
        const auto quicResult = quic->Build();
        if (!quicResult.error.isEmpty()) return {{}, quicResult.error};
        mergeJsonObjects(object, quicResult.object);
        return {object, ""};
    }

    QString masque::DisplayType()
    {
        return "MASQUE";
    }

    SecurityInfo masque::GetSecurity()
    {
        // The peer key pins the server certificate, which the core enforces even when insecure is set.
        if (!peer_public_key.isEmpty()) return {QObject::tr("TLS"), {}, SecurityLevel::Secure};
        return SecurityFromTLS({});
    }

    bool masque::IsEndpoint()
    {
        return true;
    }
}
