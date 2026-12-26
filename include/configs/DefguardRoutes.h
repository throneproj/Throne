#pragma once

#include "include/configs/RouteRuleOrigin.h"
#include <QJsonObject>
#include <QStringList>

namespace Configs {
    // Called once, after all Defguard endpoints have been authorized. Only the
    // generated config and its parallel list of rule origins are modified.
    void ApplyDefguardRoutes(QJsonObject &config, QList<RouteRuleOrigin> &origins, const QStringList &defguardTags);
} // namespace Configs
