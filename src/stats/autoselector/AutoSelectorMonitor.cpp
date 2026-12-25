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
    }

    QString AutoSelectorView::summary() const
    {
        if (!valid) return {};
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
        if (membersAlive == 0) {
            return QObject::tr("Auto selector — no working profile out of %1, still checking")
                .arg(membersTotal);
        }
        const auto name = selectedName.isEmpty() ? selectedTag : selectedName;
        QString base;
        if (const int tier = selectedPriority(); prioritized() && tier >= 0) {
            base = QObject::tr("Auto selector on %1, tier %2 (%3 of %4 working)")
                       .arg(name, QString::number(tier + 1), QString::number(membersAlive), QString::number(membersTotal));
        } else {
            base = QObject::tr("Auto selector on %1 (%2 of %3 working)")
                       .arg(name, QString::number(membersAlive), QString::number(membersTotal));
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
            const int untested = membersTotal - membersProbed;
            if (untested > 0) parts << QObject::tr("%1 not checked yet").arg(untested);
        }
        if (probesInFlight > 0) parts << QObject::tr("%1 being checked").arg(probesInFlight);
        if (balance) parts << QObject::tr("balancing over %1").arg(membersQualified);
        if (parts.isEmpty()) return {};
        return QObject::tr("%1 profiles: %2").arg(membersTotal).arg(parts.join(QObject::tr(", ")));
    }

    void AutoSelectorMonitor::SetBuild(const QList<Configs::AutoSelectorBuildInfo> &infos)
    {
        QStringList labels;
        if (!infos.isEmpty() && infos.first().profile != nullptr) {
            if (const auto *bean = infos.first().profile->AutoSelector(); bean != nullptr && bean->Prioritized()) {
                for (int i = 0; i <= bean->tiers.size(); i++) labels << bean->TierLabel(i);
            }
        }

        QMutexLocker lock(&mutex);
        tagToProfile.clear();
        tagToName.clear();
        pathKeys.clear();
        warmed.clear();
        tierLabels = labels;
        view = AutoSelectorView{};
        exhaustedSince = 0;
        groupTag.clear();
        profileID = -1;
        upstream = false;
        active = false;
        if (infos.isEmpty()) return;

        // Throne builds exactly one selector per config, so any extras are ignored.
        const auto &info = infos.first();
        groupTag = info.groupTag;
        profileID = info.profile ? info.profile->id : -1;
        upstream = info.upstream;
        pathKeys = info.pathKeys;
        warmed = info.warmed;
        for (const auto &[tag, member] : info.members) {
            if (member == nullptr) continue;
            tagToProfile.insert(tag, member->id);
            tagToName.insert(tag, member->outbound ? member->outbound->DisplayName() : member->name);
        }
        view.valid = true;
        view.groupTag = groupTag;
        view.profileID = profileID;
        view.upstream = upstream;
        view.tierLabels = tierLabels;
        view.phase = "starting";
        view.membersTotal = static_cast<int>(info.members.size());
        lastHealthPersist = QDateTime::currentMSecsSinceEpoch();
        active = true;
    }

    void AutoSelectorMonitor::PersistHealth()
    {
        QList<AutoSelectorMemberView> members;
        Configs::PathKeys keys;
        QSet<int> replayed;
        {
            QMutexLocker lock(&mutex);
            if (!active || !view.valid) return;
            // A suspended core believes the local network is down, so nothing it reports describes the servers.
            // Measured through hops in front, a result says nothing about the profile on its own.
            if (view.suspended || view.upstream) return;
            members = view.members;
            keys = pathKeys;
            replayed = warmed;
            lastHealthPersist = QDateTime::currentMSecsSinceEpoch();
        }

        struct Result {
            std::shared_ptr<Configs::Profile> profile;
            int latency;
            qint64 measuredAt;
            bool carriesTraffic;
        };
        QList<Result> results;
        for (const auto &member : members) {
            if (member.profileID < 0 || member.probes == 0) continue;
            // Not checked yet: this is the stored result, and the core was told of a stall only as a failure.
            if (member.probes == 1 && replayed.contains(member.profileID) && !member.isStalled()) continue;
            // Its newest check or dial failed, and how old the pass before that is cannot be told.
            if (member.isUsable() && member.streak == 0) continue;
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
                continue;
            }
            // Dials move the last pass and failure as well, and a check that is taken back after an outage stays the last probe.
            const qint64 measuredMs = member.isStalled() ? member.stalledSinceMs
                                                         : std::min(member.lastProbeMs, latency > 0 ? member.lastOKms : member.lastFailureMs);
            const auto profile = Configs::dataManager->profilesRepo->GetProfile(member.profileID);
            if (profile != nullptr) results.append({profile, latency, measuredMs / 1000, carriesTraffic});
        }
        if (results.isEmpty()) return;

        runOnUiThread([results, keys] {
            const auto now = QDateTime::currentSecsSinceEpoch();
            QHash<int, QByteArray> otherHops;
            QList<std::shared_ptr<Configs::Profile>> dirty;
            QList<int> ids;
            for (const auto &[profile, latency, measuredAt, carriesTraffic] : results) {
                if (profile->latency == latency) continue;
                // A time in the future comes from a clock that was wrong, and would hold every result back.
                if (profile->HasLatencyResult() && measuredAt <= profile->latency_at && profile->latency_at <= now) continue;
                // Changed since the start, so the core measures the settings it had before.
                if (Configs::PathKey(profile, &otherHops) != keys.value(profile->id)) continue;
                // A stalling server passes the core's small probes, so only the traffic it carries clears it early.
                if (latency > 0 && !carriesTraffic && profile->latency == Configs::kLatencyStalled
                    && now - profile->latency_at <= Configs::AutoSelectorResultValiditySecs(*profile)) {
                    continue;
                }
                profile->SetLatency(latency, measuredAt);
                dirty << profile;
                ids << profile->id;
            }
            if (dirty.isEmpty()) return;
            Configs::dataManager->profilesRepo->SaveColumns(dirty, Configs::ProfileColumn::Latency);
            Configs::RepositionLater(dirty, Configs::SortInput::TestResult);
            if (auto *sink = CurrentStatsSink()) sink->onProfileRowsChanged(ids);
        });
    }

    void AutoSelectorMonitor::Clear()
    {
        PersistHealth();
        QMutexLocker lock(&mutex);
        active = false;
        view = AutoSelectorView{};
        tagToProfile.clear();
        tagToName.clear();
        pathKeys.clear();
        warmed.clear();
        tierLabels.clear();
        exhaustedSince = 0;
        groupTag.clear();
        profileID = -1;
        upstream = false;
    }

    bool AutoSelectorMonitor::Active() const
    {
        QMutexLocker lock(&mutex);
        return active;
    }

    AutoSelectorView AutoSelectorMonitor::Snapshot() const
    {
        QMutexLocker lock(&mutex);
        return view;
    }

    void AutoSelectorMonitor::RequestRecheck(const std::function<void(const QString &error)> &done) const
    {
        const auto running = Snapshot();
        if (running.valid) autoSelectorAction(running.groupTag, "recheck", {}, done);
        else done(QObject::tr("No auto selector is running."));
    }

    void AutoSelectorMonitor::RequestSelect(const QString &member, const std::function<void(const QString &error)> &done)
    {
        QString tag;
        QString refusal;
        int selectorID = -1;
        int memberID = -1;
        {
            QMutexLocker lock(&mutex);
            tag = groupTag;
            selectorID = profileID;
            if (!member.isEmpty()) memberID = tagToProfile.value(member, -1);
            if (!active) refusal = QObject::tr("No auto selector is running.");
            else if (!member.isEmpty() && memberID < 0) refusal = QObject::tr("That profile is not in the running pool.");
        }
        if (!refusal.isEmpty()) {
            if (done) done(refusal);
            return;
        }

        autoSelectorAction(tag, "select", member, [=](const QString &error) {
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

    void AutoSelectorMonitor::poll()
    {
        bool ok = false;
        const auto resp = API::defaultClient->QueryAutoSelectors(&ok);
        if (!ok) return;

        QString wantedTag;
        {
            QMutexLocker lock(&mutex);
            if (!active) return;
            wantedTag = groupTag;
        }

        const libcore::AutoSelectorStatus *status = nullptr;
        for (const auto &group : resp.groups) {
            if (QString::fromStdString(group.tag.value()) == wantedTag) {
                status = &group;
                break;
            }
        }
        if (status == nullptr) return;

        AutoSelectorView next;
        next.valid = true;
        next.groupTag = wantedTag;
        next.phase = QString::fromStdString(status->phase.value());
        next.selectedTag = QString::fromStdString(status->selected.value());
        next.pinnedTag = QString::fromStdString(status->pinned.value());
        next.balance = status->balance.value();
        next.balanceMode = QString::fromStdString(status->balance_mode.value());
        next.suspended = status->suspended.value();
        next.suspendedSinceMs = status->suspended_since_ms.value();
        next.membersTotal = status->members_total.value();
        next.membersProbed = status->members_probed.value();
        next.membersAlive = status->members_alive.value();
        next.membersQualified = status->members_qualified.value();
        next.membersCooldown = status->members_cooldown.value();
        next.probesInFlight = status->probes_in_flight.value();
        next.roundsCompleted = status->rounds_completed.value();
        next.lastRoundMs = status->last_round_ms.value();
        next.nextRoundMs = status->next_round_ms.value();
        next.lastSwitchMs = status->last_switch_ms.value();
        next.lastSwitchReason = QString::fromStdString(status->last_switch_reason.value());
        next.strategy = QString::fromStdString(status->strategy.value());
        next.failbackChecks = status->failback_checks.value();
        next.failbackDelayMs = status->failback_delay_ms.value();
        next.passive = status->passive.value();
        next.sitesRemembered = status->sites_remembered.value();
        next.updatedAtMs = QDateTime::currentMSecsSinceEpoch();

        int usable = 0;
        bool stalling = false;
        {
            QMutexLocker lock(&mutex);
            next.profileID = profileID;
            next.upstream = upstream;
            next.tierLabels = tierLabels;
            QHash<QString, qint64> stalledSince;
            for (const auto &member : std::as_const(view.members)) {
                if (member.isStalled()) stalledSince.insert(member.tag, member.stalledSinceMs);
            }
            for (const auto &member : status->members) {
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
                // "untested" has not failed, only not been reached; "suspect" passes the probes a re-rank would repeat.
                if (entry.isUsable() || entry.state == "untested" || entry.isSuspect()) usable++;
                if (entry.isStalled()) {
                    stalling = true;
                    entry.stalledSinceMs = stalledSince.value(entry.tag, next.updatedAtMs);
                }
                next.members.append(entry);
            }
        }

        const auto now = QDateTime::currentMSecsSinceEpoch();
        bool fireExhausted = false;

        {
            QMutexLocker lock(&mutex);
            if (!active) return;

            // A suspended core (dropped wifi) must never count as an exhausted pool.
            const bool everythingDead = usable == 0 && next.membersProbed > 0 && !next.suspended
                && next.phase != "starting";
            if (!everythingDead) {
                exhaustedSince = 0;
            } else if (exhaustedSince == 0) {
                exhaustedSince = now;
            }
            next.exhaustedSinceMs = exhaustedSince;

            if (exhaustedSince != 0 && (now - exhaustedSince) >= kPoolExhaustedGraceSecs * 1000) {
                const auto backoffMs = static_cast<qint64>(rebuildBackoffSecs) * 1000;
                if (lastRebuildRequest == 0 || (now - lastRebuildRequest) >= backoffMs) {
                    lastRebuildRequest = now;
                    rebuildBackoffSecs = rebuildBackoffSecs == 0
                                             ? kRebuildBackoffMinSecs
                                             : std::min(rebuildBackoffSecs * 2, kRebuildBackoffMaxSecs);
                    exhaustedSince = 0;
                    fireExhausted = true;
                    // After the rebuild they pass again until the core loads more through them.
                    if (stalling) backoffHeldUntil = now + kRebuildBackoffMaxSecs * 1000;
                }
            }
            if (usable > 0 && now >= backoffHeldUntil) {
                rebuildBackoffSecs = 0;
            }
            view = next;
        }

        emit updated();
        if (now - lastHealthPersist >= kHealthPersistSecs * 1000) PersistHealth();
        if (fireExhausted) {
            // Second, independent check: with no OS default route the failures say nothing about the profiles.
            bool interfaceOK = false;
            const auto iface = API::defaultClient->GetDefaultInterface(&interfaceOK);
            if (interfaceOK && iface.name.value().empty()) {
                MW_show_log(QObject::tr("[Auto selector] Every profile is failing, but this machine has no "
                                        "network connection — keeping the current pool."));
                return;
            }
            emit poolExhausted(next.profileID);
        }
    }
} // namespace Stats
