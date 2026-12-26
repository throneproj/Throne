#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <functional>

namespace Configs {
    // Replaces only markers produced by a start build. Never changes route
    // rules or tags and commits nothing on a rejected/cancelled sign-in.
    // The policy callback decides how to authorize (interactive or automatic).
    // Repeated markers for one profile reuse a single authorization.
    QString AuthorizeDefguardEndpoints(QJsonObject &config, const QSet<int> &involvedProfiles,
                                       const std::function<QJsonObject(int, QString &)> &authorize,
                                       const std::function<bool()> &cancelled);
} // namespace Configs
