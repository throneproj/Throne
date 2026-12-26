#include "include/configs/DefguardProbes.h"
#include "include/global/Const.hpp"
#include <core/gen/libcore.pb.h>

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QUrl>

namespace Configs {
    DefguardProbe::DefguardProbe(const QJsonObject &endpoint, const QStringList &dnsServers) {
        for (const auto &peer : endpoint.value("peers").toArray()) {
            for (const auto &value : peer.toObject().value("allowed_ips").toArray()) {
                const auto cidr = value.toString();
                const auto subnet = QHostAddress::parseSubnet(cidr);
                if (subnet.second < 0) continue;
                if (subnet.second == 0) split = false;
                networks << cidr;
            }
        }
        for (const auto &server : dnsServers) {
            if (allows(server) && !servers.contains(server)) servers << server;
        }
    }

    bool DefguardProbe::allows(const QString &address) const {
        const QHostAddress ip(address);
        if (ip.isNull() || ip.isLoopback() || ip.isMulticast() || !ip.scopeId().isEmpty() ||
            ip == QHostAddress::AnyIPv4 || ip == QHostAddress::AnyIPv6 || ip == QHostAddress::Broadcast) return false;
        for (const auto &cidr : networks) {
            if (ip.isInSubnet(QHostAddress::parseSubnet(cidr))) return true;
        }
        return false;
    }

    void DefguardProbe::configureLatency(libcore::TestReq &request) const {
        if (!split) return;
        // With no advertised resolver, keep the configured URL (it may be an internal HTTP service).
        request.check_stall = false;
        if (servers.isEmpty()) return;
        request.url = "";
        for (const auto &ip : servers) request.probe_dns_servers.push_back(ip.toStdString());
    }

    QString DefguardProbe::configureSpeed(libcore::SpeedTestRequest &request) const {
        if (!split && !request.simple_download.value_or(false)) return {};
        // A full-tunnel main profile can use the running instance's DNS even
        // when the location does not advertise its own resolver.
        if (!split && servers.isEmpty() && request.outbound_tags.size() == 1 && request.outbound_tags.front() == "proxy") {
            request.outbound_tags.clear();
            return {};
        }
        const auto text = QString::fromStdString(request.simple_download_addr.value_or("")).trimmed();
        const QUrl url(text, QUrl::StrictMode);
        const QHostAddress ip(url.host());
        if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") || url.host().isEmpty() ||
            !url.userInfo().isEmpty() || (split && text == TestConfig::DefaultSimpleDownloadUrl) ||
            (!ip.isNull() && !allows(url.host())) || (ip.isNull() && servers.isEmpty())) {
            return QCoreApplication::translate("Defguard",
                "In Settings, set Simple Download URL to a file reachable through this Defguard location.");
        }
        request.simple_download = true;
        request.simple_download_addr = url.toEncoded().toStdString();
        request.test_download = false;
        request.test_upload = false;
        for (const auto &server : servers) request.probe_dns_servers.push_back(server.toStdString());
        return {};
    }
}
