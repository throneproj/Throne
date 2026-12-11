#include "include/configs/outbounds/socks.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include <algorithm>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // Build() emits SOCKS5 for anything but 4, which is also the core's default.
        void parseSocksVersion(const QString& text, int& version, bool& socks4a)
        {
            const auto value = text.trimmed().toLower();
            socks4a = value == "4a";
            version = socks4a || value == "4" ? 4 : 5;
            if (!value.isEmpty() && version == 5 && value != "5") {
                ParseDiag::Warn("version", QCoreApplication::translate("Validation", "Unknown SOCKS version, so SOCKS5 was used. Use 4, 4a or 5."), text.trimmed());
            }
        }

        // udp_over_tcp is a bool or {enabled, version}; the core knows versions 1 and 2.
        void parseSocksUot(const QJsonValue& value, bool& enabled, int& version)
        {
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
        QString parseSocksNetwork(const QJsonValue& value)
        {
            QStringList items;
            if (value.isArray()) {
                for (const auto& item : value.toArray()) items << item.toString().trimmed().toLower();
                items.removeAll(QString());
            } else {
                items = Validation::Items(value.toString().toLower(), Validation::Split::Comma);
            }
            if (std::all_of(items.begin(), items.end(), [](const QString& item) { return item == "tcp" || item == "udp"; }))
                return items.contains("tcp") && items.contains("udp") ? QString() : items.value(0);
            ParseDiag::Warn("network", QCoreApplication::translate("Validation", "Unknown network, so both TCP and UDP are used. Use tcp or udp."), items.join(','));
            return {};
        }
    }

    namespace Checks {
        QString SocksAuth(int version, const QString &username, const QString &password)
        {
            if (password.isEmpty()) return {};
            if (version == 4) return QCoreApplication::translate("Validation", "SOCKS4 sends no password, so it is ignored.");
            if (username.isEmpty()) return QCoreApplication::translate("Validation", "Enter a user name too; without one the password is not sent.");
            return {};
        }
    }

    bool socks::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        if (query.hasQueryItem("version"))
        {
            parseSocksVersion(query.queryItemValue("version", QUrl::FullyDecoded), version, socks4a);
        } else
        {
            if (url.scheme() == "socks4" || url.scheme() == "socks4a") version = 4;
            if (url.scheme() == "socks5") version = 5;
            socks4a = url.scheme() == "socks4a";
        }
        
        if (!url.password().isEmpty() || !url.userName().isEmpty()) {
            username = url.userName();
            password = url.password();
            
            // v2rayN base64-encodes "user:pass" into the username; a plain name like "user" is valid base64 too.
            if (password.isEmpty() && !username.isEmpty()) {
                QString decoded = DecodeB64IfValid(username);
                if (decoded.contains(':')) {
                    username = SubStrBefore(decoded, ":");
                    password = SubStrAfter(decoded, ":");
                }
            }
        }

        if (query.hasQueryItem("uot")) uot = query.queryItemValue("uot", QUrl::FullyDecoded) == "true" || query.queryItemValue("uot", QUrl::FullyDecoded).toInt() > 0;
        if (query.hasQueryItem("gateway")) use_gateway = query.queryItemValue("gateway", QUrl::FullyDecoded) == "true" || query.queryItemValue("gateway", QUrl::FullyDecoded).toInt() > 0;
        
        if (server_port == 0) server_port = 1080;

        return !server.isEmpty() || use_gateway;
    }

    bool socks::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "socks") return false;
        outbound::ParseFromJson(object);
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("version")) parseSocksVersion(object["version"].toVariant().toString(), version, socks4a);
        if (object.contains("uot")) uot = object["uot"].toBool();
        if (object.contains("use_gateway")) use_gateway = object["use_gateway"].toBool();
        if (object.contains("udp_over_tcp")) parseSocksUot(object["udp_over_tcp"], uot, uot_version);
        if (object.contains("network")) network = parseSocksNetwork(object["network"]);
        return true;
    }

    bool socks::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "socks5") return false;
        outbound::ParseFromClash(object);
        username = QString::fromStdString(object.username);
        password = QString::fromStdString(object.password);
        // Only an explicit udp: false turns UDP off; see clash::Proxies::has_udp.
        if (!object.udp && object.has_udp) network = "tcp";
        // mihomo wraps the connection in TLS; the core's SOCKS outbound has no TLS options.
        if (object.tls) ParseDiag::Error("tls", QCoreApplication::translate("Validation", "sing-box's SOCKS outbound cannot run over TLS."));
        return true;
    }

    QString socks::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        
        url.setScheme(version != 4 ? "socks5" : socks4a ? "socks4a" : "socks4");
        
        url.setHost(server);
        url.setPort(server_port);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);
        
        if (!username.isEmpty()) url.setUserName(username);
        if (!password.isEmpty()) url.setPassword(password);
        if (uot) query.addQueryItem("uot", "1");
        if (use_gateway) query.addQueryItem("gateway", "1");
        
        mergeUrlQuery(query, outbound::ExportToLink());
        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject socks::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "socks";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (version == 4) object["version"] = socks4a ? "4a" : "4";
        if (uot_version != 0) {
            object["udp_over_tcp"] = QJsonObject{{"enabled", uot}, {"version", uot_version}};
        } else if (uot) {
            object["uot"] = uot;
        }
        if (!network.isEmpty()) object["network"] = network;
        if (use_gateway) object["use_gateway"] = true;
        return object;
    }

    QJsonObject socks::ExportIdentity()
    {
        auto object = outbound::ExportIdentity();
        if (use_gateway) object["use_gateway"] = true;
        return object;
    }

    BuildResult socks::Build()
    {
        QJsonObject object;
        object["type"] = "socks";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (version == 4) object["version"] = socks4a ? "4a" : "4";
        if (uot) object["udp_over_tcp"] = uot_version != 0 ? QJsonValue(QJsonObject{{"enabled", true}, {"version", uot_version}}) : QJsonValue(true);
        if (!network.isEmpty()) object["network"] = network;
        if (use_gateway) object["use_gateway"] = true;
        return {object, ""};
    }

    QString socks::DisplayAddress()
    {
        if (!use_gateway) return outbound::DisplayAddress();
        return QStringLiteral("gateway:") + Int2String(server_port);
    }

    QString socks::DisplayType()
    {
        return "Socks";
    }

    SecurityInfo socks::GetSecurity()
    {
        if (!use_gateway) return outbound::GetSecurity();
        // The gateway is on the local network, so the traffic never crosses the internet.
        SecurityInfo info;
        info.label = QObject::tr("Private");
        info.level = SecurityLevel::Secure;
        return info;
    }

    void socks::Validate(Validation::Issues &issues)
    {
        const auto baseStart = issues.size();
        outbound::Validate(issues);
        // A stored address the core never dials is no reason to refuse the profile.
        if (use_gateway) {
            issues.erase(std::remove_if(issues.begin() + baseStart, issues.end(),
                                        [](const Validation::Issue &issue) { return issue.field == "server"; }),
                         issues.end());
        }
        if (auto message = Checks::SocksAuth(version, username, password); !message.isEmpty())
            issues.append({Validation::Severity::Warning, "password", message});
        static const QStringList networks = {"", "tcp", "udp"};
        if (auto message = Validation::OneOf(network, networks); !message.isEmpty())
            issues.append({Validation::Severity::Error, "network", message, network});
    }
}
