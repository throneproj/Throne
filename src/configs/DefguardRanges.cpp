#include "include/configs/DefguardRanges.h"

#include <QHostAddress>
#include <QJsonArray>

namespace Configs {
    namespace {
        bool excludedRange(const QPair<QHostAddress, int> &range) {
            static const QPair<QHostAddress, int> excluded[] = {
                QHostAddress::parseSubnet("0.0.0.0/8"),
                QHostAddress::parseSubnet("127.0.0.0/8"),
                QHostAddress::parseSubnet("224.0.0.0/4"),
                QHostAddress::parseSubnet("255.255.255.255/32"),
                QHostAddress::parseSubnet("::/127"), // Unspecified and loopback.
                QHostAddress::parseSubnet("::ffff:0:0/96"), // IPv4-mapped addresses.
                QHostAddress::parseSubnet("ff00::/8"),
            };
            // A broad prefix can contain a protected block even when its base is unicast.
            // This also rejects full tunnels expressed as two /1 routes.
            for (const auto &block : excluded) {
                if (range.first.protocol() != block.first.protocol()) continue;
                if (range.first.isInSubnet(block) || block.first.isInSubnet(range)) return true;
            }
            return false;
        }
    } // namespace

    QStringList DefguardRouteRanges(const QJsonObject &authorizedEndpoint) {
        if (authorizedEndpoint.value("type") != "wireguard") return {};
        QStringList result;
        for (const auto &peer : authorizedEndpoint.value("peers").toArray()) {
            for (const auto &value : peer.toObject().value("allowed_ips").toArray()) {
                const auto cidr = value.toString();
                const auto slash = cidr.indexOf(u'/');
                if (slash <= 0 || cidr.contains(u'%')) continue;

                // Qt also accepts shorthand IPv4 addresses and dotted masks. WireGuard expects CIDR.
                const auto host = cidr.left(slash);
                const QHostAddress address(host);
                if (address.isNull() || host != host.trimmed() ||
                    (address.protocol() == QAbstractSocket::IPv4Protocol && address.toString() != host)) continue;
                const auto range = QHostAddress::parseSubnet(cidr);
                if (range.second <= 0 || cidr.mid(slash + 1) != QString::number(range.second) || excludedRange(range)) continue;
                result << range.first.toString() + u'/' + QString::number(range.second);
            }
        }
        result.removeDuplicates();
        return result;
    }
} // namespace Configs
