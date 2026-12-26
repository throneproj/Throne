#include "include/database/Database.h"
#include "include/database/EntityTable.h"
#include "include/database/entities/RouteProfile.h"
#include "include/global/Const.hpp"
#include "include/global/Logger.hpp"
#include "include/global/Notice.hpp"
#include <3rdparty/SQLiteCpp/include/Backup.h>
#include <3rdparty/SQLiteCpp/include/sqlite3.h>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <unordered_map>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <unistd.h>
#endif

namespace Configs {
    namespace {
        constexpr int DB_ERROR_LOG_FIRST = 3;
        constexpr qint64 DB_ERROR_LOG_EVERY_MS = 60 * 1000;
        constexpr qint64 DB_ERROR_NOTICE_EVERY_MS = 10 * 60 * 1000;

        struct DbErrorTally {
            int count = 0;
            int suppressed = 0;
            qint64 lastLogMs = 0;
            qint64 lastNoticeMs = 0;
        };

        std::mutex g_dbErrorMu;
        std::unordered_map<std::string, DbErrorTally> g_dbErrorTallies;

        constexpr auto DB_SNAPSHOT_BUSY_DEADLINE = std::chrono::seconds(10);

        // The step answers BUSY at once, skipping the busy handler, while the source connection is inside a write transaction.
        void databaseSnapshotStep(SQLite::Backup& backup, std::recursive_mutex& writeMutex) {
            const auto deadline = std::chrono::steady_clock::now() + DB_SNAPSHOT_BUSY_DEADLINE;
            for (int attempt = 0;; ++attempt) {
                int rc;
                {
                    std::lock_guard lock(writeMutex);
                    rc = backup.executeStep(-1);
                }
                if (rc == SQLITE_DONE) return;
                if ((rc == SQLITE_BUSY || rc == SQLITE_LOCKED) && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(std::min(20 + 10 * attempt, 50)));
                    continue;
                }
                throw SQLite::Exception(sqlite3_errstr(rc), rc);
            }
        }
    }

    DbError DescribeDbError(const std::exception& e) {
        DbError err;
        err.what = e.what();
        if (const auto* s = dynamic_cast<const SQLite::Exception*>(&e)) {
            err.code = s->getErrorCode();
            err.extended = s->getExtendedErrorCode();
        }
        return err;
    }

    bool IsFatalDbError(const DbError& err) {
        const int code = err.extended > 0 ? err.extended : err.code;
        if (code < 0) return false;
        const int primary = code & 0xff;
        return primary == SQLITE_READONLY || primary == SQLITE_CORRUPT || primary == SQLITE_NOTADB;
    }

    // SQLite reports a file this user may neither read nor write as CANTOPEN; other causes (EMFILE, a late mount) can pass.
    bool DbFilesDenied(const QString& dbFile) {
        if (!QFileInfo::exists(dbFile)) return false;
        for (const QString& path : {dbFile, dbFile + QStringLiteral("-wal"), dbFile + QStringLiteral("-shm")}) {
            if (!QFileInfo::exists(path)) continue;
#ifdef Q_OS_UNIX
            if (::access(QFile::encodeName(path).constData(), R_OK | W_OK) != 0 && (errno == EACCES || errno == EPERM)) return true;
#else
#if defined(Q_OS_WIN) && QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
            // Without it Qt reports only the read-only attribute, never the ACL.
            const QNtfsPermissionCheckGuard ntfsCheck;
#endif
            const QFileInfo info(path);
            if (!info.isReadable() || !info.isWritable()) return true;
#endif
        }
        return false;
    }

    std::string DbRebuildMarkerPath(const std::string& dbPath) {
        return dbPath + ".rebuild";
    }

    void NotifyError(const std::string& query, const DbError& err) {
        const std::string key = query.length() > 200 ? query.substr(0, 200) : query;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        bool logIt = false;
        bool noticeIt = false;
        int count = 0;
        int suppressed = 0;
        {
            std::lock_guard<std::mutex> lk(g_dbErrorMu);
            auto& t = g_dbErrorTallies[key];
            count = ++t.count;
            if (t.count <= DB_ERROR_LOG_FIRST || now - t.lastLogMs >= DB_ERROR_LOG_EVERY_MS) {
                logIt = true;
                suppressed = t.suppressed;
                t.suppressed = 0;
                t.lastLogMs = now;
            } else {
                ++t.suppressed;
            }
            if (t.lastNoticeMs == 0 || now - t.lastNoticeMs >= DB_ERROR_NOTICE_EVERY_MS) {
                noticeIt = true;
                t.lastNoticeMs = now;
            }
        }

        QString detail = QString::fromStdString(err.what);
        if (err.code >= 0) detail += QString(" [sqlite %1/%2]").arg(err.code).arg(err.extended);
        if (logIt) {
            QString line = QString("DB error in %1: %2 (occurrence %3").arg(QString::fromStdString(key), detail).arg(count);
            if (suppressed > 0) line += QString(", %1 suppressed").arg(suppressed);
            line += ")";
            LOG_ERROR(line);
        }
        if (noticeIt) {
            PostNotice({NoticeLevel::Error, QObject::tr("Database error"),
                        QObject::tr("%1 failed: %2. Details are in the log file.").arg(QString::fromStdString(key), detail)});
        }
    }

    void Database::maybeCheckpoint(int count) {
        writeCount += count;
        if (writeCount <= WAL_CHECKPOINT_AFTER_WRITES || sqlite3_get_autocommit(db.getHandle()) == 0) return;
        writeCount = 0;
        checkpointWal();
    }

    void Database::checkpointWal() {
        try {
            db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        } catch (std::exception& e) {
            LOG_WARN(QString("DB WAL checkpoint skipped: ") + e.what());
        }
    }

    void Database::RunMaintenance() {
        checkpointWal();
        maybeVacuum();
    }

    void Database::maybeVacuum() {
        try {
            const long long freePages = db.execAndGet("PRAGMA freelist_count").getInt64();
            const long long pageCount = db.execAndGet("PRAGMA page_count").getInt64();
            const long long pageSize  = db.execAndGet("PRAGMA page_size").getInt64();
            if (pageCount <= 0 || pageSize <= 0 || freePages <= 0) return;

            const long long freeBytes = freePages * pageSize;
            const double freeRatio = static_cast<double>(freePages) / static_cast<double>(pageCount);
            if (freeBytes < VACUUM_MIN_FREE_BYTES || freeRatio < VACUUM_MIN_FREE_RATIO) return;

            if (db.execAndGet("PRAGMA auto_vacuum").getInt64() == 2) {
                db.exec("PRAGMA incremental_vacuum(" + std::to_string(INCREMENTAL_VACUUM_PAGES) + ")");
            } else {
                db.exec("VACUUM");
            }
            // In WAL mode the on-disk shrink only lands once the WAL is checkpointed.
            checkpointWal();
        } catch (std::exception& e) {
            // A concurrent transaction on this connection fails VACUUM; next launch retries.
            LOG_WARN(QString("DB VACUUM check skipped: ") + e.what());
        }
    }

    bool Database::transaction(const std::string& op, const std::function<bool()>& body) {
        std::lock_guard lock(writeMutex_);
        if (sealed_) return false;
        try {
            db.exec("BEGIN IMMEDIATE");
        } catch (std::exception& e) {
            NotifyError(op, e);
            return false;
        }
        try {
            if (!body()) {
                db.exec("ROLLBACK");
                return false;
            }
            db.exec("COMMIT");
        } catch (std::exception& e) {
            try { db.exec("ROLLBACK"); } catch (...) {}
            NotifyError(op, e);
            return false;
        } catch (...) {
            try { db.exec("ROLLBACK"); } catch (...) {}
            throw;
        }
        maybeCheckpoint(0);
        return true;
    }

    std::string Database::IdList(const QList<int>& ids) {
        std::string list;
        for (const int id : ids) {
            if (!list.empty()) list += ',';
            list += std::to_string(id);
        }
        return list;
    }

    void Database::deleteByIds(const std::string& table, const QList<int>& ids) {
        for (qsizetype off = 0; off < ids.size(); off += BATCH_LIMIT_WRITE) {
            const auto chunk = ids.mid(off, BATCH_LIMIT_WRITE);
            execThrow("DELETE FROM " + table + " WHERE id IN (" + IdList(chunk) + ")");
            maybeCheckpoint(static_cast<int>(chunk.size()) - 1);
        }
    }

    int Database::nextId(const std::string& counter, int n) {
        int last = -1;
        read("UPDATE entity_ids SET " + counter + " = " + counter + " + ? RETURNING " + counter,
             [&last](SQLite::Statement& row) { last = row.getColumn(0).getInt(); }, n);
        if (last < n) throw std::runtime_error("entity_ids holds no usable " + counter);
        return last - n + 1;
    }

    Database::Row Database::rowOf(SQLite::Statement& statement) {
        Row row;
        row.reserve(statement.getColumnCount());
        for (int i = 0; i < statement.getColumnCount(); ++i) {
            const auto column = statement.getColumn(i);
            if (column.isInteger() || column.isFloat()) row.emplace_back(column.getInt64());
            else row.emplace_back(column.getString());
        }
        return row;
    }

    int Database::writeRows(const std::string& sql, const std::vector<Row>& rows) {
        const auto statement = queryThrow(sql);
        int changes = 0;
        for (const auto& row : rows) {
            statement->reset();
            int index = 0;
            for (const auto& cell : row) std::visit([&](const auto& value) { statement->bind(++index, value); }, cell);
            changes += statement->exec();
        }
        maybeCheckpoint(static_cast<int>(rows.size()));
        return changes;
    }

    bool Database::execBatchSettingsReplace(const std::vector<std::pair<std::string, std::string>>& keyValues) {
        std::vector<Row> rows;
        for (const auto& [key, value] : keyValues) rows.push_back({key, value});
        return write("execBatchSettingsReplace", [&] { writeRows("INSERT OR REPLACE INTO settings (key, value) VALUES (?, ?)", rows); });
    }

    namespace {
        // Child-first order: delete order matters once foreign keys are re-enabled.
        const std::vector<std::string> kProfileTables = {"profiles", "groups_order", "groups", "defguard_devices"};
        const std::vector<std::string> kRouteTables = {"route_rules", "route_profiles"};
        const std::vector<std::string> kSettingsTables = {"settings", "markers"};
        const std::vector<std::string> kOtpTables = {"otp_profiles"};
        const std::vector<std::string> kIpListTables = {"ip_list_entries", "ip_scans", "ip_lists"};

        std::vector<std::string> tableColumns(SQLite::Database& d, const std::string& schema, const std::string& table) {
            std::vector<std::string> cols;
            // schema/table are internal constants, not user input -> safe to inline.
            SQLite::Statement q(d, "PRAGMA " + schema + ".table_info(" + table + ")");
            while (q.executeStep()) cols.emplace_back(q.getColumn(1).getText());
            return cols;
        }

        bool tableExists(SQLite::Database& d, const std::string& schema, const std::string& table) {
            SQLite::Statement q(d, "SELECT 1 FROM " + schema + ".sqlite_master WHERE type='table' AND name=?");
            q.bind(1, table);
            return q.executeStep();
        }

        bool columnExists(SQLite::Database& d, const std::string& schema, const std::string& table,
                          const std::string& column) {
            if (!tableExists(d, schema, table)) return false;
            const auto cols = tableColumns(d, schema, table);
            return std::find(cols.begin(), cols.end(), column) != cols.end();
        }

        // Backup-only column names come from the file, so embedded quotes are doubled.
        std::string quoteIdent(const std::string& name) {
            std::string out = "\"";
            for (const char ch : name) {
                if (ch == '"') out += '"';
                out += ch;
            }
            return out + "\"";
        }

        // The condition of the route_rules rows to copy, empty for all of them. A row holding a value in a column this
        // schema lacks (another app's condition) is skipped whole: copied without it, the rule would match more.
        std::string databaseKeptRules(SQLite::Database& d) {
            const auto mainCols = tableColumns(d, "main", "route_rules");
            std::string keepRow;
            for (const auto& c : tableColumns(d, "bak", "route_rules")) {
                if (std::find(mainCols.begin(), mainCols.end(), c) != mainCols.end()) continue;
                if (!keepRow.empty()) keepRow += " AND ";
                keepRow += "(" + quoteIdent(c) + " IS NULL OR " + quoteIdent(c) + " IN ('', '[]', 0, '0'))";
            }
            return keepRow;
        }

        // Returns the number of rows skipped by databaseKeptRules.
        // Rows whose "key" column is one of keepKeys keep main's version on both sides of the copy.
        int copyTable(SQLite::Database& d, const std::string& table, const QStringList& keepKeys = {}) {
            if (!tableExists(d, "main", table) || !tableExists(d, "bak", table)) return 0;

            const auto mainCols = tableColumns(d, "main", table);
            const auto bakColsVec = tableColumns(d, "bak", table);
            const std::set<std::string> bakCols(bakColsVec.begin(), bakColsVec.end());

            const std::string keepRow = table == "route_rules" ? databaseKeptRules(d) : std::string();
            const int skipped = keepRow.empty() ? 0
                : d.execAndGet("SELECT COUNT(*) FROM bak." + table + " WHERE NOT (" + keepRow + ")").getInt();

            std::string colList;
            std::string selectList;
            for (const auto& c : mainCols) {
                if (bakCols.count(c) == 0) continue;
                if (!colList.empty()) {
                    colList += ",";
                    selectList += ",";
                }
                colList += quoteIdent(c);
                // RoutesRepo numbers each profile's rules 0..n-1; close the gaps the skipped rows leave.
                if (skipped > 0 && c == "rule_order")
                    selectList += "ROW_NUMBER() OVER (PARTITION BY \"route_profile_id\" ORDER BY \"rule_order\") - 1";
                else
                    selectList += quoteIdent(c);
            }
            if (colList.empty()) return 0;

            std::string keepFilter;
            for (qsizetype i = 0; i < keepKeys.size(); ++i) keepFilter += i == 0 ? "?" : ",?";
            if (!keepFilter.empty()) keepFilter = "\"key\" NOT IN (" + keepFilter + ")";
            const auto bindKeepKeys = [&keepKeys](SQLite::Statement& statement) {
                for (qsizetype i = 0; i < keepKeys.size(); ++i) statement.bind(static_cast<int>(i + 1), keepKeys[i].toStdString());
            };
            std::string where = keepRow;
            if (!keepFilter.empty()) where = where.empty() ? keepFilter : "(" + where + ") AND " + keepFilter;

            SQLite::Statement wipe(d, "DELETE FROM main." + table + (keepFilter.empty() ? "" : " WHERE " + keepFilter));
            bindKeepKeys(wipe);
            wipe.exec();
            SQLite::Statement copy(d, "INSERT INTO main." + table + " (" + colList + ") SELECT " + selectList + " FROM bak." +
                                      table + (where.empty() ? "" : " WHERE " + where));
            bindKeepKeys(copy);
            copy.exec();
            return skipped;
        }

        // remote_rules counts places in the backup, and skipped rules move the ones behind them.
        void databaseMoveRemoteMarks(SQLite::Database& d) {
            SQLite::Statement profiles(d, "SELECT id, remote_rules FROM main.route_profiles WHERE remote_rules != ''");
            SQLite::Statement rules(d, "SELECT " + databaseKeptRules(d) + " FROM bak.route_rules WHERE route_profile_id = ? ORDER BY rule_order");
            SQLite::Statement update(d, "UPDATE main.route_profiles SET remote_rules = ? WHERE id = ?");
            while (profiles.executeStep()) {
                const auto marked = EntityIds(profiles.getColumn(1).getString());
                QList<int> moved;
                int kept = 0;
                rules.bind(1, profiles.getColumn(0).getInt());
                for (int place = 0; rules.executeStep(); ++place) {
                    if (rules.getColumn(0).getInt() == 0) continue;
                    if (marked.contains(place)) moved << kept;
                    ++kept;
                }
                rules.reset();
                update.bind(1, EntityIdsText(moved));
                update.bind(2, profiles.getColumn(0).getInt());
                update.exec();
                update.reset();
            }
        }

        // The id a main.settings row holds, read as SettingsRepo reads it; nullopt when the row is missing.
        std::optional<int> databaseSettingId(SQLite::Database& d, const char* key) {
            SQLite::Statement q(d, "SELECT value FROM main.settings WHERE key = ?");
            q.bind(1, key);
            if (!q.executeStep()) return std::nullopt;
            return QString::fromStdString(q.getColumn(0).getText()).toInt();
        }

        void databaseSetSettingId(SQLite::Database& d, const char* key, int id) {
            SQLite::Statement q(d, "INSERT OR REPLACE INTO main.settings (key, value) VALUES (?, ?)");
            q.bind(1, key);
            q.bind(2, std::to_string(id));
            q.exec();
        }

        bool databaseIdExists(SQLite::Database& d, const std::string& table, int id) {
            SQLite::Statement q(d, "SELECT 1 FROM main." + table + " WHERE id = ?");
            q.bind(1, id);
            return q.executeStep();
        }

        std::optional<int> databaseFirstId(SQLite::Database& d, const std::string& sql) {
            SQLite::Statement q(d, sql);
            if (!q.executeStep() || q.getColumn(0).isNull()) return std::nullopt;
            return q.getColumn(0).getInt();
        }

        // The ids of the rows that hold the same in columns here and in the backup. also is one more condition on the two rows, "here" and "there".
        QSet<int> databaseSameIds(SQLite::Database& d, const std::string& table, const std::vector<std::string>& columns,
                                  const std::string& also = {}) {
            std::string equal;
            for (const auto& column : columns) {
                if (!columnExists(d, "main", table, column) || !columnExists(d, "bak", table, column)) return {};
                equal += " AND there." + column + " = here." + column;
            }
            QSet<int> same;
            SQLite::Statement rows(d, "SELECT here.id FROM main." + table + " here JOIN bak." + table + " there ON there.id = here.id" +
                                      equal + also);
            while (rows.executeStep()) same.insert(rows.getColumn(0).getInt());
            return same;
        }

        // The hops of every chain here, by its id.
        QHash<int, QList<int>> databaseChains(SQLite::Database& d) {
            QHash<int, QList<int>> chains;
            SQLite::Statement rows(d, "SELECT id, outbound_json FROM main.profiles WHERE type = 'chain'");
            while (rows.executeStep()) {
                const auto chain = EntityJson(rows.getColumn(1).getString()).object();
                chains.insert(rows.getColumn(0).getInt(), QJsonArray2QListInt(chain["list"].toArray()));
            }
            return chains;
        }

        QSet<int> databaseSameProfiles(SQLite::Database& d) {
            // An auto selector names groups by id; no routing profile may use one.
            auto same = databaseSameIds(d, "profiles", {"type", "outbound_json"}, " AND here.type != 'autoselector'");
            // Equal chains name their hops by equal ids, which can still be different servers.
            const auto chains = databaseChains(d);
            for (bool changed = true; changed;) {
                changed = false;
                for (auto it = chains.cbegin(); it != chains.cend(); ++it) {
                    const auto& hops = it.value();
                    if (std::all_of(hops.cbegin(), hops.cend(), [&same](int hop) { return same.contains(hop); })) continue;
                    if (same.remove(it.key())) changed = true;
                }
            }
            return same;
        }

        QSet<int> databaseSameIpLists(SQLite::Database& d) {
            if (!columnExists(d, "bak", "ip_list_entries", "generation") || !columnExists(d, "bak", "ip_lists", "entries_generation")) return {};
            const auto entries = [](const std::string& schema, const std::string& list) {
                return "SELECT entry_order, cidr, port FROM " + schema + ".ip_list_entries WHERE ip_list_id = " + list +
                       ".id AND generation = " + list + ".entries_generation";
            };
            const auto here = entries("main", "here");
            const auto there = entries("bak", "there");
            // The entries of a downloaded list or a scan's results change by themselves; one filled by hand must have the same.
            return databaseSameIds(d, "ip_lists", {"name", "role", "source_kind", "source"},
                                   " AND (here.role != 0 OR here.source_kind != 0 OR (NOT EXISTS (" + here + " EXCEPT " + there +
                                   ") AND NOT EXISTS (" + there + " EXCEPT " + here + ")))");
        }

        // Sets every id that one of keys ("a|b") holds in a JSON column to id, unless it is in same; returns whether there was one.
        // Replaced in the text, which keeps the user's formatting and works on a damaged row too.
        bool databaseResetStoredIds(SQLite::Database& d, const std::string& table, const std::string& column, const QString& keys,
                                    const QSet<int>& same, int id) {
            const QRegularExpression stored(QStringLiteral("\"(?:%1)\"\\s*:\\s*(\\d+)").arg(keys));
            SQLite::Statement rows(d, "SELECT id, " + column + " FROM main." + table);
            SQLite::Statement update(d, "UPDATE main." + table + " SET " + column + " = ? WHERE id = ?");
            int changed = 0;
            while (rows.executeStep()) {
                const auto text = QString::fromUtf8(rows.getColumn(1).getText());
                QString reset;
                qsizetype done = 0;
                for (auto matches = stored.globalMatch(text); matches.hasNext();) {
                    const auto match = matches.next();
                    if (same.contains(match.captured(1).toInt())) continue;
                    reset += text.mid(done, match.capturedStart(1) - done) + QString::number(id);
                    done = match.capturedEnd(1);
                }
                if (done == 0) continue;
                reset += text.mid(done);
                update.bind(1, reset.toStdString());
                update.bind(2, rows.getColumn(0).getInt());
                changed += update.exec();
                update.reset();
            }
            return changed > 0;
        }

        // Takes every endpoint that is not in same off the routing profiles; returns whether there was one.
        bool databaseResetEndpoints(SQLite::Database& d, const QSet<int>& same) {
            const auto kept = [&same](QList<int> ids) {
                ids.removeIf([&same](int id) { return !same.contains(id); });
                return ids;
            };
            const auto chains = databaseChains(d);
            SQLite::Statement profiles(d, "SELECT id, endpoint_profile_ids, inner_hop_endpoint_ids FROM main.route_profiles");
            SQLite::Statement update(d, "UPDATE main.route_profiles SET endpoint_profile_ids = ?, inner_hop_endpoint_ids = ? WHERE id = ?");
            int changed = 0;
            while (profiles.executeStep()) {
                const int id = profiles.getColumn(0).getInt();
                const auto listed = EntityIds(profiles.getColumn(1).getString());
                const auto endpoints = kept(listed);
                if (endpoints != listed) {
                    update.bind(1, EntityIdsText(endpoints));
                    update.bind(2, EntityIdsText(kept(EntityIds(profiles.getColumn(2).getString()))));
                    update.bind(3, id);
                    changed += update.exec();
                    update.reset();
                }
                auto targets = endpoints;
                for (const int endpoint : endpoints) targets << chains.value(endpoint);
                // An endpoint's rule stays until the next edit, because remote_rules counts places; its new id fits no profile.
                d.exec("UPDATE main.route_rules SET outbound_id = " + std::to_string(INVALID_ID) + " WHERE route_profile_id = " +
                       std::to_string(id) + " AND type = " + std::to_string(endpointPreferredBy) +
                       " AND outbound_id >= 0 AND outbound_id NOT IN (" + Database::IdList(targets) + ")");
            }
            return changed > 0;
        }

        // Every place of a routing profile that names a profile by its id, unless that is in same; returns whether there was one.
        bool databaseResetRouteOutbounds(SQLite::Database& d, const QSet<int>& same) {
            const auto proxy = std::to_string(proxyID);
            const auto routing = "type != " + std::to_string(endpointPreferredBy);
            QList<int> lost;
            SQLite::Statement named(d, "SELECT default_outbound_id FROM main.route_profiles "
                                       "UNION SELECT outbound_id FROM main.route_rules WHERE " + routing);
            while (named.executeStep()) {
                if (const int id = named.getColumn(0).getInt(); id >= 0 && !same.contains(id)) lost << id;
            }
            const auto isLost = " IN (" + Database::IdList(lost) + ")";
            int changed = d.exec("UPDATE main.route_profiles SET default_outbound_id = " + proxy + " WHERE default_outbound_id" + isLost);
            const auto resetRules = "UPDATE main.route_rules SET outbound_id = " + proxy + " WHERE " + routing + " AND outbound_id" + isLost;
            changed += d.exec(resetRules + " AND action IN ('route', 'bypass')");
            // Rules with another action can still hold an id, which has no effect.
            d.exec(resetRules);
            changed += databaseResetEndpoints(d, same);
            // The keys are those of isRawOutboundId.
            changed += databaseResetStoredIds(d, "route_profiles", "raw_route", QStringLiteral("outbound|final|tag"), same, proxyID);
            return changed > 0;
        }
    }

    std::set<std::string> Database::columnNames(const std::string& table) {
        std::lock_guard lock(writeMutex_);
        const auto columns = tableColumns(db, "main", table);
        return {columns.begin(), columns.end()};
    }

    std::set<std::string> Database::createTable(const std::string& table,
                                                const std::vector<std::pair<std::string, std::string>>& nameAndDdl,
                                                const std::string& constraints) {
        std::string body;
        for (const auto& [name, ddl] : nameAndDdl) body += (body.empty() ? "" : ", ") + name + " " + ddl;
        execThrow("CREATE TABLE IF NOT EXISTS " + table + " (" + body + (constraints.empty() ? "" : ", " + constraints) + ")");
        return addMissingColumns(table, nameAndDdl);
    }

    std::set<std::string> Database::addMissingColumns(const std::string& table,
                                                      const std::vector<std::pair<std::string, std::string>>& nameAndDdl) {
        const auto present = columnNames(table);
        std::set<std::string> added;
        for (const auto& [name, ddl] : nameAndDdl) {
            if (present.count(name) != 0) continue;
            execThrow("ALTER TABLE " + table + " ADD COLUMN " + name + " " + ddl);
            added.insert(name);
        }
        return added;
    }

    void Database::backupSelective(const std::string& destPath, const BackupParts& parts, const QStringList& excludedSettingKeys) {
        // Full snapshot first (WAL-safe, unlike a file copy), then strip the unselected categories.
        {
            SQLite::Database destDb(destPath, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
            SQLite::Backup backup(destDb, db);
            databaseSnapshotStep(backup, writeMutex_);
        }

        SQLite::Database dest(destPath, SQLite::OPEN_READWRITE);
        // Freed pages are zeroed, so a part left out is not shipped in free pages even when the VACUUM below fails.
        dest.exec("PRAGMA secure_delete = ON");
        // A failed wipe throws: the archive must never carry a part that was meant to be left out.
        auto wipe = [&](const std::vector<std::string>& tables) {
            for (const auto& t : tables) {
                if (tableExists(dest, "main", t)) dest.exec("DELETE FROM " + t);
            }
        };
        if (!parts.profiles) wipe(kProfileTables);
        if (!parts.routes) wipe(kRouteTables);
        if (!parts.settings) wipe(kSettingsTables);
        if (!parts.otp) wipe(kOtpTables);
        if (!parts.ipLists) wipe(kIpListTables);
        if (parts.settings && !excludedSettingKeys.isEmpty() && tableExists(dest, "main", "settings")) {
            std::string placeholders;
            for (qsizetype i = 0; i < excludedSettingKeys.size(); ++i) placeholders += i == 0 ? "?" : ",?";
            SQLite::Statement strip(dest, "DELETE FROM settings WHERE \"key\" IN (" + placeholders + ")");
            for (qsizetype i = 0; i < excludedSettingKeys.size(); ++i) strip.bind(static_cast<int>(i + 1), excludedSettingKeys[i].toStdString());
            strip.exec();
        }
        try { dest.exec("VACUUM"); } catch (...) {}
    }

    RestoreResult Database::restoreSelective(const std::string& srcPath, const BackupParts& parts,
                                             const QStringList& preservedSettingKeys, bool otherDevice) {
        if (!parts.anyDb()) return {};

        std::lock_guard lock(writeMutex_);
        {
            SQLite::Statement attach(db, "ATTACH DATABASE ? AS bak");
            attach.bind(1, srcPath);
            attach.exec();
        }
        // An error here must not make a committed restore look failed.
        const auto detach = [this] {
            for (const char* sql : {"PRAGMA foreign_keys = ON", "DETACH DATABASE bak"}) {
                try { db.exec(sql); } catch (...) {}
            }
        };

        RestoreResult result;
        try {
            // foreign_keys must be toggled outside a transaction to take effect.
            db.exec("PRAGMA foreign_keys = OFF");
            db.exec("BEGIN IMMEDIATE");

            // copyTable leaves a table alone when either side lacks it.
            const auto replaces = [&](bool part, const std::string& table) {
                return part && tableExists(db, "main", table) && tableExists(db, "bak", table);
            };
            const bool profilesReplaced = replaces(parts.profiles, "profiles");
            const bool groupsReplaced = replaces(parts.profiles, "groups");
            const bool routesReplaced = replaces(parts.routes, "route_profiles");
            const bool settingsReplaced = replaces(parts.settings, "settings");

            // An id whose table stays this host's keeps this host's value: the backup's would name an unrelated row.
            QStringList settingKeepKeys = preservedSettingKeys;
            const auto keepHostId = [&settingKeepKeys](bool tableReplaced, const QString& key) {
                if (!tableReplaced && !settingKeepKeys.contains(key)) settingKeepKeys << key;
            };
            keepHostId(profilesReplaced, QStringLiteral("remember_id"));
            keepHostId(profilesReplaced, QStringLiteral("last_connected_id"));
            keepHostId(groupsReplaced, QStringLiteral("current_group"));
            keepHostId(routesReplaced, QStringLiteral("current_route_id"));

            // Restored apart, another device's ids name the right row only where both sides hold the same one; read before the copy replaces one.
            const bool routesApart = otherDevice && profilesReplaced != routesReplaced;
            const bool ipListsApart = otherDevice && profilesReplaced != replaces(parts.ipLists, "ip_lists");
            const bool otpApart = otherDevice && profilesReplaced != replaces(parts.otp, "otp_profiles");
            const auto sameProfiles = routesApart || ipListsApart ? databaseSameProfiles(db) : QSet<int>();
            const auto sameIpLists = ipListsApart ? databaseSameIpLists(db) : QSet<int>();
            const auto sameOtp = otpApart ? databaseSameIds(db, "otp_profiles", {"secret", "algorithm", "type", "digits", "period"}) : QSet<int>();

            if (parts.profiles) for (const auto& t : kProfileTables) copyTable(db, t);
            if (parts.routes) for (const auto& t : kRouteTables) result.skippedRules += copyTable(db, t);
            if (result.skippedRules > 0) databaseMoveRemoteMarks(db);
            if (parts.settings) {
                for (const auto& t : kSettingsTables) copyTable(db, t, t == "settings" ? settingKeepKeys : QStringList{});
                // Settings saved before the markers table existed have been through no migration yet.
                if (!tableExists(db, "bak", "markers") && tableExists(db, "main", "markers"))
                    db.exec("DELETE FROM main.markers");
            }
            if (parts.otp) for (const auto& t : kOtpTables) copyTable(db, t);
            if (parts.ipLists) for (const auto& t : kIpListTables) copyTable(db, t);

            // A settings id must resolve; one that did not come with its replaced table names an unrelated row.
            if (tableExists(db, "main", "settings")) {
                const auto keptHere = [&](const QString& key) {
                    return !settingsReplaced || settingKeepKeys.contains(key);
                };
                for (const char* key : {"remember_id", "last_connected_id"}) {
                    const auto profileId = databaseSettingId(db, key);
                    if (!profileId || *profileId < 0) continue;
                    if ((profilesReplaced && keptHere(key)) || !databaseIdExists(db, "profiles", *profileId))
                        databaseSetSettingId(db, key, NoProfileId);
                }
                // Missing rows are written too: SettingsRepo would load hard defaults that need not resolve.
                const auto currentGroup = databaseSettingId(db, "current_group");
                const bool groupStale = groupsReplaced && keptHere("current_group");
                if (!currentGroup || groupStale || !databaseIdExists(db, "groups", *currentGroup)) {
                    auto first = databaseFirstId(db, "SELECT o.group_id FROM main.groups_order o "
                                                     "JOIN main.groups g ON g.id = o.group_id ORDER BY o.display_order LIMIT 1");
                    if (!first) first = databaseFirstId(db, "SELECT MIN(id) FROM main.groups");
                    if (first && first != currentGroup) databaseSetSettingId(db, "current_group", *first);
                }
                const auto currentRoute = databaseSettingId(db, "current_route_id");
                const bool routeStale = routesReplaced && keptHere("current_route_id");
                if (!currentRoute || routeStale || !databaseIdExists(db, "route_profiles", *currentRoute)) {
                    const auto lowest = databaseFirstId(db, "SELECT MIN(id) FROM main.route_profiles");
                    if (lowest && lowest != currentRoute) databaseSetSettingId(db, "current_route_id", *lowest);
                }
            }

            // Group route overrides and route source groups point across the two parts: restored apart, they would name unrelated rows.
            if (groupsReplaced != routesReplaced) {
                if (columnExists(db, "main", "groups", "route_id")) db.exec("UPDATE main.groups SET route_id = -1");
                if (columnExists(db, "main", "route_profiles", "source_gid")) db.exec("UPDATE main.route_profiles SET source_gid = -1");
            }
            // The same between routing profiles and profiles, but a backup of this device still names the right ones.
            if (routesApart) result.outboundsReset = databaseResetRouteOutbounds(db, sameProfiles);
            // And between profiles and the IP lists, scans and OTP entries. A scan without a profile goes at the next start; its results stay.
            if (ipListsApart) {
                result.linksReset |= databaseResetStoredIds(db, "profiles", "endpoint_json", QStringLiteral("list"), sameIpLists, -1);
                result.linksReset |= databaseResetStoredIds(db, "profiles", "outbound_json", QStringLiteral("resolver_list|xdnsResolverList"), sameIpLists, -1);
                databaseResetStoredIds(db, "ip_scans", "config_json", QStringLiteral("profileId"), sameProfiles, -1);
            }
            if (otpApart)
                result.linksReset |= databaseResetStoredIds(db, "profiles", "outbound_json", QStringLiteral("otp_profile_id"), sameOtp, -1);

            // Keep the ID counters ahead of restored data so newly created IDs never collide.
            if (parts.profiles || parts.routes) {
                const bool bakIds = tableExists(db, "bak", "entity_ids");
                db.exec(
                    "UPDATE entity_ids SET "
                    "profile_last_id = MAX(profile_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM profiles)" +
                    std::string(bakIds ? ",(SELECT COALESCE(MAX(profile_last_id),0) FROM bak.entity_ids)" : "") + "),"
                    "group_last_id = MAX(group_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM groups)" +
                    std::string(bakIds ? ",(SELECT COALESCE(MAX(group_last_id),0) FROM bak.entity_ids)" : "") + "),"
                    "route_profile_last_id = MAX(route_profile_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM route_profiles)" +
                    std::string(bakIds ? ",(SELECT COALESCE(MAX(route_profile_last_id),0) FROM bak.entity_ids)" : "") + ")");
            }

            if (parts.otp) {
                const bool bakOtpIds = columnExists(db, "bak", "entity_ids", "otp_profile_last_id");
                db.exec(
                    "UPDATE entity_ids SET otp_profile_last_id = MAX(otp_profile_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM otp_profiles)" +
                    std::string(bakOtpIds ? ",(SELECT COALESCE(MAX(otp_profile_last_id),0) FROM bak.entity_ids)" : "") + ")");
            }

            if (parts.ipLists) {
                const bool bakListIds = columnExists(db, "bak", "entity_ids", "ip_list_last_id");
                db.exec(
                    "UPDATE entity_ids SET ip_list_last_id = MAX(ip_list_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM ip_lists)" +
                    std::string(bakListIds ? ",(SELECT COALESCE(MAX(ip_list_last_id),0) FROM bak.entity_ids)" : "") + ")");
                const bool bakScanIds = columnExists(db, "bak", "entity_ids", "ip_scan_last_id");
                db.exec(
                    "UPDATE entity_ids SET ip_scan_last_id = MAX(ip_scan_last_id,"
                    "(SELECT COALESCE(MAX(id),0) FROM ip_scans)" +
                    std::string(bakScanIds ? ",(SELECT COALESCE(MAX(ip_scan_last_id),0) FROM bak.entity_ids)" : "") + ")");
            }

            db.exec("COMMIT");
        } catch (...) {
            try { db.exec("ROLLBACK"); } catch (...) {}
            detach();
            throw;
        }

        detach();
        checkpointWal();
        return result;
    }
}
