#include "include/configs/sub/GroupUpdater.hpp"

#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/generate.h"
#include "include/configs/outbounds/autoselector.h"
#include "include/configs/sub/ImportReport.hpp"
#include "include/configs/sub/RouteUpdater.hpp"
#include "include/configs/sub/SubscriptionFilter.hpp"
#include "include/configs/sub/SubscriptionParser.hpp"
#include "include/configs/sub/SubscriptionReconcile.hpp"
#include "include/configs/sub/SubscriptionScan.hpp"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/engine/EditLocks.h"
#include "include/engine/EngineEvents.h"
#include "include/engine/EngineTr.h"
#include "include/engine/Lifecycle.h"
#include "include/global/HTTPRequestHelper.hpp"
#include "include/global/Notice.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/global/Utils.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QLocale>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>

namespace Subscription {
    namespace {
        constexpr int kInsertChunk = 500;
        constexpr qint64 kMaxSubscriptionBytes = 64LL * 1024 * 1024;
        constexpr qsizetype kMaxHeaderValue = 1000;

        QByteArray digest(const QByteArray &data) {
            return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        }

        QByteArray contentKeyOf(const Configs::Profile &ent) {
            return digest(QJsonDocument(ent.outbound->ExportToJson()).toJson(QJsonDocument::Compact));
        }

        QByteArray identityKeyOf(const Configs::Profile &ent) {
            return digest(ent.IdentityKey());
        }

        bool usableHeaderValue(const QString &value) {
            return !value.isEmpty() && value.size() < kMaxHeaderValue && !value.contains('\n') && !value.contains('\r');
        }

        void applyCustomHwidParams(DeviceDetails &device, const QString &params) {
            for (const auto &pair : params.split(',')) {
                const auto trimmed = pair.trimmed();
                const auto eqPos = trimmed.indexOf('=');
                if (eqPos <= 0) continue;
                const auto key = trimmed.left(eqPos).trimmed().toLower();
                const auto value = trimmed.mid(eqPos + 1).trimmed();
                if (!usableHeaderValue(value)) continue;
                if (key == "hwid") device.hwid = value;
                else if (key == "os") device.os = value;
                else if (key == "osversion") device.osVersion = value;
                else if (key == "model") device.model = value;
            }
        }

        QList<QPair<QByteArray, QByteArray>> identityHeaders(const RequestIdentity &identity) {
            QList<QPair<QByteArray, QByteArray>> headers;
            if (!identity.sendHwid) return headers;
            const auto add = [&headers](const char *name, const QString &value) {
                if (usableHeaderValue(value)) headers.append({name, value.toUtf8()});
            };
            add("x-hwid", identity.device.hwid);
            add("x-device-os", identity.device.os);
            add("x-ver-os", identity.device.osVersion);
            add("x-device-model", identity.device.model);
            return headers;
        }

        QSsl::SslProtocol tlsProtocolOf(Configs::subTlsVersion version) {
            switch (version) {
                case Configs::subTlsVersion::tls12: return QSsl::TlsV1_2;
                case Configs::subTlsVersion::tls13: return QSsl::TlsV1_3;
                default: return QSsl::SecureProtocols;
            }
        }

        bool looksLikeWebPage(const QByteArray &body) {
            const auto text = scan::trim(scan::view(body));
            return scan::startsWithNoCase(text, "<!doctype html") || scan::startsWithNoCase(text, "<html");
        }

        template <typename Visit>
        void forEachProfile(const QList<int> &ids, Visit &&visit) {
            for (qsizetype off = 0; off < ids.size(); off += Configs::BATCH_LIMIT_READ) {
                for (const auto &ent : Configs::dataManager->profilesRepo->GetProfileBatch(ids.mid(off, Configs::BATCH_LIMIT_READ))) {
                    if (ent != nullptr) visit(ent);
                }
            }
        }

        // Auto selectors are local state, not servers the remote sent.
        QList<int> withoutSelectors(const QList<int> &ids) {
            const auto selectorIds = Configs::dataManager->profilesRepo->GetProfileIdsByType("autoselector");
            const QSet<int> selectors(selectorIds.begin(), selectorIds.end());
            QList<int> result;
            for (int id : ids) {
                if (!selectors.contains(id)) result << id;
            }
            return result;
        }

        // Asks the UI thread, which owns the lock table; without an answer every profile counts as open.
        QSet<int> openInEditor(const QSet<int> &ids) {
            QSet<int> open;
            if (ids.isEmpty()) return open;
            const bool answered = runOnUiThreadAndWait([&] {
                for (const int id : ids) {
                    if (Engine::IsBeingEdited(Engine::EditTarget::Profile, id)) open.insert(id);
                }
            });
            return answered ? open : ids;
        }

        // BatchDeleteProfiles silently drops the running profile (#1753) and moved ones from the list it was handed.
        struct DeleteOutcome {
            bool ok = false;
            QList<int> deleted;
            QList<int> kept;
            // The running profile this delete stopped (allow_stopping_active_profile).
            std::shared_ptr<Configs::Profile> stopped;
            QList<Configs::HopReference> clearedHops;
        };

        // arrivals: rows this update added itself and takes back, so they go without a question to the UI thread.
        // onlyIn: see BatchDeleteProfiles; after a test the group is not busy any more, so its profiles can be moved meanwhile.
        DeleteOutcome deleteProfiles(QList<int> ids, const QSet<int> &arrivals = {}, int onlyIn = -1) {
            DeleteOutcome outcome;
            const QSet<int> requested(ids.begin(), ids.end());
            const auto open = openInEditor(requested - arrivals);
            ids.removeIf([&open](int id) { return open.contains(id); });
            const auto &settings = Configs::dataManager->settingsRepo;
            const auto held = Engine::Lifecycle::HeldProfileIds();
            const auto doomed = std::ranges::find_if(held, [&ids](int id) { return ids.contains(id); });
            const auto running = settings->allow_stopping_active_profile && doomed != held.end()
                                     ? Configs::dataManager->profilesRepo->GetProfile(*doomed)
                                     : nullptr;
            // A crashed profile waiting for the core is not; the core resumes it.
            const bool connected = running != nullptr && (Engine::Lifecycle::RunningProfileId() == running->id
                                                          || Engine::Lifecycle::StartingProfileId() == running->id);
            outcome.ok = Configs::dataManager->profilesRepo->BatchDeleteProfiles(ids, settings->allow_stopping_active_profile, false, &outcome.clearedHops, onlyIn);
            // Its stop left the resume target; the user's own stop meanwhile, or a start that failed, did not.
            const bool resumable = running != nullptr && Engine::Lifecycle::ResumeTargetId() == running->id;
            // Stopped but still there: it was moved to another group during the stop, or the database refused.
            const bool stays = !outcome.ok || (running != nullptr && !ids.contains(running->id));
            if (connected && resumable && stays) Engine::EngineEvents::SubscriptionReplacedRunning(running->id);
            if (!outcome.ok) return outcome;
            const QSet<int> deleted(ids.begin(), ids.end());
            outcome.deleted = std::move(ids);
            for (int id : requested) {
                if (!deleted.contains(id)) outcome.kept << id;
            }
            if (resumable && !stays) outcome.stopped = running;
            if (outcome.ok && std::ranges::any_of(outcome.deleted, Configs::RunningUsesProfile)) Engine::EngineEvents::ProfileRestartNeeded();
            return outcome;
        }

        // #2051: only an unambiguous successor takes over; with none or several, the profile stays stopped.
        void reconnectSuccessor(const QList<int> &ids, const std::shared_ptr<Configs::Profile> &stopped) {
            const auto name = stopped->outbound->name;
            QList<int> matches;
            if (!name.isEmpty()) {
                forEachProfile(ids, [&](const std::shared_ptr<Configs::Profile> &ent) {
                    if (ent->type == stopped->type && ent->outbound->name == name) matches << ent->id;
                });
            }
            const auto display = stopped->outbound->DisplayTypeAndName();
            if (matches.size() != 1) {
                MW_show_log(QObject::tr("%1 was removed by the update and stays stopped: no single profile with the same name replaces it.").arg(display));
                return;
            }
            MW_show_log(QObject::tr("%1 was replaced by the update; connecting to the profile with the same name.").arg(display));
            Engine::EngineEvents::SubscriptionReplacedRunning(matches.first());
        }

        void reconnectUpdated(int id) {
            const auto &settings = Configs::dataManager->settingsRepo;
            const auto ent = Configs::dataManager->profilesRepo->GetProfile(id);
            if (ent == nullptr) return;
            const bool runs = Engine::Lifecycle::ResumeTargetId() == id && Configs::RunningUsesProfile(id);
            if (!runs && Engine::Lifecycle::StartingProfileId() != id) return;
            const auto display = ent->outbound->DisplayTypeAndName();
            if (!settings->allow_stopping_active_profile) {
                MW_show_log(QObject::tr("%1 was changed by the update while running; the change applies on its next start.").arg(display));
                return;
            }
            MW_show_log(QObject::tr("%1 was changed by the update; reconnecting with its new settings.").arg(display));
            // The replaced-running event only starts from idle, so stop first, as a delete of the running profile would.
            Engine::Lifecycle::StopRunningProfile(false, true, false, false, {id});
            if (Engine::Lifecycle::ResumeTargetId() == id) Engine::EngineEvents::SubscriptionReplacedRunning(id);
        }

        // Whether the running auto selector restarts by itself for these changes of gid, as onSubscriptionGroupChanged decides it.
        bool runningSelectorRebuilds(int gid, const QList<int> &changed) {
            bool rebuilds = false;
            runOnUiThreadAndWait([&] {
                const auto running = Configs::dataManager->profilesRepo->GetProfile(Engine::Lifecycle::RunningProfileId());
                const auto selectorEnt = Configs::RunningSelectorOf(running);
                const auto *selector = selectorEnt != nullptr ? selectorEnt->AutoSelector() : nullptr;
                rebuilds = selector != nullptr && selector->Tracks(gid)
                           && std::ranges::any_of(changed, [selector](int id) { return selector->lastBuilt.contains(id); });
            });
            return rebuilds;
        }

        // An old profile and the arrival whose settings it takes over.
        struct Takeover {
            std::shared_ptr<Configs::Profile> live;
            std::shared_ptr<Configs::Profile> arrival;
            bool byName = false;
            Configs::Profile before;

