#pragma once

#include <QJsonObject>
#include <QStringList>

namespace Configs {
    // Specific destinations eligible for automatic routing, in peer order.
    // The WireGuard peer keeps its original AllowedIPs, including default routes.
    QStringList DefguardRouteRanges(const QJsonObject &authorizedEndpoint);
}
