#include "include/stats/autoselector/AutoSelectorMonitor.hpp"

#include "include/api/RPC.h"
#include "include/database/DatabaseManager.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/outbounds/autoselector.h"
#include "include/database/entities/Profile.h"
#include "include/stats/StatsSink.hpp"

#include <QDateTime>
#include <QThread>

#include <algorithm>

namespace Stats
{
    AutoSelectorMonitor *autoSelectorMonitor = new AutoSelectorMonitor;

    namespace
    {
        constexpr int kPollIntervalMs = 2000;

        QString elapsedText(qint64 sinceMs)
        {
            if (sinceMs <= 0) return QObject::tr("never");
            const auto secs = (QDateTime::currentMSecsSinceEpoch() - sinceMs) / 1000;
            if (secs < 60) return QObject::tr("%1s ago").arg(secs);
            if (secs < 3600) return QObject::tr("%1m ago").arg(secs / 60);
            return QObject::tr("%1h ago").arg(secs / 3600);
        }

        // On a worker: a stuck core holds the call for its whole timeout. done runs on the UI thread, with no error on success.
        void autoSelectorAction(const QString &tag, const QString &action, const QString &member,
                                const std::function<void(const QString &error)> &done)
        {
            runOnNewThread([=] {
                bool ok = false;
                auto error = API::defaultClient->AutoSelectorAction(&ok, tag, action, member);
                if (!ok) error = QObject::tr("Could not reach the core.");
                runOnUiThread([=] { done(error); });
            });
        }

        AutoSelectorView readStatus(const AutoSelectorView &last, const QHash<QString, int> &tagToProfile, const QHash<QString, QString> &tagToName,
                                    const libcore::AutoSelectorStatus &status, qint64 now)
        {
            AutoSelectorView next;
            next.valid = true;
            next.groupTag = last.groupTag;
            next.profileID = last.profileID;
            next.name = last.name;
            next.forRule = last.forRule;
            next.upstream = last.upstream;
            next.tierLabels = last.tierLabels;
            next.phase = QString::fromStdString(status.phase.value());
            next.selectedTag = QString::fromStdString(status.selected.value());
            next.pinnedTag = QString::fromStdString(status.pinned.value());
            next.balance = status.balance.value();
            next.balanceMode = QString::fromStdString(status.balance_mode.value());
            next.suspended = status.suspended.value();
            next.suspendedSinceMs = status.suspended_since_ms.value();
            next.membersTotal = status.members_total.value();
            next.membersProbed = status.members_probed.value();
            next.membersAlive = status.members_alive.value();
            next.membersQualified = status.members_qualified.value();
            next.membersCooldown = status.members_cooldown.value();
            next.probesInFlight = status.probes_in_flight.value();
            next.roundsCompleted = status.rounds_completed.value();
            next.lastRoundMs = status.last_round_ms.value();
            next.nextRoundMs = status.next_round_ms.value();
            next.lastSwitchMs = status.last_switch_ms.value();
            next.lastSwitchReason = QString::fromStdString(status.last_switch_reason.value());
            next.strategy = QString::fromStdString(status.strategy.value());
            next.failbackChecks = status.failback_checks.value();
            next.failbackDelayMs = status.failback_delay_ms.value();
            next.passive = status.passive.value();
            next.sitesRemembered = status.sites_remembered.value();
            next.updatedAtMs = now;

            QHash<QString, qint64> stalledSince;
            for (const auto &member : last.members) {
                if (member.isStalled()) stalledSince.insert(member.tag, member.stalledSinceMs);
            }
            for (const auto &member : status.members) {
                AutoSelectorMemberView entry;
                entry.tag = QString::fromStdString(member.tag.value());
                entry.profileID = tagToProfile.value(entry.tag, -1);
                entry.name = tagToName.value(entry.tag);
                entry.rank = member.rank.value();
                entry.state = QString::fromStdString(member.state.value());
                entry.selected = member.selected.value();
                entry.selectedUDP = member.selected_udp.value();
                entry.qualified = member.qualified.value();
                entry.active = member.active.value();
                entry.averageMs = member.average_ms.value();
                entry.deviationMs = member.deviation_ms.value();
                entry.minMs = member.min_ms.value();
                entry.maxMs = member.max_ms.value();
                entry.samples = member.samples.value();
                entry.failures = member.failures.value();
                entry.probes = member.probes.value();
                entry.dialTotal = member.dial_total.value();
                entry.dialFail = member.dial_fail.value();
                entry.lastOKms = member.last_ok_ms.value();
                entry.lastProbeMs = member.last_probe_ms.value();
                entry.cooldownUntilMs = member.cooldown_until_ms.value();
                entry.lastError = QString::fromStdString(member.last_error.value());
                entry.priority = member.priority.value();
                entry.streak = member.streak.value();
                entry.lastFailureMs = member.last_failure_ms.value();
                entry.firstByteMs = member.first_byte_ms.value();
                entry.passiveAnswered = member.passive_answered.value();
                entry.passiveFailed = member.passive_failed.value();
                entry.recentAnswered = member.recent_answered.value();
                entry.recentFailed = member.recent_failed.value();
                entry.suspectUntilMs = member.suspect_until_ms.value();
                entry.pinned = !next.pinnedTag.isEmpty() && entry.tag == next.pinnedTag;
                if (entry.selected) {
                    next.selectedName = entry.name;
                    next.selectedProfileID = entry.profileID;
                }
                if (entry.pinned) next.pinnedName = entry.name;
                if (entry.isStalled()) entry.stalledSinceMs = stalledSince.value(entry.tag, now);
                next.members.append(entry);
            }
            return next;
        }
    }

