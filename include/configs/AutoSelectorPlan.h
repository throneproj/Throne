#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <memory>

#include "include/configs/HopPath.h"

namespace Configs
{
    class Profile;
    class autoSelector;

    enum class AutoSelectorSkip
    {
        None = 0,
        Missing,
        MetaType,
        CoreTransitions,
        ExtraCore,
        FullConfig,
        Malformed,
        Tailscale,
        ManagementEndpoint,
        NameFilter,
        CountryFilter,
        ServiceFilter,
        ServiceUnchecked,
        XrayFullChained,
        DirectChained,
        GroupProxy,
    };

    QString AutoSelectorSkipReason(AutoSelectorSkip skip);

    struct AutoSelectorPlan
    {
        // Eligible members, best first, capped at kPoolCap; in priority mode tier by tier, each tier keeping a share.
        QList<int> pool;
        // The members of pool that enter the config, capped at buildLimit the same way.
        QList<int> build;

        // Profiles across every tracked group that still exists, the selector itself excluded.
        int membersInGroups = 0;
        // Tracked groups that no longer exist; they are skipped.
        int missingGroups = 0;
        int eligible = 0;
        int rankedByTest = 0;
        QList<QPair<AutoSelectorSkip, int>> skipped;
        bool truncated = false;
        int poolCapUsed = 0;
        int buildLimitUsed = 0;
        // The caller should run a client-side URL test before building.
        bool needsRanking = false;

        // Priority strategy only. Member id -> index of the first tier it matches, tiers.size() when none.
        QHash<int, int> tierOf;
        // Members of build per tier; the extra last slot counts those matching no tier.
        QList<int> tierBuilt;
        // Eligible members per tier before the caps, laid out like tierBuilt.
        QList<int> tierEligible;

        QString error;
        // error only says that no profile qualifies at the moment.
        bool noMembers = false;

        [[nodiscard]] int skippedCount() const
        {
            int total = 0;
            for (const auto &entry : skipped) total += entry.second;
            return total;
        }
    };

    // Any thread: plans from a normalised copy of ent's settings and never writes ent.
    // outerGid: the started profile's group, whose proxies go around the whole selector; ent's own when negative.
    AutoSelectorPlan PlanAutoSelector(const std::shared_ptr<Profile> &ent, int outerGid = -1);

    // For a selector that routing rules use: every eligible member up to kPoolCap goes into build, best stored result first, as
    // the core looks for the working ones itself. In priority mode each kRulePoolSize in a row keeps a share of every tier.
    AutoSelectorPlan PlanRuleAutoSelector(const std::shared_ptr<Profile> &ent);

    // PlanAutoSelector, then, when the plan needs no sweep, RerankAutoSelectorPool from the plan's read of the members.
    AutoSelectorPlan PlanAndRerankAutoSelector(const std::shared_ptr<Profile> &ent, int outerGid = -1);

    // `stale` = members whose stored result no longer reflects reality; they are re-measured.
    // `working`, when set, receives how many of the other candidates already count as working (see AutoSelectorMemberWorks).
    QList<int> AutoSelectorUnmeasuredCandidates(const std::shared_ptr<Profile> &ent,
                                                const QList<int> &stale = {}, int *working = nullptr);

    // How long `member`'s stored result counts: a success for a day, a failure or a stall for an hour so it gets retested.
    qint64 AutoSelectorResultValiditySecs(const Profile &member);

    // Whether the ranking counts `member` as working: a successful result inside the validity window and under the latency cap.
    bool AutoSelectorMemberWorks(const std::shared_ptr<Profile> &ent, const std::shared_ptr<Profile> &member);

    // Working members a selector needs before it may start while its ranking sweep still runs.
    int AutoSelectorStartQuorum(const std::shared_ptr<Profile> &ent);

    // RerankAutoSelectorPool into `ranked`, then whether the build the new pool takes would drop a member of lastBuilt or add
    // one that works, from the same read of the members.
    bool RerankAutoSelectorPoolBuildChanged(const std::shared_ptr<Profile> &ent, int outerGid, QList<int> *ranked);

    // `untrusted` members rank as untested whatever their stored result says.
    QList<int> RerankAutoSelectorPool(const std::shared_ptr<Profile> &ent, const QList<int> &untrusted = {});

    // Persists plan's pool, ent's own, with `members` moved behind the rest, so the next build tries the others first.
    void DemoteAutoSelectorMembers(const std::shared_ptr<Profile> &ent, const AutoSelectorPlan &plan, const QList<int> &members);

    // The auto selector a started profile runs: the profile itself, or the selector hop of a chain. A build passes its getProfile.
    std::shared_ptr<Profile> RunningSelectorOf(const std::shared_ptr<Profile> &ent, const ProfileGetter &getProfile = {});

    // True when every group the selector tracks is gid: its members are then tested behind that group's front proxy too.
    bool SelectorDrawsOnlyFrom(const std::shared_ptr<Profile> &selectorEnt, int gid);

    // A started selector whose members dial through fixed hops their own tests leave out, so a direct test says nothing about them.
    bool SelectorBehindHops(const std::shared_ptr<Profile> &ent);
}