            void apply() {
                before = *live;
                live->outbound = arrival->outbound;
                // Still stamped with the temporary row's id; VPN credential overrides are keyed by it.
                live->outbound->profile_id = live->id;
                live->name = live->outbound->name;
                if (!byName) return;
                // Possibly another server: tested like the arrival, not by the old results.
                live->type = arrival->type;
                live->ClearTestResults();
                live->test_country = arrival->test_country;
            }

            void undo() {
                *live = before;
                arrival->outbound->profile_id = arrival->id;
            }
        };

        // Returns how many were stored, from the front; those behind keep their old settings.
        qsizetype storeTakeovers(QList<Takeover> &takeovers) {
            const auto &profilesRepo = Configs::dataManager->profilesRepo;
            if (takeovers.isEmpty()) return 0;
            // The window reads live profiles without a lock, so only the UI thread changes them.
            if (!runOnUiThreadAndWait([&] { for (auto &takeover : takeovers) takeover.apply(); })) return 0;
            qsizetype stored = 0;
            for (; stored < takeovers.size(); ++stored) {
                const auto &live = takeovers[stored].live;
                // Not a failure when the user deleted it meanwhile.
                if (!profilesRepo->Save(live) && profilesRepo->GetProfile(live->id) != nullptr) break;
            }
            if (stored < takeovers.size()) {
                // No limit: dropped, it would leave the window with settings that the database refused.
                runOnUiThreadAndWait([&] { for (auto i = stored; i < takeovers.size(); ++i) takeovers[i].undo(); }, -1);
            }
            return stored;
        }

        // On the UI thread, which shows it.
        void storeSubInfo(const std::shared_ptr<Configs::Group> &group, const Configs::SubUserInfo &subInfo) {
            runOnUiThreadAndWait([&] {
                group->sub_info = subInfo;
                group->info.clear();
            });
            Configs::dataManager->groupsRepo->Save(group);
        }

        // Inserts in chunks; only per-profile digests survive a flush.
        class ImportSink {
        public:
            ImportSink(int gid, ContentIndex *index) : gid(gid), index(index) {}

            // contentKey: ent's contentKeyOf when the caller already has it.
            void add(std::shared_ptr<Configs::Profile> ent, QByteArray contentKey = {}) {
                NewEntry entry;
                entry.display = ent->outbound->DisplayTypeAndName();
                if (index != nullptr) {
                    entry.keys.content = contentKey.isEmpty() ? contentKeyOf(*ent) : std::move(contentKey);
                    index->noteArrival(entry.keys.content);
                    entry.contentKnown = index->knows(entry.keys.content);
                    if (const auto oldId = index->claim(entry.keys.content)) {
                        entry.id = *oldId;
                        entry.reused = true;
                        entries.append(std::move(entry));
                        return;
                    }
                    if (!entry.contentKnown) entry.keys.identity = identityKeyOf(*ent);
                    entry.name = ent->outbound->name;
                }
                entryIndex.append(entries.size());
                entries.append(std::move(entry));
                chunk.append(std::move(ent));
                if (chunk.size() >= kInsertChunk) flush();
            }

            void flush() {
                if (chunk.isEmpty()) return;
                // One refused chunk ends it: each further one could wait for a locked database again.
                refused = refused || !Configs::dataManager->profilesRepo->AddProfileBatch(chunk, gid);
                if (!refused) {
                    for (qsizetype i = 0; i < chunk.size(); ++i) {
                        entries[entryIndex[i]].id = chunk[i]->id;
                        added << chunk[i]->id;
                    }
                }
                chunk.clear();
                entryIndex.clear();
            }

            // Sorted here rather than queued, so the SubscriptionFinished redraw already shows the order.
            void finish() {
                flush();
                const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
                if (group != nullptr && group->Reposition(added)) Configs::dataManager->groupsRepo->Save(group);
            }

            // Rows that really reached the database: added, or reused from the group.
            [[nodiscard]] int stored() const {
                return static_cast<int>(std::count_if(entries.cbegin(), entries.cend(), [](const NewEntry &e) { return e.id >= 0; }));
            }

            [[nodiscard]] int lost() const { return static_cast<int>(entries.size()) - stored(); }

            // The rows this import wrote, unlike the reused ones among storedIds.
            [[nodiscard]] const QList<int> &addedIds() const { return added; }

            [[nodiscard]] QList<int> storedIds() const {
                QList<int> ids;
                for (const auto &entry : entries) {
                    if (entry.id >= 0) ids << entry.id;
                }
                return ids;
            }

            QList<NewEntry> entries;

        private:
            int gid;
            bool refused = false;
            QList<int> added;
            ContentIndex *index;
            QList<std::shared_ptr<Configs::Profile>> chunk;
            QList<qsizetype> entryIndex;
        };

        ParseSink sinkFor(ImportSink &sink, ImportReport &report) {
            ParseSink parseSink;
            parseSink.profile = [&sink](std::shared_ptr<Configs::Profile> ent) { sink.add(std::move(ent)); };
            parseSink.report = [&report](const ParseReport &item) { report.add(item); };
            return parseSink;
        }

        // Whether the group's filters let ent in; a country an earlier IP test found for the same content (key) counts as known and is stamped on it.
        bool admitted(const ImportFilter &filter, const QHash<QByteArray, QString> &verdicts, Configs::Profile &ent, const QByteArray &key) {
            const auto country = key.isEmpty() ? QString() : verdicts.value(key);
            if (filter.judge(ent, country) != ImportFilter::Verdict::Keep) return false;
            if (!country.isEmpty()) ent.test_country = country;
            return true;
        }

        struct ProbeCount {
            int found = 0;
            int kept = 0;
        };

        // A dry run, as the real parse inserts as it goes. Its diagnostics only matter when it finds nothing: otherwise the real parse repeats them.
        ProbeCount probeDocument(const QByteArray &body, ImportReport &diagnostics, const ImportFilter &filter,
                                 const QHash<QByteArray, QString> &verdicts) {
            ProbeCount count;
            ParseSink probe;
            probe.profile = [&](const std::shared_ptr<Configs::Profile> &ent) {
                ++count.found;
                if (!filter.active() || admitted(filter, verdicts, *ent, verdicts.isEmpty() ? QByteArray() : contentKeyOf(*ent))) ++count.kept;
            };
            probe.report = [&diagnostics](const ParseReport &item) { diagnostics.add(item); };
            ParseDocument(body, probe);
            return count;
        }

        void logImportReport(const ImportReport &report) {
            QString text = report.summary();
            if (const auto details = report.details(); !details.isEmpty()) text += '\n' + details;
            MW_show_log(text);
        }

