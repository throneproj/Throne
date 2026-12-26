#include "include/configs/TunRanges.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>

namespace Configs::gen {
    namespace {
        // Two subnets are nested or apart. False when one is invalid.
        bool subnetsOverlap(const Subnet &lhs, const Subnet &rhs) {
            return lhs.second <= rhs.second ? rhs.first.isInSubnet(lhs) : lhs.first.isInSubnet(rhs);
        }

        // By address, the wider one first where two start alike.
        bool subnetBefore(const Subnet &lhs, const Subnet &rhs) {
            if (lhs.first.protocol() != rhs.first.protocol()) return lhs.first.protocol() < rhs.first.protocol();
            const auto a = lhs.first.toIPv6Address();
            const auto b = rhs.first.toIPv6Address();
            if (const int order = std::memcmp(a.c, b.c, sizeof(a.c)); order != 0) return order < 0;
            return lhs.second < rhs.second;
        }

        // Null when none does. Only the two neighbours of a range can overlap it, so lists of thousands stay cheap.
        const Subnet *findOverlap(const QList<Subnet> &outermost, const Subnet &range) {
            const auto next = std::lower_bound(outermost.cbegin(), outermost.cend(), range, subnetBefore);
            if (next != outermost.cend() && subnetsOverlap(range, *next)) return &*next;
            if (next != outermost.cbegin() && subnetsOverlap(range, *std::prev(next))) return &*std::prev(next);
            return nullptr;
        }

        Subnet upperHalf(const Subnet &range) {
            const int bit = range.second;
            if (range.first.protocol() == QAbstractSocket::IPv4Protocol) return {QHostAddress(range.first.toIPv4Address() | (0x80000000u >> bit)), bit + 1};
            auto address = range.first.toIPv6Address();
            address[bit / 8] |= quint8(0x80 >> (bit % 8));
            return {QHostAddress(address), bit + 1};
        }

        void addAround(QStringList &out, const Subnet &range, const QList<Subnet> &holes) {
            const auto *hole = findOverlap(holes, range);
            if (hole == nullptr) {
                out << range.first.toString() + '/' + QString::number(range.second);
            } else if (hole->second > range.second) {
                addAround(out, {range.first, range.second + 1}, holes);
                addAround(out, upperHalf(range), holes);
            }
        }
    } // namespace

    QList<Subnet> outermostSubnets(const QStringList &cidrs) {
        QList<Subnet> all;
        for (const auto &cidr : cidrs) all << QHostAddress::parseSubnet(cidr);
        std::sort(all.begin(), all.end(), subnetBefore);
        QList<Subnet> outermost;
        for (const auto &subnet : std::as_const(all)) {
            if (subnet.second >= 0 && (outermost.isEmpty() || !subnetsOverlap(outermost.last(), subnet))) outermost << subnet;
        }
        return outermost;
    }

    bool overlapsAny(const QList<Subnet> &outermost, const QString &cidr) {
        return findOverlap(outermost, QHostAddress::parseSubnet(cidr)) != nullptr;
    }

    QStringList rangesWithout(const QStringList &ranges, const QStringList &holes) {
        const auto cuts = outermostSubnets(holes);
        QStringList out;
        for (const auto &cidr : ranges) {
            const auto range = QHostAddress::parseSubnet(cidr);
            if (findOverlap(cuts, range) == nullptr) out << cidr;
            else addAround(out, range, cuts);
        }
        return out;
    }
}
