#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs {
    // Only a local credential reference is serialized. Enrollment tokens,
    // polling tokens, WireGuard private keys and connection PSKs are never
    // part of a share link or an exported profile configuration.
    class defguard : public outbound {
    public:
        QString credentialID;
        QString locationID;
        QString locationName;
        bool ParseFromLink(const QString &) override { return false; }
        bool ParseFromJson(const QJsonObject &) override;
        QString ExportToLink() override { return {}; }
        QJsonObject ExportToJson() override;
        void StripForeignState(Validation::Issues &issues) override;
        BuildResult Build() override;
        QString DisplayType() override { return "Defguard"; }
        QString DisplayAddress() override { return locationName; }
        SecurityInfo GetSecurity() override { return {QObject::tr("Encrypted"), "WireGuard", SecurityLevel::Secure}; }
        bool IsEndpoint() override { return true; }
        bool HasServerEndpoint() override { return false; }
        void SetAddress(QString) override {}
        void SetPort(int) override {}
    };
} // namespace Configs