        // Qt's HTTP error text embeds the request (or redirect) URL, and with it the subscription token.
        QString withoutUrls(const QString &text, const QString &url) {
            const auto hostOf = [](const QUrl &u) { return u.host().isEmpty() ? QString(QChar(0x2026)) : u.host(); };
            const QUrl parsed(url);
            QString redacted = text;
            const QString host = hostOf(parsed);
            QList<QPair<QString, QString>> forms{
                {url, host},
                {parsed.toString(), host},
                {parsed.toString(QUrl::FullyEncoded), host},
                {parsed.toDisplayString(), host},
            };
            // ssconf:// is the https:// spelling of the same subscription; hide both.
            if (parsed.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0) {
                forms << QPair<QString, QString>{QStringLiteral("ssconf://") + parsed.toString().mid(8), host};
                forms << QPair<QString, QString>{QStringLiteral("ssconf://") + parsed.toString(QUrl::FullyEncoded).mid(8), host};
            }
            for (const auto &form : std::as_const(forms)) {
                if (!form.first.isEmpty()) redacted.replace(form.first, form.second);
            }
            // Any URL still spelled out goes to its host first, before a "<redacted>" token can split it and leak the tail.
            static const QRegularExpression urlRe(R"([A-Za-z][A-Za-z0-9+.\-]*://[^\s"'<>]+)");
            QString result;
            qsizetype last = 0;
            for (auto it = urlRe.globalMatch(redacted); it.hasNext();) {
                const auto match = it.next();
                result += QStringView(redacted).mid(last, match.capturedStart() - last);
                result += hostOf(QUrl(match.captured()));
                last = match.capturedEnd();
            }
            result += QStringView(redacted).mid(last);
            // A long path or query can hold the token even once the host is gone. Longest candidates first,
            // so a short token never leaves a prefix or suffix of a longer secret behind.
            const auto mask = QStringLiteral("/<redacted>");
            const auto maskValue = QStringLiteral("<redacted>");
            QList<QPair<QString, QString>> bare;
            for (const auto format : {QUrl::FullyDecoded, QUrl::FullyEncoded}) {
                const QString path = parsed.path(format);
                const QString query = parsed.query(format);
                if (!path.isEmpty() && !query.isEmpty()) bare.append({path + QLatin1Char('?') + query, mask});
                if (path.size() >= 8) bare.append({path, mask});
                if (query.size() >= 6) bare.append({query, maskValue});
                for (const auto &item : QUrlQuery(parsed).queryItems(format)) {
                    if (item.second.size() >= 8) bare.append({item.second, maskValue});
                }
                for (const auto &segment : path.split(QLatin1Char('/'))) {
                    if (segment.size() >= 8) bare.append({segment, maskValue});
                }
            }
            std::ranges::sort(bare, [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
            for (const auto &form : std::as_const(bare)) {
                if (!form.first.isEmpty()) result.replace(form.first, form.second);
            }
            return result;
        }

        QString fetchFailure(const QString &error) {
            return QCoreApplication::translate("Validation", "Could not download the subscription: %1").arg(error);
        }

        QString groupUpdaterWebPageReason(const QByteArray &body) {
            return looksLikeWebPage(body)
                ? QCoreApplication::translate("Validation", "The server returned a web page instead of a subscription.")
                : QString();
        }

        // Outcome errors reach the API, so they stay English.
        UpdateOutcome groupUpdaterFailure(int gid, UpdateOutcome::Failure failure, const QString &error) {
            UpdateOutcome outcome;
            outcome.gid = gid;
            outcome.failure = failure;
            outcome.error = error;
            return outcome;
        }

        UpdateOutcome groupUpdaterMissingGroup(int gid) {
            return groupUpdaterFailure(gid, UpdateOutcome::Failure::NoGroup, QStringLiteral("The group no longer exists."));
        }

        QString groupUpdaterFetchError(const QString &reason) {
            return QStringLiteral("Could not download the subscription: %1").arg(reason);
        }

        // Stays Internal when the job throws before replacing it.
        std::shared_ptr<UpdateOutcome> groupUpdaterUnfinished(int gid, const QString &error) {
            return std::make_shared<UpdateOutcome>(groupUpdaterFailure(gid, UpdateOutcome::Failure::Internal, error));
        }

        GroupUpdater::Finish groupUpdaterDeliver(const std::shared_ptr<UpdateOutcome> &outcome, const GroupUpdater::OutcomeFinish &done) {
            if (done == nullptr) return nullptr;
            return [outcome, done] { done(*outcome); };
        }

        QString reportTitle(GroupUpdater::Surface surface, const QString &groupName) {
            return surface == GroupUpdater::Surface::Report
                ? QCoreApplication::translate("Validation", "New subscription: %1").arg(groupName)
                : QCoreApplication::translate("Validation", "Update of %1").arg(groupName);
        }

        HwidAnswer hwidAnswerOf(const HTTPResponse &resp) {
            const auto flag = [&resp](const QString &name) {
                return NetworkRequestHelper::GetHeader(resp.header, name).trimmed().compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
            };
            HwidAnswer answer;
            answer.status = resp.status;
            answer.active = flag(QStringLiteral("x-hwid-active"));
            answer.notSupported = flag(QStringLiteral("x-hwid-not-supported"));
            answer.limitReached = flag(QStringLiteral("x-hwid-max-devices-reached"));
            answer.blocked = flag(QStringLiteral("x-hwid-blocked"));
            // PasarGuard sends no x-hwid headers, only these 403 texts.
            if (resp.status == 403) {
                answer.notSupported = answer.notSupported || resp.data.contains("HWID header required");
                answer.limitReached = answer.limitReached || resp.data.contains("Device limit reached");
            }
            return answer;
        }

        // RFC 6266: filename*=UTF-8''<percent-encoded> wins over filename="..." or a bare token.
        QString dispositionName(const QString &header) {
            QString plain;
            QString extended;
            // A quoted filename may hold a ';'.
            QStringList parts(QString{});
            bool quoted = false;
            for (const QChar c : header) {
                if (c == u'"') quoted = !quoted;
                if (c == u';' && !quoted) parts.append(QString{});
                else parts.last().append(c);
            }
            for (const auto &part : parts) {
                const auto eq = part.indexOf('=');
                if (eq < 0) continue;
                const auto key = part.left(eq).trimmed().toLower();
                auto value = part.mid(eq + 1).trimmed();
                if (key == QLatin1String("filename*")) {
                    if (const auto quote = value.indexOf(QLatin1String("''")); quote >= 0) extended = QUrl::fromPercentEncoding(value.mid(quote + 2).toLatin1());
                } else if (key == QLatin1String("filename")) {
                    if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"')) value = value.mid(1, value.size() - 2);
                    plain = value;
                }
            }
            auto name = extended.isEmpty() ? plain : extended;
            // filename* must encode a '/', so a decoded one is part of the title (3x-ui path-escapes its profile title there).
            if (extended.isEmpty()) name = name.mid(std::max(name.lastIndexOf('/'), name.lastIndexOf('\\')) + 1);
            name = name.trimmed();
            for (const auto &extension : {".yaml", ".yml", ".json", ".txt", ".conf"}) {
                if (name.endsWith(QLatin1String(extension), Qt::CaseInsensitive)) {
                    name.chop(static_cast<qsizetype>(qstrlen(extension)));
                    break;
                }
            }
            name = name.trimmed();
            static const QStringList generic = {"subscription", "sub", "config", "clash", "proxies", "profile", "profiles", "singbox", "sing-box"};
            if (name.size() > 64 || generic.contains(name, Qt::CaseInsensitive)) return {};
            return name;
        }

        // The body is the panel's placeholder or an error, so the group keeps its profiles.
        UpdateOutcome hwidRefusal(const std::shared_ptr<Configs::Group> &group, bool sentHwid, const HwidAnswer &hwid,
                                  const Configs::SubUserInfo &subInfo, GroupUpdater::Surface surface) {
            const int gid = group->id;
            auto outcome = groupUpdaterFailure(gid, UpdateOutcome::Failure::Fetch, {});
            auto &report = outcome.report;
            if (!sentHwid && hwid.required()) {
                outcome.error = QStringLiteral("The server serves only apps that send their HWID; the group was left unchanged.");
                report.addFatal(QCoreApplication::translate("Validation", "%1 serves its profiles only to apps that send this device's ID (HWID), so the group was left unchanged. Throne sends it only for the subscriptions you allow.").arg(group->name));
                report.addAction(QCoreApplication::translate("Validation", "Send HWID for this subscription"), [gid, surface] {
                    const auto target = Configs::dataManager->groupsRepo->GetGroup(gid);
                    if (target == nullptr || target->archive) return;
                    target->sub_options.send_hwid = Configs::sendHwid::on;
                    if (!Configs::dataManager->groupsRepo->Save(target)) return;
                    Engine::EngineEvents::GroupsChanged();
                    updater()->RefreshGroup(gid, surface);
                });
            } else if (hwid.limitReached) {
                outcome.error = QStringLiteral("The subscription's device limit is reached; the group was left unchanged.");
                report.addFatal(QCoreApplication::translate("Validation", "%1 refused this device because the subscription's device limit is reached, so the group was left unchanged. Remove a device in your provider's panel or bot, then update the group.").arg(group->name));
            } else if (hwid.blocked) {
                outcome.error = QStringLiteral("The server blocked this device; the group was left unchanged.");
                report.addFatal(QCoreApplication::translate("Validation", "%1 blocked this device, so the group was left unchanged.").arg(group->name));
            } else {
                outcome.error = QStringLiteral("The server did not accept this device's HWID; the group was left unchanged.");
                report.addFatal(QCoreApplication::translate("Validation", "%1 did not accept this device's ID (HWID), so the group was left unchanged.").arg(group->name));
            }
            if (subInfo.valid) {
                if (!subInfo.announce.isEmpty()) report.addFatal(QObject::tr("Announcement from %1: %2").arg(group->name, subInfo.announce));
                storeSubInfo(group, subInfo);
            }
            logImportReport(report);
            if (surface != GroupUpdater::Surface::Log) ShowImportReport(reportTitle(surface, group->name), report);
            return outcome;
        }

        // A one-off download has no group to send the HWID for.
        QString hwidImportRefusal(bool sentHwid, const HwidAnswer &hwid) {
            if (!sentHwid && hwid.required()) {
                return QCoreApplication::translate("Validation", "The server serves its profiles only to apps that send this device's ID (HWID). Add the URL as a subscription, then allow Send HWID for it.");
            }
            if (hwid.limitReached) return QCoreApplication::translate("Validation", "The server refused this device because the subscription's device limit is reached.");
            if (hwid.blocked) return QCoreApplication::translate("Validation", "The server blocked this device.");
            return QCoreApplication::translate("Validation", "The server did not accept this device's ID (HWID).");
        }

        // The documents name subscriptions they do not carry; one click adds them all.
        void offerLinkedSubscriptions(ImportReport &report) {
            const auto linked = report.linkedSubscriptions();
            if (linked.isEmpty()) return;
            report.addAction(QCoreApplication::translate("Validation", "Add %n linked subscription(s)", nullptr, static_cast<int>(linked.size())), [linked] {
                for (const auto &subscription : linked) updater()->SubscribeUrl(subscription.url, subscription.name);
            });
        }

        QString groupUpdaterLostText(int count) {
            return QCoreApplication::translate("Validation", "%n profile(s) could not be saved to the database.", nullptr, count);
        }

        void reportDeleteFailure() {
            // After a restore nothing is stored until the restart, which is no failure.
            if (Configs::dataManager->settingsRepo->noSave) return;
            PostNotice({NoticeLevel::Error, "Internal Error", "DB Error when deleting profiles, Please try again."});
        }

        QString notice(const QStringList &names, const QString &prefix, const QString &action) {
            if (names.size() >= 1000) return QStringLiteral("%1 %2 %3\n").arg(prefix, action).arg(names.size());
            QString result;
            for (const auto &name : names) {
                result += prefix;
                result += ' ';
                result += name;
                result += '\n';
            }
            return result;
        }

        QString keptNotice(const QList<int> &kept) {
            if (kept.isEmpty()) return {};
            QStringList names;
            forEachProfile(kept, [&names](const std::shared_ptr<Configs::Profile> &ent) { names << ent->outbound->DisplayTypeAndName(); });
            return "\n" + QObject::tr("Still in use, so kept instead of deleted:\n%1").arg(notice(names, "[=]", "kept"));
        }

        QString hopNotice(const QList<Configs::HopReference> &cleared) {
            if (cleared.isEmpty()) return {};
            QString text = "\n" + QObject::tr("These groups used a deleted profile as their front or landing proxy. It was removed from them, so they connect without it:");
            for (const auto &ref : cleared) {
                text += "\n" + (ref.role == Configs::HopRole::Front ? QObject::tr("%1 (front proxy)") : QObject::tr("%1 (landing proxy)")).arg(ref.groupName);
            }
            return text;
        }

        QString groupLabel(int gid) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            return group == nullptr ? Int2String(gid) : group->name;
        }

        // The text that opens with the panel's `#key: value` lines: the decoded body, or its first blob if it is several.
        QByteArray panelDetailsText(QByteArray body) {
            scan::unwrapDocument(body);
            const auto text = scan::view(body);
            const auto line = scan::trim(text.substr(0, text.find('\n')));
            // A comment like "//servers" is made of base64 characters too.
            const auto blob = line.starts_with("//") ? QByteArray() : scan::decodeBlob(line);
            return blob.isEmpty() ? body : blob;
        }

        QString decodeHeaderValue(const QString &raw) {
            QString str = raw.trimmed();
            if (str.startsWith("base64:", Qt::CaseInsensitive)) {
                QString payload = str.mid(7).trimmed();
                if (payload.isEmpty()) return QString();
                QByteArray decoded = QByteArray::fromBase64(payload.toUtf8(), 
                    QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
                if (decoded.isEmpty()) {
                    decoded = QByteArray::fromBase64(payload.toUtf8());
                }
                if (!decoded.isEmpty()) return QString::fromUtf8(decoded).trimmed();
                return QString();
            }
            return str;
        }

        // profile-update-interval is in hours; h/d/s suffixes are tolerated.
        int parseUpdateInterval(const QString &raw) {
            QString s = raw.trimmed().remove('"').remove('\'').toLower();
            qint64 unit = 3600;
            if (s.endsWith('h')) {
                s.chop(1);
            } else if (s.endsWith('d')) {
                s.chop(1);
                unit = 86400;
            } else if (s.endsWith('s')) {
                s.chop(1);
                unit = 1;
            }
            bool ok = false;
            const qint64 value = s.trimmed().toLongLong(&ok);
            if (!ok || value <= 0) return 0;
            constexpr qint64 kMaxHours = 24 * 366;
            return static_cast<int>(std::clamp<qint64>(std::min(value, kMaxHours * 3600) * unit / 3600, 1, kMaxHours));
        }

        // Each profile is listed under the first enabled action that claims it.
        DeleteOutcome removeFlagged(const QList<int> &ids, const Configs::SubscriptionOptions &options, QString &report) {
            if (!options.remove_duplicates && !options.remove_insecure && !options.remove_invalid) return {true, {}, {}};
            QList<std::shared_ptr<Configs::Profile>> profiles;
            forEachProfile(ids, [&profiles](const std::shared_ptr<Configs::Profile> &ent) { profiles << ent; });

            QSet<int> flagged;
            QList<int> doomed;
            QString sections;
            const auto collect = [&](const QString &heading, const auto &matches) {
                QStringList names;
                for (const auto &ent : profiles) {
                    if (flagged.contains(ent->id) || !matches(ent)) continue;
                    flagged.insert(ent->id);
                    doomed << ent->id;
                    names << ent->outbound->DisplayTypeAndName();
                }
                if (!names.isEmpty()) sections += "\n" + heading.arg(names.size()) + "\n" + notice(names, "[-]", "removed");
            };

            if (options.remove_duplicates) {
                QList<std::shared_ptr<Configs::Profile>> uniq;
                Configs::ProfileFilter::Uniq(profiles, uniq, false);
                QSet<int> keep;
                for (const auto &ent : uniq) keep.insert(ent->id);
                collect(QObject::tr("Removed %1 duplicate profiles:"),
                        [&keep](const std::shared_ptr<Configs::Profile> &ent) { return !keep.contains(ent->id); });
            }
            if (options.remove_insecure) {
                collect(QObject::tr("Removed %1 insecure profiles:"),
                        [](const std::shared_ptr<Configs::Profile> &ent) { return ent->outbound->EffectiveSecurity().isInsecure(); });
            }
            if (options.remove_invalid) {
                QList<int> unchecked;
                for (const auto &ent : profiles) {
                    if (!flagged.contains(ent->id)) unchecked << ent->id;
                }
                const auto checks = Configs::CheckProfiles(unchecked, true);
                if (!checks.unanswered.isEmpty()) {
                    MW_show_log(QObject::tr("Skipped removing invalid profiles: the core is unreachable."));
                } else {
                    collect(QObject::tr("Removed %1 invalid profiles:"),
                            [&checks](const std::shared_ptr<Configs::Profile> &ent) { return checks.invalid.contains(ent->id); });
                }
            }

            if (doomed.isEmpty()) return {true, {}, {}};
            const auto outcome = deleteProfiles(doomed);
            if (!outcome.ok) {
                reportDeleteFailure();
                return outcome;
            }
            report += sections;
            report += keptNotice(outcome.kept);
            report += hopNotice(outcome.clearedHops);
            return outcome;
        }

        DeleteOutcome removeUnavailableAndSort(const std::shared_ptr<Configs::Group> &group, const Configs::SubscriptionOptions &options,
                                               const Configs::PathKeys &failed, QString &report) {
            DeleteOutcome outcome;
            if (options.remove_unavailable) {
                QHash<int, QByteArray> otherHops;
                QList<int> doomed;
                QStringList names;
                forEachProfile(withoutSelectors(group->Profiles()), [&](const std::shared_ptr<Configs::Profile> &ent) {
                    // Only what this test found, and only with the settings it tested.
                    if (!ent->IsUnavailable() || Configs::PathKey(ent, &otherHops) != failed.value(ent->id)) return;
                    doomed << ent->id;
                    names << ent->outbound->DisplayTypeAndName();
                });
                if (!doomed.isEmpty()) {
                    outcome = deleteProfiles(doomed, {}, group->id);
                    if (!outcome.ok) {
                        reportDeleteFailure();
                        return {};
                    }
                    report += "\n" + QObject::tr("Removed %1 unavailable profiles:").arg(names.size()) + "\n" + notice(names, "[-]", "removed");
                    report += keptNotice(outcome.kept);
                    report += hopNotice(outcome.clearedHops);
                }
            }
            if (options.sort_by_latency) {
                group->SortProfiles({GroupSortMethod::ByLatency, false});
                Configs::dataManager->groupsRepo->Save(group);
            }
            return outcome;
        }

        struct CountryOutcome {
            bool ok = true;
            // Members with no known exit country; never removed, as a failed test is no verdict.
            QList<int> untested;
            QList<int> deleted;
            QList<int> kept;
            std::shared_ptr<Configs::Profile> stopped;
        };

        // Removes the members the country rules refuse, unless some still await their test and this is not the final pass.
        // A refused verdict is remembered only once its profile goes, so a refresh drops that content before it is imported.
        CountryOutcome applyCountryRules(const std::shared_ptr<Configs::Group> &group, const CountryRules &rules,
                                         QHash<QByteArray, QString> &verdicts, bool final, QString &report) {
            CountryOutcome outcome;
            QList<int> refused;
            QStringList refusedNames;
            QList<std::pair<QByteArray, QString>> refusedVerdicts;
            int accepted = 0;
            forEachProfile(withoutSelectors(group->Profiles()), [&](const std::shared_ptr<Configs::Profile> &ent) {
                const auto country = ent->test_country.trimmed().toUpper();
                if (country.isEmpty()) {
                    outcome.untested << ent->id;
                    return;
                }
                if (rules.accepts(country)) {
                    ++accepted;
                    verdicts.insert(contentKeyOf(*ent), country);
                    return;
                }
                refused << ent->id;
                refusedNames << ent->outbound->DisplayTypeAndName();
                refusedVerdicts.append({contentKeyOf(*ent), country});
            });

            const bool decide = !refused.isEmpty() && (final || outcome.untested.isEmpty());
            // Like a fetch the filters would empty: rules that accept none of the tested profiles are likelier wrong than meant.
            if (decide && accepted == 0) {
                report += "\n" + QObject::tr("The country rules accept none of the %1 tested profiles, so none were removed.").arg(refused.size());
            } else if (decide) {
                const auto deleted = deleteProfiles(refused, {}, group->id);
                if (!deleted.ok) {
                    reportDeleteFailure();
                    outcome.ok = false;
                    return outcome;
                }
                outcome.deleted = deleted.deleted;
                outcome.kept = deleted.kept;
                outcome.stopped = deleted.stopped;
                for (const auto &[key, country] : refusedVerdicts) verdicts.insert(key, country);
                report += "\n" + QObject::tr("Removed %1 profiles outside the country rules:").arg(refusedNames.size()) + "\n" + notice(refusedNames, "[-]", "removed");
                report += keptNotice(deleted.kept);
                report += hopNotice(deleted.clearedHops);
            }
            Configs::dataManager->groupsRepo->SetCountryVerdicts(group->id, verdicts);
            return outcome;
        }
    } // namespace

    AutoUpdatePlan ResolveAutoUpdate(const Configs::Group &group) {
        const auto &settings = Configs::dataManager->settingsRepo;
        if (group.url.isEmpty() || group.archive || group.skip_auto_update) return {};
        const auto &options = group.sub_options;
        // A group's own choices stand alone; inherited ones follow the global switch.
        const bool globalOn = settings->sub_auto_update >= 30;
        if (options.respect_server_interval.value_or(globalOn && settings->sub_respect_server_interval) &&
            group.sub_info.server_interval > 0) {
            return {static_cast<qint64>(group.sub_info.server_interval) * 3600, AutoUpdatePlan::Source::server};
        }
        if (options.update_interval > 0) {
            return {static_cast<qint64>(std::max(options.update_interval, 30)) * 60, AutoUpdatePlan::Source::group};
        }
        if (!globalOn) return {};
        return {static_cast<qint64>(settings->sub_auto_update) * 60, AutoUpdatePlan::Source::global};
    }

    RequestIdentity ResolveIdentity(const Configs::Group *group) {
        const auto &settings = Configs::dataManager->settingsRepo;
        RequestIdentity identity;
        identity.userAgent = settings->GetUserAgent();
        identity.sendHwid = settings->sub_send_hwid;
        identity.device = GetDeviceDetails();
        applyCustomHwidParams(identity.device, settings->sub_custom_hwid_params);
        identity.tlsVersion = static_cast<Configs::subTlsVersion>(
            std::clamp(settings->sub_tls_version, 0, static_cast<int>(Configs::subTlsVersion::tls13)));
        identity.httpVersion = static_cast<Configs::subHttpVersion>(
            std::clamp(settings->sub_http_version, 0, static_cast<int>(Configs::subHttpVersion::http11)));
        if (group == nullptr) return identity;

        const auto &options = group->sub_options;
        if (usableHeaderValue(options.user_agent)) identity.userAgent = options.user_agent;
        identity.tlsVersion = options.tls_version.value_or(identity.tlsVersion);
        identity.httpVersion = options.http_version.value_or(identity.httpVersion);
        if (options.send_hwid != Configs::sendHwid::keepDefault) identity.sendHwid = options.send_hwid == Configs::sendHwid::on;
        const auto take = [](QString &field, const QString &value) {
            if (usableHeaderValue(value)) field = value;
        };
        take(identity.device.hwid, options.hwid);
        take(identity.device.os, options.hwid_os);
        take(identity.device.osVersion, options.hwid_os_version);
        take(identity.device.model, options.hwid_model);
        return identity;
    }

    GroupUpdater *updater() {
        static auto *instance = new GroupUpdater;
        return instance;
    }

    void GroupUpdater::SetUrlTester(UrlTester tester) {
        QMutexLocker locker(&mutex);
        urlTester = std::move(tester);
    }

    void GroupUpdater::SetCountryTester(CountryTester tester) {
        QMutexLocker locker(&mutex);
        countryTester = std::move(tester);
    }

    void GroupUpdater::RefreshGroup(int gid, Surface surface) {
        QMutexLocker locker(&mutex);
        if (pending.contains(gid)) {
            locker.unlock();
            MW_show_log(QObject::tr("Subscription update already queued: %1").arg(groupLabel(gid)));
            return;
        }
        pending.insert(gid);
        enqueueLocked(refreshJob(gid, false, surface));
    }

    void GroupUpdater::RefreshWithOutcome(int gid, Surface surface, const OutcomeFinish &done) {
        // Refused here: drain only clears pending for a gid >= 0, so such a job would never end.
        if (gid < 0) {
            if (done != nullptr) done(groupUpdaterMissingGroup(gid));
            return;
        }
        QMutexLocker locker(&mutex);
        if (done != nullptr) waiters[gid].append(done);
        if (pending.contains(gid)) return;
        pending.insert(gid);
        enqueueLocked(refreshJob(gid, false, surface));
    }

    bool GroupUpdater::IsBusy(int gid) {
        QMutexLocker locker(&mutex);
        return pending.contains(gid);
    }

    bool GroupUpdater::IsIdle() {
        QMutexLocker locker(&mutex);
        return !running && queue.isEmpty();
    }

    void GroupUpdater::RefreshAll(bool onlyAllowed) {
        QMutexLocker locker(&mutex);
        if (pendingBatch > 0) {
            locker.unlock();
            MW_show_log("The last subscription update has not exited.");
            return;
        }
        for (const int gid : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (group == nullptr || group->url.isEmpty() || group->archive || (onlyAllowed && group->skip_auto_update)) continue;
            if (pending.contains(gid)) continue;
            pending.insert(gid);
            ++pendingBatch;
            enqueueLocked(refreshJob(gid, true, Surface::Log));
        }
    }

    qint64 GroupUpdater::autoUpdateDue(const Configs::Group &group, qint64 interval) const {
        // A failed attempt waits the interval too, so a dead URL is not re-fetched on every poll.
        const qint64 last = std::max(group.sub_last_update, autoAttempts.value(group.id, 0));
        return last <= 0 ? 0 : last + interval;
    }

    void GroupUpdater::CheckAutoUpdate() {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        for (const int gid : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (group == nullptr) continue;
            const auto plan = ResolveAutoUpdate(*group);
            if (plan.interval <= 0 || autoUpdateDue(*group, plan.interval) > now) continue;
            autoAttempts[gid] = now;
            RefreshGroup(gid, Surface::Log);
        }
    }

    qint64 GroupUpdater::NextAutoUpdate() const {
        qint64 next = -1;
        for (const int gid : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (group == nullptr) continue;
            const auto plan = ResolveAutoUpdate(*group);
            if (plan.interval <= 0) continue;
            const qint64 due = autoUpdateDue(*group, plan.interval);
            if (next < 0 || due < next) next = due;
        }
        return next;
    }

    namespace {
        // ssconf:// is a display shorthand for https://; the stored url keeps whatever the user typed.
        QString normalizeSubscriptionUrl(const QString &url) {
            auto normalized = url.trimmed();
            if (normalized.startsWith(QLatin1String("ssconf://"), Qt::CaseInsensitive)) normalized.replace(0, 9, QLatin1String("https://"));
            const auto hash = normalized.indexOf(QLatin1Char('#'));
            if (hash >= 0) normalized.truncate(hash);
            return normalized;
        }

        QString subscriptionFragmentName(const QString &url) {
            const auto hash = url.trimmed().indexOf(QLatin1Char('#'));
            if (hash < 0) return QString();
            return QUrl::fromPercentEncoding(url.trimmed().mid(hash + 1).toUtf8()).trimmed();
        }
    }

    void GroupUpdater::SubscribeUrl(const QString &url, const QString &name, bool autoUpdate) {
        auto group = Configs::GroupsRepo::NewGroup();
        group->url = url.trimmed();
        const auto fragmentName = subscriptionFragmentName(group->url);
        group->name = !name.trimmed().isEmpty() ? name.trimmed()
                   : !fragmentName.isEmpty() ? fragmentName
                   : QUrl(normalizeSubscriptionUrl(group->url)).host();
        group->skip_auto_update = !autoUpdate;
        // Stored before the download: a failed one is fixed through the group's own TLS, HTTP and User Agent settings.
        if (!Configs::dataManager->groupsRepo->AddGroup(group)) {
            ImportReport report;
            report.addFatal(QObject::tr("The changes could not be saved."));
            ShowImportReport(reportTitle(Surface::Report, group->name), report);
            return;
        }
        Engine::EngineEvents::GroupsChanged();
        Engine::EngineEvents::SubscriptionNewGroup(group->id);
        RefreshGroup(group->id, Surface::Report);
    }

    void GroupUpdater::enqueueImport(int gid, const OutcomeFinish &done, const std::function<UpdateOutcome()> &import) {
        const auto outcome = groupUpdaterUnfinished(gid, QStringLiteral("The import failed unexpectedly."));
        enqueue({-1, false, [=, this] {
            const auto groupGone = [gid] { return Configs::dataManager->groupsRepo->GetGroup(gid) == nullptr; };
            if (!groupGone()) *outcome = import();
            auto &report = outcome->report;
            if (groupGone()) {
                *outcome = groupUpdaterMissingGroup(gid);
                report.addFatal(QObject::tr("This group no longer exists."));
            }
            if (report.hasProblems()) logImportReport(report);
            if (done == nullptr && report.hasProblems()) {
                offerLinkedSubscriptions(report);
                ShowImportReport(QCoreApplication::translate("Validation", "Import"), report);
            } else if (done == nullptr) {
                MW_show_log(MainWindowTr::tr("Imported %1 profile(s)").arg(report.imported()));
            }
            if (outcome->ok()) Engine::EngineEvents::SubscriptionFinished();
            emit asyncUpdateCallback(gid);
        }, groupUpdaterDeliver(outcome, done)});
    }

    void GroupUpdater::ImportUrl(int gid, const QString &url, const OutcomeFinish &done) {
        const auto content = url.trimmed();
        const auto requestUrl = normalizeSubscriptionUrl(content);
        enqueueImport(gid, done, [=, this] {
            QByteArray body;
            Configs::SubUserInfo subInfo;
            QString error;
            FetchAnswer answer;
            const auto identity = ResolveIdentity(nullptr);
            const bool fetched = fetch(content, QUrl(requestUrl).host(), identity, body, subInfo, &error, &answer);
            const bool refused = answer.hwid.refused();
            if (fetched && !refused) {
                const auto emptyReason = groupUpdaterWebPageReason(body);
                auto outcome = importDocuments(gid, {std::move(body)}, true, emptyReason);
                outcome.report.redact([&](const QString &s) { return withoutUrls(s, requestUrl); });
                outcome.error = withoutUrls(outcome.error, requestUrl);
                return outcome;
            }
            auto outcome = groupUpdaterFailure(gid, UpdateOutcome::Failure::Fetch,
                                               refused ? QStringLiteral("The server refused to serve this device (HWID); nothing was imported.")
                                                       : groupUpdaterFetchError(error));
            outcome.report.addFatal(refused ? hwidImportRefusal(identity.sendHwid, answer.hwid) : fetchFailure(error));
            outcome.report.redact([&](const QString &s) { return withoutUrls(s, requestUrl); });
            return outcome;
        });
    }

    void GroupUpdater::ImportText(int gid, const QString &text, const OutcomeFinish &done) {
        QByteArray body = text.toUtf8();
        enqueueImport(gid, done, [=, this]() mutable { return importDocuments(gid, {std::move(body)}, false); });
    }

    void GroupUpdater::ImportFiles(int gid, const QList<ImportFile> &files) {
        if (files.isEmpty()) return;
        QList<QByteArray> documents;
        QStringList names;
        for (const auto &file : files) {
            documents << file.text.trimmed().toUtf8();
            names << file.name.trimmed();
        }
        enqueueImport(gid, nullptr, [=, this]() mutable { return importDocuments(gid, std::move(documents), false, {}, names); });
    }

    void GroupUpdater::CloneProfiles(int gid, const QList<int> &ids) {
        // A direct copy, not a link round trip: links refuse the types whose state only means something here.
        struct CloneSource {
            QString type;
            QString name;
            QJsonObject outbound;
            Configs::EndpointSource endpoint;
            QString display;
        };
        QList<CloneSource> sources;
        for (const auto &ent : Configs::dataManager->profilesRepo->GetProfileBatch(ids)) {
            if (ent == nullptr || ent->outbound == nullptr) continue;
            sources.append({ent->type, ent->name, ent->outbound->ExportToJson(), ent->endpoint, ent->outbound->DisplayTypeAndName()});
        }
        enqueueImport(gid, nullptr, [=] {
            ImportSink sink(gid, nullptr);
            for (const auto &source : sources) {
                auto clone = Configs::ProfilesRepo::NewProfile(source.type);
                if (clone->outbound == nullptr || clone->outbound->invalid || !clone->outbound->ParseFromJson(source.outbound)) {
                    MW_show_log(QCoreApplication::translate("Validation", "Could not copy %1.").arg(source.display));
                    continue;
                }
                clone->name = source.name;
                clone->endpoint = source.endpoint;
                sink.add(std::move(clone));
            }
            sink.finish();
            UpdateOutcome outcome;
            outcome.report.setImported(sink.stored());
            if (sink.lost() > 0) outcome.report.addFatal(groupUpdaterLostText(sink.lost()));
            return outcome;
        });
    }

    GroupUpdater::Job GroupUpdater::refreshJob(int gid, bool batch, Surface surface) {
        const auto outcome = groupUpdaterUnfinished(gid, QStringLiteral("The update failed unexpectedly."));
        return {gid, batch, [=, this] {
            *outcome = refresh(gid, surface);
            emit asyncUpdateCallback(gid);
        }, nullptr, outcome};
    }

    void GroupUpdater::enqueue(Job job) {
        QMutexLocker locker(&mutex);
        enqueueLocked(std::move(job));
    }

    void GroupUpdater::enqueueLocked(Job job) {
        queue.append(std::move(job));
        if (running) return;
        running = true;
        runOnNewThread([this] { drain(); });
    }

    void GroupUpdater::drain() {
        for (;;) {
            Job job;
            {
                QMutexLocker locker(&mutex);
                if (queue.isEmpty()) {
                    running = false;
                    return;
                }
                job = queue.takeFirst();
            }
            const auto guarded = [](const std::function<void()> &step) {
                try {
                    step();
                } catch (const std::exception &ex) {
                    MW_show_log(QString("Subscription task failed: %1").arg(ex.what()));
                } catch (...) {
                    MW_show_log("Subscription task failed.");
                }
            };
            guarded(job.run);
            // A request of the API waits for finish, so it must run even after a throw.
            if (job.finish != nullptr) guarded(job.finish);
            QList<OutcomeFinish> waiting;
            {
                QMutexLocker locker(&mutex);
                if (job.gid >= 0) {
                    pending.remove(job.gid);
                    // Taken with the pending mark: a later RefreshWithOutcome queues a new job instead of joining this one.
                    waiting = waiters.take(job.gid);
                }
                if (job.batch) --pendingBatch;
            }
            for (const auto &done : waiting) guarded([&] { done(*job.outcome); });
        }
    }

    bool GroupUpdater::fetch(const QString &url, const QString &name, const RequestIdentity &identity, QByteArray &body,
                             Configs::SubUserInfo &subInfo, QString *error, FetchAnswer *answer) {
        MW_show_log(">>>>>>>> " + QObject::tr("Requesting subscription: %1").arg(name));
        HttpGetOptions options;
        options.maxBytes = kMaxSubscriptionBytes;
        options.userAgent = identity.userAgent;
        options.headers = identityHeaders(identity);
        options.tlsProtocol = tlsProtocolOf(identity.tlsVersion);
        options.http2 = identity.httpVersion != Configs::subHttpVersion::http11;
        const QString requestUrl = normalizeSubscriptionUrl(url);
        auto resp = NetworkRequestHelper::HttpGet(requestUrl, options);
        if (answer != nullptr) answer->hwid = hwidAnswerOf(resp);
        if (!resp.error.isEmpty()) {
            const auto reason = withoutUrls(resp.error, requestUrl);
            MW_show_log("<<<<<<<< " + QObject::tr("Requesting subscription %1 error: %2").arg(name, reason + "\n" + withoutUrls(QString::fromUtf8(resp.data), requestUrl)));
            if (error != nullptr) *error = reason;
            return false;
        }
        body = std::move(resp.data);
        if (answer != nullptr) {
            answer->routing = NetworkRequestHelper::GetHeader(resp.header, "routing").trimmed();
            answer->fileName = dispositionName(NetworkRequestHelper::GetHeader(resp.header, "Content-Disposition"));
        }

        const QString userInfoHeader = NetworkRequestHelper::GetHeader(resp.header, "Subscription-UserInfo");
        if (!userInfoHeader.isEmpty()) subInfo = Configs::ParseSubUserInfo(userInfoHeader);
        bool userInfoSeen = subInfo.valid;

        QString intervalHeader = NetworkRequestHelper::GetHeader(resp.header, "profile-update-interval");
        if (intervalHeader.isEmpty()) intervalHeader = NetworkRequestHelper::GetHeader(resp.header, "x-profile-update-interval");
        if (const int hours = parseUpdateInterval(intervalHeader); hours > 0) {
            subInfo.server_interval = hours;
            subInfo.valid = true;
        }

        QString profileTitle = decodeHeaderValue(NetworkRequestHelper::GetHeader(resp.header, "Profile-Title"));
        if (!profileTitle.isEmpty()) {
            subInfo.title = profileTitle;
            subInfo.valid = true;
        }

        QString webPageUrl = NetworkRequestHelper::GetHeader(resp.header, "Profile-Web-Page-Url");
        if (!webPageUrl.isEmpty()) {
            subInfo.web_url = webPageUrl;
            subInfo.valid = true;
        }

        const QString supportUrl = NetworkRequestHelper::GetHeader(resp.header, "Support-Url");
        if (!supportUrl.isEmpty()) {
            subInfo.support_url = supportUrl;
            subInfo.valid = true;
        }

        QString announceMsg = decodeHeaderValue(NetworkRequestHelper::GetHeader(resp.header, "Announce"));
        if (!announceMsg.isEmpty()) {
            subInfo.announce = announceMsg;
            subInfo.valid = true;
        }

        // Unix seconds of the next traffic reset (Remnawave).
        bool refillOk = false;
        const qint64 refill = NetworkRequestHelper::GetHeader(resp.header, "subscription-refill-date").trimmed().toLongLong(&refillOk);
        if (refillOk && refill > 0) {
            MW_show_log(QObject::tr("Subscription traffic of %1 resets on %2").arg(name, QLocale().toString(QDateTime::fromSecsSinceEpoch(refill), QLocale::ShortFormat)));
            subInfo.refill = refill;
            subInfo.valid = true;
        }

        const auto details = panelDetailsText(body);
        scan::forEachLine(scan::view(details), [&](std::string_view rawLine) -> bool {
            auto line = scan::trim(rawLine);
            if (line.empty()) return true;
            if (!line.starts_with('#') && !line.starts_with("//")) return false;

            std::string_view comment = line.starts_with("//") ? line.substr(2) : line.substr(1);
            comment = scan::trim(comment);

            const auto colon = comment.find(':');
            if (colon == std::string_view::npos) return true;

            const auto key = scan::trim(comment.substr(0, colon));
            const auto val = scan::trim(comment.substr(colon + 1));
            const QString valStr = QString::fromUtf8(val.data(), static_cast<qsizetype>(val.size()));

            if (!userInfoSeen && scan::startsWithNoCase(key, "subscription-userinfo")) {
                if (const auto parsed = Configs::ParseSubUserInfo(valStr); parsed.valid) {
                    subInfo.upload = parsed.upload;
                    subInfo.download = parsed.download;
                    subInfo.total = parsed.total;
                    subInfo.expire = parsed.expire;
                    subInfo.has_quota = parsed.has_quota;
                    subInfo.valid = true;
                    userInfoSeen = true;
                }
            } else if (subInfo.server_interval == 0 && scan::startsWithNoCase(key, "profile-update-interval")) {
                int hours = parseUpdateInterval(valStr);
                if (hours > 0) {
                    subInfo.server_interval = hours;
                    subInfo.valid = true;
                }
            } else if (subInfo.title.isEmpty() && scan::startsWithNoCase(key, "profile-title")) {
                subInfo.title = decodeHeaderValue(valStr);
                if (!subInfo.title.isEmpty()) subInfo.valid = true;
            } else if (subInfo.web_url.isEmpty() && scan::startsWithNoCase(key, "profile-web-page-url")) {
                subInfo.web_url = valStr;
                if (!subInfo.web_url.isEmpty()) subInfo.valid = true;
            } else if (subInfo.support_url.isEmpty() && scan::startsWithNoCase(key, "support-url")) {
                subInfo.support_url = valStr;
                if (!subInfo.support_url.isEmpty()) subInfo.valid = true;
            } else if (subInfo.announce.isEmpty() && (scan::startsWithNoCase(key, "announce") || scan::startsWithNoCase(key, "notice"))) {
                subInfo.announce = decodeHeaderValue(valStr);
                if (!subInfo.announce.isEmpty()) subInfo.valid = true;
            }

            return true;
        });

        MW_show_log("<<<<<<<< " + QObject::tr("Subscription request fininshed: %1").arg(name));
        if (subInfo.server_interval > 0) {
            MW_show_log(QObject::tr("Subscription server update interval: %1 hour(s)").arg(subInfo.server_interval));
        }
        return true;
    }

    UpdateOutcome GroupUpdater::importDocuments(int gid, QList<QByteArray> documents, bool downloaded, const QString &emptyReason, const QStringList &fileNames) {
        ImportSink sink(gid, nullptr);
        ImportReport report;
        auto parseSink = sinkFor(sink, report);
        parseSink.offerAddresses = !downloaded;

        MW_show_log(">>>>>>>> " + QObject::tr("Processing subscription data..."));
        for (qsizetype i = 0; i < documents.size(); ++i) {
            ParseDocument(std::move(documents[i]), parseSink, fileNames.value(i));
        }
        sink.finish();
        MW_show_log(">>>>>>>> " + QObject::tr("Process complete, applying..."));

        const int count = sink.stored();
        const int lost = sink.lost();
        report.setImported(count);
        if (lost > 0) report.addFatal(groupUpdaterLostText(lost));
        if (count == 0) {
            if (!emptyReason.isEmpty()) report.addFatal(emptyReason);
            else if (!report.hasProblems()) report.addFatal(QCoreApplication::translate("Validation", "No profiles were found."));
        }

        UpdateOutcome outcome;
        outcome.gid = gid;
        if (count == 0 && lost > 0) {
            outcome.failure = UpdateOutcome::Failure::Database;
            outcome.error = QStringLiteral("The profiles could not be saved to the database.");
        } else if (count == 0) {
            outcome.failure = UpdateOutcome::Failure::Empty;
            outcome.error = !emptyReason.isEmpty() ? emptyReason : report.fatalReasons().value(0, QStringLiteral("No profiles were found."));
        } else {
            outcome.addedIds = sink.storedIds();
        }
        outcome.report = std::move(report);
        return outcome;
    }

    UpdateOutcome GroupUpdater::refresh(int gid, Surface surface) {
        auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (group == nullptr) return groupUpdaterMissingGroup(gid);
        if (group->archive) return groupUpdaterFailure(gid, UpdateOutcome::Failure::NoGroup, QStringLiteral("The group is archived."));

        const QString url = group->url.trimmed();
        QByteArray body;
        Configs::SubUserInfo subInfo;
        QString error;
        FetchAnswer answer;
        const auto identity = ResolveIdentity(group.get());
        const bool fetched = fetch(url, group->name, identity, body, subInfo, &error, &answer);
        // A new subscription still named after its host takes the server's file name (Remnawave: the user name).
        if (fetched && surface == Surface::Report && !answer.fileName.isEmpty() && group->name == QUrl(normalizeSubscriptionUrl(url)).host()) {
            runOnUiThreadAndWait([&] { group->name = answer.fileName; });
            if (Configs::dataManager->groupsRepo->Save(group)) Engine::EngineEvents::GroupsChanged();
        }
        if (answer.hwid.refused()) return hwidRefusal(group, identity.sendHwid, answer.hwid, subInfo, surface);
        QString routing = answer.routing;
        if (!fetched) {
            auto outcome = groupUpdaterFailure(gid, UpdateOutcome::Failure::Fetch, groupUpdaterFetchError(error));
            outcome.report.addFatal(fetchFailure(error));
            if (surface == Surface::Report) {
                outcome.report.addFatal(QCoreApplication::translate("Validation", "The group %1 was created, but its first download failed. Update it to try again; if the download keeps failing, try another TLS version, HTTP version or User Agent in the group's Advanced settings.").arg(group->name));
            }
            if (surface != Surface::Log) ShowImportReport(reportTitle(surface, group->name), outcome.report);
            return outcome;
        }
        const bool importRoute = group->import_sub_route;
        // "off" means the header carries nothing; the link may then sit in the body instead.
        if (importRoute && (routing.isEmpty() || routing.compare(QLatin1String("off"), Qt::CaseInsensitive) == 0)) {
            if (const auto shipped = ShippedRoutingLink(body); !shipped.isEmpty()) routing = shipped;
        }
        UpdateOutcome outcome;
        outcome.gid = gid;
        applyRefresh(group, url, std::move(body), subInfo, surface, outcome);
        if (importRoute && outcome.ok()) RouteUpdate::ImportSubscriptionRoute(gid, routing);
        return outcome;
    }

    void GroupUpdater::applyRefresh(const std::shared_ptr<Configs::Group> &group, const QString &url, QByteArray body,
                                    const Configs::SubUserInfo &subInfo, Surface surface, UpdateOutcome &result) {
        auto &settings = Configs::dataManager->settingsRepo;
        auto &profilesRepo = Configs::dataManager->profilesRepo;
        auto &groupsRepo = Configs::dataManager->groupsRepo;
        const int gid = group->id;
        const auto options = group->sub_options;
        const auto requestUrl = normalizeSubscriptionUrl(url);

        if (group->url.trimmed() != url) {
            MW_show_log(QObject::tr("The URL of %1 changed during the update, so the result was discarded.").arg(group->name));
            result.failure = UpdateOutcome::Failure::Fetch;
            result.error = QStringLiteral("The subscription URL changed during the update.");
            return;
        }

        const ImportFilter filter(options);
        for (const auto &warning : filter.warnings()) MW_show_log(QObject::tr("Filters of %1: %2").arg(group->name, warning));
        const bool countryRules = filter.countries().active();
        auto verdicts = countryRules ? groupsRepo->CountryVerdicts(gid) : QHash<QByteArray, QString>{};

        // Not a single profile is far likelier a broken or blocked response than an emptied subscription: touch nothing.
        ImportReport probeReport;
        const auto probe = probeDocument(body, probeReport, filter, verdicts);
        if (probe.found == 0) {
            if (looksLikeWebPage(body)) {
                probeReport.addFatal(QObject::tr("The server returned a web page instead of a subscription. If it is a CAPTCHA or a bot check, try another TLS version, HTTP version or User Agent in the group's Advanced settings."));
            }
            // Panels answer a device or quota limit with an empty list and an announcement saying why.
            if (subInfo.valid) {
                if (!subInfo.announce.isEmpty()) probeReport.addFatal(QObject::tr("Announcement from %1: %2").arg(group->name, subInfo.announce));
                storeSubInfo(group, subInfo);
            }
            probeReport.addFatal(QObject::tr("No profiles found in the subscription: %1 was left unchanged.").arg(group->name));
            probeReport.redact([&](const QString &s) { return withoutUrls(s, requestUrl); });
            logImportReport(probeReport);
            offerLinkedSubscriptions(probeReport);
            if (surface != Surface::Log) ShowImportReport(reportTitle(surface, group->name), probeReport);
            result.failure = UpdateOutcome::Failure::Empty;
            result.error = probeReport.fatalReasons().join('\n');
            result.report = std::move(probeReport);
            return;
        }
        // Likewise when the filters leave nothing: a provider renaming its servers must not empty the group.
        if (probe.kept == 0) {
            if (subInfo.valid) storeSubInfo(group, subInfo);
            ImportReport filteredReport;
            filteredReport.addFatal(QObject::tr("The filters of %1 remove all %2 profiles of the subscription, so the group was left unchanged.")
                                        .arg(group->name)
                                        .arg(probe.found));
            logImportReport(filteredReport);
            if (surface != Surface::Log) ShowImportReport(reportTitle(surface, group->name), filteredReport);
            result.failure = UpdateOutcome::Failure::Empty;
            result.error = QStringLiteral("The filters remove every profile of the subscription, so the group was left unchanged.");
            result.report = std::move(filteredReport);
            return;
        }

        storeSubInfo(group, subInfo);

        // Auto selectors stay out of the diff and keep their places in the listing.
        const auto members = [&group] { return withoutSelectors(group->Profiles()); };
        const auto selectorIds = profilesRepo->GetProfileIdsByType("autoselector");
        const QSet<int> selectors(selectorIds.begin(), selectorIds.end());
        QList<QPair<int, int>> sticky;
        const auto listed = group->Profiles();
        for (int i = 0; i < listed.size(); i++) {
            if (selectors.contains(listed[i])) sticky << qMakePair(i, listed[i]);
        }

        // Ids a running auto selector can no longer trust: deleted, or same id with new settings.
        QList<int> disturbed;
        QSet<int> keptIds;
        bool deleteFailed = false;
        bool cleared = false;
        std::shared_ptr<Configs::Profile> stoppedRunning;
        int updatedRunning = -1;
        QList<Configs::HopReference> clearedHops;
        // A stall depends on the user's network, so it costs no server. The filters win over keep_working.
        const auto staysAnyway = [&](const std::shared_ptr<Configs::Profile> &ent) {
            return options.keep_working && (ent->IsWorking() || ent->latency == Configs::kLatencyStalled)
                   && filter.judge(*ent, ent->test_country) == ImportFilter::Verdict::Keep;
        };
        if (settings->sub_clear) {
            MW_show_log(QObject::tr("Clearing profiles..."));
            auto doomed = members();
            if (options.keep_working) {
                QSet<int> working;
                forEachProfile(doomed, [&](const std::shared_ptr<Configs::Profile> &ent) {
                    if (staysAnyway(ent)) working.insert(ent->id);
                });
                doomed.removeIf([&working](int id) { return working.contains(id); });
            }
            const auto outcome = deleteProfiles(doomed);
            if (!outcome.ok) {
                reportDeleteFailure();
                result.failure = UpdateOutcome::Failure::Database;
                result.error = QStringLiteral("The old profiles could not be deleted from the database.");
                return;
            }
            disturbed = outcome.deleted;
            stoppedRunning = outcome.stopped;
            clearedHops = outcome.clearedHops;
            result.removed = static_cast<int>(outcome.deleted.size());
            // A survivor still belongs to the subscription: fall through to the diff.
            cleared = members().isEmpty();
        }

        QList<OldEntry> old;
        QSet<int> working;
        if (!cleared) {
            forEachProfile(members(), [&](const std::shared_ptr<Configs::Profile> &ent) {
                old.append({ent->id, {contentKeyOf(*ent), identityKeyOf(*ent)}, ent->outbound->DisplayTypeAndName(), ent->outbound->name});
                if (staysAnyway(ent)) working.insert(ent->id);
            });
        }
        ContentIndex index(old);
        ImportSink sink(gid, cleared ? nullptr : &index);
        ImportReport report;

        // A filtered-out profile never reaches the database; an old one that no longer passes goes stale below.
        int filteredOut = 0;
        QSet<QByteArray> arrived;
        auto parseSink = sinkFor(sink, report);
        if (filter.active()) {
            const bool keyed = countryRules || !cleared;
            parseSink.profile = [&](std::shared_ptr<Configs::Profile> ent) {
                auto key = keyed ? contentKeyOf(*ent) : QByteArray();
                if (countryRules) arrived.insert(key);
                if (!admitted(filter, verdicts, *ent, key)) {
                    ++filteredOut;
                    return;
                }
                sink.add(std::move(ent), std::move(key));
            };
        }

        MW_show_log(">>>>>>>> " + QObject::tr("Processing subscription data..."));
        ParseDocument(std::move(body), parseSink);
        sink.flush();

        // Ends an update the database refused, before the order or an old profile changes.
        const auto giveUp = [&](int unsaved) {
            auto arrivals = sink.addedIds();
            // Beside the old profiles the arrivals would show every server twice. In a new or cleared group they are all there is.
            if (result.removed == 0 && !old.isEmpty() && deleteProfiles(arrivals, {arrivals.cbegin(), arrivals.cend()}).ok) arrivals.clear();
            report.setImported(result.added = static_cast<int>(arrivals.size()));
            report.addFatal(groupUpdaterLostText(unsaved));
            report.redact([&](const QString &s) { return withoutUrls(s, requestUrl); });
            logImportReport(report);
            if (surface != Surface::Log) ShowImportReport(reportTitle(surface, group->name), report);
            if (stoppedRunning != nullptr) reconnectSuccessor(members(), stoppedRunning);
            else if (updatedRunning >= 0) reconnectUpdated(updatedRunning);
            Engine::EngineEvents::SubscriptionGroupChanged(gid, disturbed);
            Engine::EngineEvents::SubscriptionFinished();
            result.failure = UpdateOutcome::Failure::Database;
            result.error = QStringLiteral("The subscription's profiles could not be saved to the database.");
            result.report = std::move(report);
        };
        if (sink.lost() > 0) return giveUp(sink.lost());

        // Verdicts for content the subscription no longer sends would only grow the table.
        if (countryRules) verdicts.removeIf([&arrived](const QHash<QByteArray, QString>::iterator it) { return !arrived.contains(it.key()); });
        MW_show_log(">>>>>>>> " + QObject::tr("Process complete, applying..."));
        report.setImported(sink.stored());

        QString change_text;
        if (cleared) {
            result.added = sink.stored();
            if (sink.entries.size() >= 1000) {
                change_text += "[+] " + Int2String(sink.entries.size()) + " profiles\n";
            } else {
                for (const auto &entry : sink.entries) change_text += "[+] " + entry.display + "\n";
            }
        } else {
            const auto plan = Reconcile(old, sink.entries, index);
            result.added = static_cast<int>(plan.added.size());
            result.updated = static_cast<int>(plan.updates.size());
            QSet<int> carriers;
            QList<Takeover> takeovers;
            for (const auto &[oldId, newId, byName] : plan.updates) {
                carriers.insert(newId);
                const auto live = profilesRepo->GetProfile(oldId);
                const auto arrival = profilesRepo->GetProfile(newId);
                if (live != nullptr && arrival != nullptr) takeovers.append({live, arrival, byName, {}});
            }
            const auto stored = storeTakeovers(takeovers);
            const auto held = Engine::Lifecycle::HeldProfileIds();
            bool usedByRunning = false;
            for (qsizetype i = 0; i < stored; ++i) {
                const int id = takeovers[i].live->id;
                disturbed << id;
                if (!takeovers[i].byName) continue;
                if (held.contains(id)) updatedRunning = id;
                else if (Configs::RunningUsesProfile(id)) usedByRunning = true;
            }
            if (usedByRunning && !runningSelectorRebuilds(gid, disturbed)) Engine::EngineEvents::ProfileRestartNeeded();
            if (stored < takeovers.size()) return giveUp(static_cast<int>(takeovers.size() - stored));

            QList<int> stale;
            QList<int> keptWorking;
            for (int id : plan.stale) (working.contains(id) ? keptWorking : stale) << id;

            const auto previousOrder = group->Profiles();
            // Before the new order: rows and listing shrink together, so a refused delete leaves no unlisted row behind.
            const auto outcome = deleteProfiles(stale, carriers);
            if (!outcome.ok) {
                reportDeleteFailure();
                deleteFailed = true;
            }
            disturbed << outcome.deleted;
            if (outcome.stopped != nullptr) stoppedRunning = outcome.stopped;
            clearedHops << outcome.clearedHops;
            // stale also lists the fresh rows that only carried an update into an old id.
            const QSet<int> deletedIds(outcome.deleted.begin(), outcome.deleted.end());
            for (const auto &entry : old) {
                if (deletedIds.contains(entry.id)) ++result.removed;
            }
            for (int id : outcome.kept) keptIds << id;
            for (int id : keptWorking) keptIds << id;

            auto order = plan.order;
            for (const auto &[position, id] : sticky) order.insert(std::min<qsizetype>(position, order.size()), id);
            const auto restore = [&](int id) {
                if (order.contains(id)) return false;
                const auto position = previousOrder.indexOf(id);
                order.insert(position < 0 ? order.size() : std::min<qsizetype>(position, order.size()), id);
                return true;
            };
            if (!outcome.ok) {
                for (int id : stale) restore(id);
            }
            QString notice_kept;
            for (int id : outcome.kept) {
                if (!restore(id)) continue;
                if (const auto ent = profilesRepo->GetProfile(id); ent != nullptr) {
                    notice_kept += "[=] " + ent->outbound->DisplayTypeAndName() + "\n";
                }
            }
            QStringList workingNames;
            for (int id : keptWorking) {
                if (!restore(id)) continue;
                if (const auto ent = profilesRepo->GetProfile(id); ent != nullptr) workingNames << ent->outbound->DisplayTypeAndName();
            }
            // The subscription's order becomes the arrangement, otherwise a saved one would hold every arrival back at the end.
            // Pins stay the user's: deleted ones dropped out with their rows, the rest keep their place above it.
            group->SetArrangement(order);
            groupsRepo->Save(group);

            auto deletedNames = plan.deleted;
            if (!outcome.ok) {
                deletedNames.clear();
            } else if (!keptWorking.isEmpty()) {
                const QSet<int> doomed(stale.begin(), stale.end());
                deletedNames.clear();
                for (const auto &entry : old) {
                    if (doomed.contains(entry.id)) deletedNames << entry.display;
                }
            }

            change_text = "\n" + QObject::tr("Added %1 profiles:\n%2\nUpdated %3 profiles:\n%4\nDeleted %5 Profiles:\n%6")
                                     .arg(plan.added.size())
                                     .arg(notice(plan.added, "[+]", "added"))
                                     .arg(plan.updates.size())
                                     .arg(notice(plan.updated, "[~]", "updated"))
                                     .arg(deletedNames.size())
                                     .arg(notice(deletedNames, "[-]", "deleted"));
            if (!notice_kept.isEmpty()) {
                change_text += "\n" + QObject::tr("Still in use, so kept instead of deleted:\n%1").arg(notice_kept);
            }
            if (!workingNames.isEmpty()) {
                change_text += "\n" + QObject::tr("Working, so kept instead of deleted:\n%1").arg(notice(workingNames, "[=]", "kept"));
            }
            if (plan.added.isEmpty() && plan.updates.isEmpty() && deletedNames.isEmpty() && keptWorking.isEmpty()) {
                change_text = QObject::tr("Nothing");
            }
        }
        change_text += hopNotice(clearedHops);
        if (filteredOut > 0) change_text += "\n" + QObject::tr("Filtered out %1 profiles.").arg(filteredOut);

        const auto flagged = removeFlagged(members(), options, change_text);
        disturbed << flagged.deleted;
        if (flagged.stopped != nullptr) stoppedRunning = flagged.stopped;
        result.removed += static_cast<int>(flagged.deleted.size());
        for (int id : flagged.kept) keptIds << id;

        // Country rules judge by an IP test: members with a known country are settled here, the rest once tested.
        QList<int> untested;
        CountryTester countryTest;
        bool countryFailed = false;
        if (countryRules) {
            {
                QMutexLocker locker(&mutex);
                countryTest = countryTester;
            }
            const auto countries = applyCountryRules(group, filter.countries(), verdicts, countryTest == nullptr, change_text);
            untested = countries.untested;
            disturbed << countries.deleted;
            if (countries.stopped != nullptr) stoppedRunning = countries.stopped;
            result.removed += static_cast<int>(countries.deleted.size());
            for (int id : countries.kept) keptIds << id;
            countryFailed = !countries.ok;
        }
        result.kept = static_cast<int>(keptIds.size());
        if (deleteFailed || !flagged.ok || countryFailed) {
            result.failure = UpdateOutcome::Failure::Database;
            result.error = QStringLiteral("Some profiles could not be deleted from the database.");
        }

        // The subscription's own order replaced the group's above.
        group->Resort();
        // Stamped only once the update went through, so an interrupted one is retried instead of counting as fresh.
        group->sub_last_update = QDateTime::currentSecsSinceEpoch();
        // Only the database can refuse: no group is deleted while an update of it is queued or running.
        if (!groupsRepo->Save(group) && result.ok()) {
            result.failure = UpdateOutcome::Failure::Database;
            result.error = QStringLiteral("The group could not be saved to the database.");
        }

        MW_show_log("<<<<<<<< " + QObject::tr("Change of %1:").arg(group->name) + "\n" + change_text);
        report.redact([&](const QString &s) { return withoutUrls(s, requestUrl); });
        if (report.hasProblems()) logImportReport(report);
        if (surface == Surface::Diff && settings->sub_show_change_popup) {
            const auto diffTitle = QObject::tr("Change of %1").arg(group->name);
            auto diffBody = change_text.trimmed();
            if (diffBody.isEmpty()) diffBody = QObject::tr("Nothing");
            if (report.hasProblems()) {
                diffBody += "\n\n" + QCoreApplication::translate("Validation", "Problems:") + "\n" + report.summary();
                if (const auto details = report.details(); !details.isEmpty()) diffBody += "\n" + details;
            }
            Engine::EngineEvents::SubscriptionDiff(diffTitle, diffBody);
        } else if (surface != Surface::Log && report.hasProblems()) {
            offerLinkedSubscriptions(report);
            ShowImportReport(reportTitle(surface, group->name), report);
        }
        if (stoppedRunning != nullptr) reconnectSuccessor(members(), stoppedRunning);
        else if (updatedRunning >= 0) reconnectUpdated(updatedRunning);
        // Auto selectors resolve members from the group at build time, so a refresh can invalidate an untouched one.
        Engine::EngineEvents::SubscriptionGroupChanged(group->id, disturbed);
        Engine::EngineEvents::SubscriptionFinished();
        result.report = std::move(report);

        const bool interactive = surface != Surface::Log;
        if (!untested.isEmpty() && countryTest != nullptr) {
            MW_show_log(QObject::tr("Testing the exit country of %1 profiles of %2 for its country rules. On a large group this takes a while.")
                            .arg(untested.size())
                            .arg(group->name));
            // The URL test waits for the country test, so it skips the profiles that one removes.
            countryTest(untested, interactive, [=, this] { enqueue({-1, false, [=, this] { afterCountryTest(gid, interactive); }, nullptr}); });
            return;
        }
        if (options.url_test) startUrlTest(gid, members(), interactive);
    }

    void GroupUpdater::startUrlTest(int gid, const QList<int> &profileIDs, bool interactive) {
        UrlTester tester;
        {
            QMutexLocker locker(&mutex);
            tester = urlTester;
        }
        if (tester == nullptr) return;
        // Back through the queue, so the follow-up never races another job over the group.
        tester(profileIDs, interactive, [=, this](const Configs::PathKeys &failed) {
            enqueue({-1, false, [=, this] { afterUrlTest(gid, failed); }, nullptr});
        });
    }

    void GroupUpdater::afterCountryTest(int gid, bool interactive) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (group == nullptr || group->archive) return;
        const auto options = group->sub_options;
        if (const ImportFilter filter(options); filter.countries().active()) {
            auto verdicts = Configs::dataManager->groupsRepo->CountryVerdicts(gid);
            QString report;
            const auto countries = applyCountryRules(group, filter.countries(), verdicts, true, report);
            if (!countries.untested.isEmpty()) {
                report += "\n" + QObject::tr("%1 profiles without a test result were kept; the next update tests them again.").arg(countries.untested.size());
            }
            if (!report.isEmpty()) MW_show_log("<<<<<<<< " + QObject::tr("After the country test of %1:").arg(group->name) + report);
            if (countries.stopped != nullptr) reconnectSuccessor(withoutSelectors(group->Profiles()), countries.stopped);
            Engine::EngineEvents::SubscriptionGroupChanged(gid, countries.deleted);
            Engine::EngineEvents::SubscriptionFinished();
        }
        if (options.url_test) startUrlTest(gid, withoutSelectors(group->Profiles()), interactive);
    }

    void GroupUpdater::afterUrlTest(int gid, const Configs::PathKeys &failed) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (group == nullptr || group->archive) return;
        const auto options = group->sub_options;
        if (!options.url_test || (!options.remove_unavailable && !options.sort_by_latency)) return;

        QString report;
        const auto outcome = removeUnavailableAndSort(group, options, failed, report);
        if (!report.isEmpty()) MW_show_log("<<<<<<<< " + QObject::tr("After the URL test of %1:").arg(group->name) + report);
        if (outcome.stopped != nullptr) reconnectSuccessor(withoutSelectors(group->Profiles()), outcome.stopped);
        Engine::EngineEvents::SubscriptionGroupChanged(gid, outcome.deleted);
        Engine::EngineEvents::SubscriptionFinished();
    }
} // namespace Subscription
