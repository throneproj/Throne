#pragma once

#include <QJsonObject>
#include <QStringList>

namespace Configs {
    class Database;

    // One device can serve several profiles. Only the UUID goes into their outbound JSON.
    class DefguardDevicesRepo {
    public:
        explicit DefguardDevicesRepo(Database &database);
        [[nodiscard]] QStringList Ids() const;
        [[nodiscard]] QJsonObject Load(const QString &id) const;
        [[nodiscard]] bool Forget(const QString &id);

        // Replace both copies only after verifying the response and committing the row.
        enum class Update { Refresh, PendingActivation, Activated, RequireMfa };
        [[nodiscard]] QString Apply(const QString &id, QJsonObject &device, const QJsonObject &response,
                                    Update update = Update::Refresh);
        // False leaves the migration pending for the next start.
        [[nodiscard]] bool MigrateLegacy(const QString &directory, bool referencedOnly);

    private:
        Database &db;
    };
} // namespace Configs
