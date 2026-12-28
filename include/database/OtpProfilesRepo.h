#pragma once

#include <QList>
#include <QMutex>
#include <map>
#include <memory>

#include "Database.h"
#include "include/database/entities/OtpProfile.h"

namespace Configs {
    class OtpProfilesRepo {
    private:
        Database &db;
        mutable QMutex mutex;
        mutable std::map<int, std::weak_ptr<OtpProfile>> identityMap;

        // The object others already hold for the row, else a new one. Under mutex.
        [[nodiscard]] std::shared_ptr<OtpProfile> otpProfileFromRow(SQLite::Statement &stmt) const;

    public:
        explicit OtpProfilesRepo(Database &database);

        [[nodiscard]] static std::shared_ptr<OtpProfile> NewOtpProfile();

        bool AddOtpProfile(std::shared_ptr<OtpProfile> &profile);

        [[nodiscard]] std::shared_ptr<OtpProfile> GetOtpProfile(int id) const;

        bool DeleteOtpProfile(int id);

        [[nodiscard]] QList<std::shared_ptr<OtpProfile>> GetAllOtpProfiles() const;

        bool Save(const std::shared_ptr<OtpProfile> &profile);

        bool UpdateOtpProfilesOrder(const QList<int> &idsInOrder);
    };
} // namespace Configs
