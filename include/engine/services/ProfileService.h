#pragma once

#include <memory>
#include <optional>

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include "include/engine/services/ServiceTypes.h"
#include "include/engine/EngineTypes.h"

namespace Configs {
    class Profile;
}

namespace Engine::ProfileService {
    // Main thread. Why Delete would refuse now (an editor holds one of them).
    std::optional<ServiceError> CheckDelete(const QList<int> &profileIds);

    struct DeleteOptions {
        // The window's delete: a running profile among them is stopped first, as it always was there.
        bool stopRunning = false;
        bool interactive = true;
    };

    // Main thread. A running profile among them is stopped first with options.stopRunning, and refused ("busy") without it.
    // Deletes them, resets the front/landing proxies that pointed at them, notes a Profile restart when the running config
    // used one, and emits SubscriptionGroupChanged per affected group (auto-selector pruning) and ProfilesRemoved.
    std::optional<ServiceError> Delete(const QList<int> &profileIds, int *deleted = nullptr, const DeleteOptions &options = {});

    // Main thread. Adds a profile the window built (the editor, a tuned copy) at the end of groupId, which must exist; emits
    // ProfilesChanged. Subscription targets are not refused here: only the import paths refuse them.
    std::optional<ServiceError> Add(const std::shared_ptr<Configs::Profile> &profile, int groupId);

    // Main thread. Swaps an edited CloneProfile copy into its profile; group, traffic and selector records stay, results of another server go.
    std::optional<ServiceError> Commit(const std::shared_ptr<Configs::Profile> &draft);

    // Main thread. Saves edited live profiles and returns the first failure (not_found, internal); the others are still saved.
    std::optional<ServiceError> Save(const QList<std::shared_ptr<Configs::Profile>> &profiles);

    // Main thread. Deletes those of profileIds that are still unavailable; the running profile and one open in an editor stay.
    // Returns how many it deleted. Emits no SubscriptionGroupChanged, which would restart a running auto selector.
    int RemoveUnavailable(const QList<int> &profileIds);

    // Main thread. Refuses a target ImportService::CheckTarget refuses, profiles open in an editor, or a source or target group
    // whose subscription is updating ("busy"). Notes a Group restart if the running config uses a moved profile; emits
    // SubscriptionGroupChanged per source group, ProfilesChanged and GroupsChanged.
    std::optional<ServiceError> MoveToGroup(const QList<int> &profileIds, int targetGid, int *moved = nullptr);

    // Main thread. Clears all results, or only kind when supplied; *groupIds gets the affected groups.
    int ClearTestResults(const QList<int> &profileIds, QList<int> *groupIds = nullptr,
                         std::optional<TestKind> kind = std::nullopt);

    struct ProfileConfig {
        QString type;
        QString name;
        // Exactly what throne.db keeps.
        QJsonObject outbound;
        // Empty for a type without a share link.
        QString link;
        // Why only the window may edit it; empty when the API may.
        QString notEditable;
    };

    // Main thread. nullopt for an unknown profile.
    std::optional<ProfileConfig> ReadConfig(int profileId);

    // Main thread. Why ApplyConfig would refuse the profile itself: unknown, editable only in the window, or open in its editor.
    std::optional<ServiceError> CheckConfigEdit(int profileId);

    // Exactly one is set.
    struct ConfigInput {
        std::optional<QJsonObject> outbound;
        std::optional<QString> link;
    };

    struct ConfigApplied {
        // "field: message" lines of the issues that do not block.
        QStringList warnings;
    };

    // Main thread, with no start, stop or test in flight. Parses the input as a new outbound of the profile's own type and
    // checks it like an import; only then swaps it into the live profile, as Commit does.
    std::optional<ServiceError> ApplyConfig(int profileId, const ConfigInput &input, ConfigApplied *applied);
} // namespace Engine::ProfileService
