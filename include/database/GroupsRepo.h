#pragma once

#include "Database.h"
#include "include/database/entities/Group.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>

namespace Configs {
    enum class HopRole { Front, Landing };

    struct HopReference {
        int groupId = -1;
        QString groupName;
        HopRole role = HopRole::Front;
        int profileId = -1;
    };

    void LogClearedHops(const QList<HopReference>& hops);

    // Profiles that leave groups, join one, or both, and what groups lose with deleted rows.
    struct MemberChange {
        QList<int> leaving;
        // The groups leaving are in.
        QSet<int> sources;
        // For a delete: the front and landing proxies their groups lose with it.
        QList<HopReference> hops;
        // Id and name of the groups writeRows took their routing override from, and of those it stopped from importing one.
        QMap<int, QString> unrouted;
        QMap<int, QString> notImporting;
        // The group joining go to, at the end.
        int target = -1;
        QList<int> joining;
    };

    class GroupsRepo {
    private:
        Database& db;
        mutable std::mutex mutex;
        // Every group, once loaded.
        mutable std::map<int, std::shared_ptr<Group>> memMap;
        mutable bool loaded = false;
        // Deleted ids: never reused, so Save refuses them for the rest of the process.
        QSet<int> tombstones;
        std::atomic<quint64> revision{0};

        // Throws; for a transaction's body.
        void writeRow(Group& group, int id) const;
        
        // The groups memMap lacks. All at once: their lists are checked against the profiles there are.
        void load() const;

        void createTables() const;
    public:
        explicit GroupsRepo(Database& database);
        
        // Not saved yet: id stays -1 until AddGroup.
        [[nodiscard]] static std::shared_ptr<Group> NewGroup();
        
        // At the end of the tab order. False when it could not be stored; its id is still -1 then.
        bool AddGroup(std::shared_ptr<Group>& group);
        
        std::shared_ptr<Group> GetGroup(int id) const;
        
        // Resolves SettingsRepo::current_group.
        std::shared_ptr<Group> CurrentGroup() const;
        
        // Deletes the tab-order row, the group and its profiles (listed or not) in one transaction, and forgets them all.
        // Other groups lose those profiles as front or landing proxy with it. False when the deletion failed and nothing changed.
        bool DeleteGroup(int id);
        
        QList<int> GetAllGroupIds() const;
        
        // Every group once; one without a stored place comes last.
        QList<int> GetGroupsTabOrder() const;
        
        // Deleted groups are left out, groups the order lacks go last. False when it could not be stored.
        bool SetGroupsTabOrder(const QList<int>& order);
        
        // False for id < 0, for a deleted id, which is not written back, and when it could not be stored.
        bool Save(const std::shared_ptr<Group>& group);

        // Save for the view fields alone: column widths and visibility, show_services and scroll_last_profile.
        bool SaveView(const std::shared_ptr<Group>& group);

        // With the calling repo's lock held. Memory changes only after the commit, then whenStored runs under this repo's lock; writeRows throws to give up.
        bool ChangeMembers(const std::string& op, MemberChange& change, const std::function<void()>& writeRows,
                           const std::function<void()>& whenStored = {});

        // Groups whose front or landing proxy is one of profileIds; exceptGroup (a group being deleted) is left out.
        QList<HopReference> HopReferences(const QSet<int>& profileIds, int exceptGroup = -1) const;

        // Exit countries from earlier IP tests, keyed by profile content digest: the country filter's memory of
        // profiles it already removed, so a refresh does not import and test them again.
        QHash<QByteArray, QString> CountryVerdicts(int gid) const;

        void SetCountryVerdicts(int gid, const QHash<QByteArray, QString>& verdicts) const;

        // After a restore: the next access also loads the groups that came with it.
        void NoteRestored();

        // Any thread; moves with every write, view-only ones such as column widths included.
        quint64 Revision() const { return revision.load(); }
    };

    class Profile;

    // Keep sorted groups sorted from a background queue, one sort at a time; callable from any thread.
    // The main window gets GroupOrderChanged for each group whose order moved, and for every full sort.

    // For changes that can move any row.
    void ResortLater(int gid);

    // For a few changed rows; only groups whose sort reads `input` are queued.
    void RepositionLater(const QHash<int, QList<int>>& changedByGroup, SortInput input);
    void RepositionLater(const QList<std::shared_ptr<Profile>>& profiles, SortInput input);
}