    QString AutoSelectorView::summary() const
    {
        if (!valid) return {};
        if (forRule && membersTotal == 0) {
            return QObject::tr("\"%1\" has no usable profile, so the routing rules that use it block their traffic").arg(name);
        }
        if (suspended && upstream) {
            return QObject::tr("Auto selector paused — no network connection, or the chain hops in front of it are down (%1 profiles held)")
                .arg(membersTotal);
        }
        if (suspended) {
            return QObject::tr("Auto selector paused — no network connection (%1 profiles held)")
                .arg(membersTotal);
        }
        if (phase == "starting" || (phase == "probing" && membersProbed == 0)) {
            return QObject::tr("Auto selector starting — checking %1 profiles").arg(membersTotal);
        }
        if (phase == "probing") {
            return QObject::tr("Auto selector checking profiles (%1/%2 measured)")
                .arg(membersProbed)
                .arg(membersTotal);
        }
        if (phase == "idle") {
            return QObject::tr("\"%1\" is idle — checks resume with the next connection").arg(name);
        }
        if (phase == "searching") {
            return QObject::tr("\"%1\" is looking for a working profile among %2").arg(name, QString::number(membersTotal));
        }
        if (membersAlive == 0) {
            return QObject::tr("Auto selector — no working profile out of %1, still checking")
                .arg(membersTotal);
        }
        const auto picked = selectedName.isEmpty() ? selectedTag : selectedName;
        QString base;
        if (forRule) {
            base = QObject::tr("\"%1\" is on %2 (%3 working)").arg(name, picked, QString::number(membersAlive));
        } else if (const int tier = selectedPriority(); prioritized() && tier >= 0) {
            base = QObject::tr("Auto selector on %1, tier %2 (%3 of %4 working)")
                       .arg(picked, QString::number(tier + 1), QString::number(membersAlive), QString::number(membersTotal));
        } else {
            base = QObject::tr("Auto selector on %1 (%2 of %3 working)")
                       .arg(picked, QString::number(membersAlive), QString::number(membersTotal));
        }
        if (lastSwitchMs > 0) base += QObject::tr(", switched %1").arg(elapsedText(lastSwitchMs));
        return base;
    }

    QString AutoSelectorView::tierLabel(int priority) const
    {
        if (priority >= 0 && priority < tierLabels.size()) return tierLabels[priority];
        return QObject::tr("tier %1").arg(priority + 1);
    }

    int AutoSelectorView::selectedPriority() const
    {
        for (const auto &member : members) {
            if (member.selected) return member.priority;
        }
        return -1;
    }

