#include "include/configs/outbounds/defguard.h"
#include "include/global/RunningProfiles.hpp"
#include "include/global/VpnCredentialOverride.hpp"

namespace Configs {
    bool defguard::ParseFromJson(const QJsonObject &object) {
        if (object.value("type").toString() != "defguard")
            return false;
        outbound::ParseFromJson(object);
        credentialID = object.value("credential_id").toString();
        locationID = object.value("location_id").toString();
        locationName = object.value("location_name").toString();
        return !credentialID.isEmpty() && !locationID.isEmpty();
    }

    QJsonObject defguard::ExportToJson() {
        auto object = outbound::ExportToJson();
        object["type"] = "defguard";
        object["credential_id"] = credentialID;
        object["location_id"] = locationID;
        object["location_name"] = locationName;
        return object;
    }

    void defguard::StripForeignState(Validation::Issues &issues) {
        // Used by remote edits and untrusted restores as well as subscription imports.
        credentialID.clear();
        locationID.clear();
        locationName.clear();
        issues << Validation::Issue{Validation::Severity::Error, "credential_id",
                                    QCoreApplication::translate("Validation", "Select a local Defguard device in Throne."), {}};
    }

    BuildResult defguard::Build() {
        if (BuildingStart() && !BuildingTestConfig() && profile_id >= 0 && !credentialID.isEmpty() &&
            !locationID.isEmpty()) {
            // Internal start-only marker, replaced by the engine before submitting config.
            return {QJsonObject{{"type", "wireguard"},
                                {"_throne_defguard_profile", profile_id},
                                {"domain_resolver", QJsonObject{{"server", "dns-direct"}}}},
                    {}};
        }
        return {{},
                QObject::tr("Defguard requires interactive authorization before connecting. Session keys cannot be "
                            "exported or used for background tests.")};
    }
} // namespace Configs
