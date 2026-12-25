#include "include/configs/DefguardStart.h"
#include <QCoreApplication>
#include <QJsonArray>

namespace Configs {
    QString AuthorizeDefguardEndpoints(QJsonObject &config, const QSet<int> &involvedProfiles, bool interactive,
                                       const std::function<QJsonObject(int, QString &)> &authorize,
                                       const std::function<bool()> &cancelled) {
        auto endpoints = config.value("endpoints").toArray();
        QSet<int> resolved;
        // Reject duplicates or unrecognized markers before starting any MFA.
        for (const auto &value : endpoints) {
            const auto endpoint = value.toObject();
            if (!endpoint.contains("_throne_defguard_profile"))
                continue;
            const auto id = endpoint.value("_throne_defguard_profile").toInt(-1);
            if (!involvedProfiles.contains(id) || id < 0)
                return QCoreApplication::translate("Defguard", "Unrecognized Defguard endpoint");
            if (resolved.contains(id))
                return QCoreApplication::translate(
                    "Defguard", "A Defguard location is used by multiple paths; use one endpoint per connection");
            resolved.insert(id);
        }
        if (resolved.isEmpty())
            return {};
        if (!interactive || !authorize)
            return QCoreApplication::translate("Defguard", "Defguard requires an interactive sign-in");

        for (qsizetype i = 0; i < endpoints.size(); ++i) {
            auto object = endpoints.at(i).toObject();
            if (!object.contains("_throne_defguard_profile"))
                continue;
            if (cancelled && cancelled())
                return QCoreApplication::translate("Defguard", "Connection cancelled");
            const auto id = object.value("_throne_defguard_profile").toInt();
            QString error;
            const auto authorized = authorize(id, error);
            if (!error.isEmpty())
                return error;
            if (cancelled && cancelled())
                return QCoreApplication::translate("Defguard", "Connection cancelled");
            if (authorized.value("type").toString() != "wireguard" ||
                authorized.value("private_key").toString().isEmpty() ||
                authorized.value("address").toArray().isEmpty() || authorized.value("peers").toArray().isEmpty()) {
                return QCoreApplication::translate("Defguard",
                                                   "Defguard authorization returned an incomplete endpoint");
            }
            object.remove("_throne_defguard_profile");
            // Preserve tag and detour from the routing builder. A control-plane
            // response may only supply the endpoint fields, not rewrite routes.
            for (const auto &key : {"private_key", "address", "mtu", "peers"}) {
                if (authorized.contains(key))
                    object.insert(key, authorized.value(key));
            }
            endpoints.replace(i, object);
        }
        config.insert("endpoints", endpoints);
        return {};
    }
} // namespace Configs