    QString AutoSelectorView::detail() const
    {
        if (!valid) return {};
        QStringList parts;
        if (membersProbed > 0) {
            parts << QObject::tr("%1 working").arg(membersAlive);
            if (membersCooldown > 0) parts << QObject::tr("%1 cooling down").arg(membersCooldown);
            int suspect = 0;
            int stalled = 0;
            for (const auto &member : members) {
                suspect += member.isSuspect() ? 1 : 0;
                stalled += member.isStalled() ? 1 : 0;
            }
            if (suspect > 0) parts << QObject::tr("%1 suspect").arg(suspect);
            if (stalled > 0) parts << QObject::tr("%1 stalling").arg(stalled);
            // A rule's selector reports only the profiles it is keeping up with.
            const int untested = forRule ? 0 : membersTotal - membersProbed;
            if (untested > 0) parts << QObject::tr("%1 not checked yet").arg(untested);
        }
        if (probesInFlight > 0) parts << QObject::tr("%1 being checked").arg(probesInFlight);
        if (balance) parts << QObject::tr("balancing over %1").arg(membersQualified);
        if (parts.isEmpty()) return {};
        return QObject::tr("%1 profiles: %2").arg(membersTotal).arg(parts.join(QObject::tr(", ")));
    }

    void AutoSelectorMonitor::SetBuild(const QList<Configs::AutoSelectorBuildInfo> &main, const QList<Configs::AutoSelectorBuildInfo> &rules)
    {
        QList<Selector> built;
        const auto add = [&built](const Configs::AutoSelectorBuildInfo &info, bool forRule) {
            if (info.profile == nullptr) return;
            Selector selector{.pathKeys = info.pathKeys, .warmed = info.warmed};
            for (const auto &[tag, member] : info.members) {
                if (member == nullptr) continue;
                selector.tagToProfile.insert(tag, member->id);
                selector.tagToName.insert(tag, member->outbound ? member->outbound->DisplayName() : member->name);
            }
            auto &view = selector.view;
            view.valid = true;
            view.groupTag = info.groupTag;
            view.profileID = info.profile->id;
            view.name = info.profile->outbound ? info.profile->outbound->DisplayName() : info.profile->name;
            view.forRule = forRule;
            view.upstream = info.upstream;
            if (const auto *bean = info.profile->AutoSelector(); bean != nullptr && bean->Prioritized()) {
                for (int i = 0; i <= bean->tiers.size(); i++) view.tierLabels << bean->TierLabel(i);
            }
            view.phase = "starting";
            view.membersTotal = static_cast<int>(info.members.size());
            built << selector;
        };
        // A path holds one selector at most.
        if (!main.isEmpty()) add(main.first(), false);
        for (const auto &info : rules) add(info, true);

        QMutexLocker lock(&mutex);
        selectors = built;
        exhaustedSince = 0;
        lastHealthPersist = QDateTime::currentMSecsSinceEpoch();
    }

