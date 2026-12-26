#pragma once

#include <QHostAddress>
#include <QList>
#include <QPair>
#include <QStringList>

namespace Configs::gen {
    namespace tags {
        constexpr auto tunIn = "tun-in";
        constexpr auto privateRangesRuleSet = "throne-private-ranges";
    }

    using Subnet = QPair<QHostAddress, int>;

    // Sorted, without invalid ranges or those contained in another.
    QList<Subnet> outermostSubnets(const QStringList &cidrs);
    bool overlapsAny(const QList<Subnet> &outermost, const QString &cidr);

    // sing-tun cannot reclaim part of an excluded range. Keep untouched ranges as written.
    QStringList rangesWithout(const QStringList &ranges, const QStringList &holes);
}
