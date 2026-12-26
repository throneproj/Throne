#pragma once

#include <QJsonObject>
#include <QStringList>

namespace Configs::gen {
    // Carve the selected Defguard subnets out of the generated TUN bypass after authorization.
    void includeDefguardTunRanges(QJsonObject &config, const QStringList &ranges);
}