    void AutoSelectorMonitor::PersistHealth()
    {
        QList<Selector> running;
        {
            QMutexLocker lock(&mutex);
            if (selectors.isEmpty()) return;
            running = selectors;
            lastHealthPersist = QDateTime::currentMSecsSinceEpoch();
        }
        // A suspended core believes the local network is down, so nothing it reports describes the servers.
        // Measured through hops in front, a result says nothing about the profile on its own.
        running.removeIf([](const Selector &selector) { return selector.view.suspended || selector.view.upstream; });

        struct Result {
            std::shared_ptr<Configs::Profile> profile;
            int latency;
            qint64 measuredAt;
            bool carriesTraffic;
            QByteArray pathKey;
        };
        QList<Result> results;
        const auto collect = [&results](const AutoSelectorMemberView &member, const Selector &selector) {
            if (member.profileID < 0 || member.probes == 0) return;
            // Not checked yet: this is the stored result, and the core was told of a stall only as a failure.
            if (member.probes == 1 && selector.warmed.contains(member.profileID) && !member.isStalled()) return;
            // Its newest check or dial failed, and how old the pass before that is cannot be told.
            if (member.isUsable() && member.streak == 0) return;
            const bool carriesTraffic = member.selected || member.selectedUDP;
            int latency;
            if (member.isUsable() && carriesTraffic && member.minMs > 0) {
                // The core ranks the member carrying traffic by its best time, since that traffic inflates its average.
                latency = member.minMs;
            } else if (member.isUsable() && member.averageMs > 0) {
                latency = member.averageMs;
            } else if (member.isDead()) {
                // -1 means every sample failed; softer states are inconclusive and keep their existing result.
                latency = -1;
            } else if (member.isStalled()) {
                latency = Configs::kLatencyStalled;
            } else {
                return;
            }
            // Dials move the last pass and failure as well, and a check that is taken back after an outage stays the last probe.
            const qint64 measuredMs = member.isStalled() ? member.stalledSinceMs
                                                         : std::min(member.lastProbeMs, latency > 0 ? member.lastOKms : member.lastFailureMs);
            const auto profile = Configs::dataManager->profilesRepo->GetProfile(member.profileID);
            if (profile != nullptr) results.append({profile, latency, measuredMs / 1000, carriesTraffic, selector.pathKeys.value(member.profileID)});
        };
        for (const auto &selector : std::as_const(running)) {
            for (const auto &member : selector.view.members) collect(member, selector);
        }
        if (results.isEmpty()) return;

        runOnUiThread([results] {
            const auto now = QDateTime::currentSecsSinceEpoch();
            QHash<int, QByteArray> otherHops;
            QList<std::shared_ptr<Configs::Profile>> dirty;
            QSet<int> ids;
            for (const auto &[profile, latency, measuredAt, carriesTraffic, pathKey] : results) {
                if (profile->latency == latency) continue;
                // A time in the future comes from a clock that was wrong, and would hold every result back.
                if (profile->HasLatencyResult() && measuredAt <= profile->latency_at && profile->latency_at <= now) continue;
                // Changed since the start, so the core measures the settings it had before.
                if (Configs::PathKey(profile, &otherHops) != pathKey) continue;
                // A stalling server passes the core's small probes, so only the traffic it carries clears it early.
                if (latency > 0 && !carriesTraffic && profile->latency == Configs::kLatencyStalled
                    && now - profile->latency_at <= Configs::AutoSelectorResultValiditySecs(*profile)) {
                    continue;
                }
                profile->SetLatency(latency, measuredAt);
                // Two selectors can hold the same member.
                if (ids.contains(profile->id)) continue;
                dirty << profile;
                ids << profile->id;
            }
            if (dirty.isEmpty()) return;
            Configs::dataManager->profilesRepo->SaveColumns(dirty, Configs::ProfileColumn::Latency);
            Configs::RepositionLater(dirty, Configs::SortInput::TestResult);
            if (auto *sink = CurrentStatsSink()) sink->onProfileRowsChanged(ids.values());
        });
    }

    void AutoSelectorMonitor::Clear()
    {
        PersistHealth();
        QMutexLocker lock(&mutex);
        selectors.clear();
        exhaustedSince = 0;
    }

    bool AutoSelectorMonitor::Active() const
    {
        QMutexLocker lock(&mutex);
        return !selectors.isEmpty();
    }

    QList<AutoSelectorView> AutoSelectorMonitor::Snapshots() const
    {
        QMutexLocker lock(&mutex);
        QList<AutoSelectorView> views;
        for (const auto &selector : selectors) views << selector.view;
        return views;
    }

    void AutoSelectorMonitor::RequestRecheck(const QString &groupTag, const std::function<void(const QString &error)> &done) const
    {
        if (Active()) autoSelectorAction(groupTag, "recheck", {}, done);
        else done(QObject::tr("No auto selector is running."));
    }

    void AutoSelectorMonitor::RequestSelect(const QString &groupTag, const QString &member, const std::function<void(const QString &error)> &done)
    {
        QString refusal;
        int selectorID = -1;
        int memberID = -1;
        {
            QMutexLocker lock(&mutex);
            const auto selector = std::ranges::find_if(selectors, [&groupTag](const Selector &entry) { return entry.view.groupTag == groupTag; });
            if (selector == selectors.end()) {
                refusal = QObject::tr("No auto selector is running.");
            } else {
                selectorID = selector->view.profileID;
                if (!member.isEmpty()) memberID = selector->tagToProfile.value(member, -1);
                if (!member.isEmpty() && memberID < 0) refusal = QObject::tr("That profile is not in the running pool.");
            }
        }
        if (!refusal.isEmpty()) {
            if (done) done(refusal);
            return;
        }

        autoSelectorAction(groupTag, "select", member, [=](const QString &error) {
            const auto selector = error.isEmpty() ? Configs::dataManager->profilesRepo->GetProfile(selectorID) : nullptr;
            const auto bean = selector != nullptr ? selector->AutoSelector() : nullptr;
            // Stored as a profile id, not a tag: tags are positional within one build and mean nothing to the next.
            if (bean != nullptr && bean->pinnedID != memberID) {
                bean->pinnedID = memberID;
                Configs::dataManager->profilesRepo->Save(selector);
            }
            if (done) done(error);
        });
    }

