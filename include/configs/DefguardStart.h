#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <functional>

namespace Configs {
    // Replaces only markers produced by a start build. Never changes route
    // rules or tags and commits nothing on a rejected/cancelled sign-in.
    // Returns an error for noninteractive starts or duplicated endpoint paths.
    QString AuthorizeDefguardEndpoints(QJsonObject &config, const QSet<int> &involvedProfiles, bool interactive,
                                       const std::function<QJsonObject(int, QString &)> &authorize,
                                       const std::function<bool()> &cancelled);
} // namespace Configs