    void AutoSelectorMonitor::Loop()
    {
        while (true) {
            QThread::msleep(kPollIntervalMs);
            if (!Active()) continue;
            poll();
        }
    }

    bool AutoSelectorMonitor::noteExhaustion(AutoSelectorView &view, qint64 now)
    {
        // "untested" has not failed, only not been reached; "suspect" passes the probes a re-rank would repeat.
        const auto usable = std::ranges::any_of(view.members, [](const AutoSelectorMemberView &member) {
            return member.isUsable() || member.state == "untested" || member.isSuspect();
        });
        // A suspended core (dropped wifi) must never count as an exhausted pool.
        const bool everythingDead = !usable && view.membersProbed > 0 && !view.suspended && view.phase != "starting";
        if (!everythingDead) {
            exhaustedSince = 0;
        } else if (exhaustedSince == 0) {
            exhaustedSince = now;
        }
        view.exhaustedSinceMs = exhaustedSince;

        bool rebuild = false;
        if (exhaustedSince != 0 && (now - exhaustedSince) >= kPoolExhaustedGraceSecs * 1000) {
            const auto backoffMs = static_cast<qint64>(rebuildBackoffSecs) * 1000;
            if (lastRebuildRequest == 0 || (now - lastRebuildRequest) >= backoffMs) {
                lastRebuildRequest = now;
                rebuildBackoffSecs = rebuildBackoffSecs == 0
                                         ? kRebuildBackoffMinSecs
                                         : std::min(rebuildBackoffSecs * 2, kRebuildBackoffMaxSecs);
                exhaustedSince = 0;
                rebuild = true;
                // After the rebuild they pass again until the core loads more through them.
                if (std::ranges::any_of(view.members, &AutoSelectorMemberView::isStalled)) backoffHeldUntil = now + kRebuildBackoffMaxSecs * 1000;
            }
        }
        if (usable && now >= backoffHeldUntil) {
            rebuildBackoffSecs = 0;
        }
        return rebuild;
    }

    void AutoSelectorMonitor::poll()
    {
        bool ok = false;
        const auto resp = API::defaultClient->QueryAutoSelectors(&ok);
        if (!ok) return;

        QHash<QString, const libcore::AutoSelectorStatus *> statuses;
        for (const auto &group : resp.groups) statuses.insert(QString::fromStdString(group.tag.value()), &group);

        const auto now = QDateTime::currentMSecsSinceEpoch();
        bool polled = false;
        int exhaustedID = -1;
        {
            QMutexLocker lock(&mutex);
            for (auto &selector : selectors) {
                const auto *status = statuses.value(selector.view.groupTag);
                if (status == nullptr) continue;
                polled = true;
                selector.view = readStatus(selector.view, selector.tagToProfile, selector.tagToName, *status, now);
                if (!selector.view.forRule && noteExhaustion(selector.view, now)) exhaustedID = selector.view.profileID;
            }
        }
        if (!polled) return;

        emit updated();
        if (now - lastHealthPersist >= kHealthPersistSecs * 1000) PersistHealth();
        if (exhaustedID >= 0) {
            // Second, independent check: with no OS default route the failures say nothing about the profiles.
            bool interfaceOK = false;
            const auto iface = API::defaultClient->GetDefaultInterface(&interfaceOK);
            if (interfaceOK && iface.name.value().empty()) {
                MW_show_log(QObject::tr("[Auto selector] Every profile is failing, but this machine has no "
                                        "network connection — keeping the current pool."));
                return;
            }
            emit poolExhausted(exhaustedID);
        }
    }
} // namespace Stats
