#pragma once

#include <3rdparty/SQLiteCpp/include/SQLiteCpp.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <iostream>
#include <variant>
#include <vector>
#include <utility>
#include <type_traits>

#include <QList>
#include <QStringList>

#include "include/global/Utils.hpp"

namespace Configs {
    // icons is the icons/ folder, handled by the UI layer rather than the database.
    struct BackupParts {
        bool profiles = false;
        bool routes = false;
        bool settings = false;
        bool otp = false;
        bool ipLists = false;
        bool icons = false;

        [[nodiscard]] bool anyDb() const { return profiles || routes || settings || otp || ipLists; }
        [[nodiscard]] bool any() const { return anyDb() || icons; }
    };

    struct RestoreResult {
        // Route rules left out because this version does not know their condition.
        int skippedRules = 0;
        // Routing profiles named profiles by another device's ids that are not the same ones here: they use the proxy instead.
        bool outboundsReset = false;
        // Profiles named IP lists or OTP entries by another device's ids that are not the same ones here: they name none now.
        bool linksReset = false;
    };

    // Max bound parameters per statement (SQLite default SQLITE_MAX_VARIABLE_NUMBER is 999).
    constexpr int BATCH_LIMIT_WRITE = 1500;
    constexpr int BATCH_LIMIT_READ = 4096;
    constexpr int WAL_CHECKPOINT_AFTER_WRITES = 10000;

    // SQLiteCpp defaults this to 0, so transient contention fails instantly as an exception.
    constexpr int BUSY_TIMEOUT_MS = 5000;

    // Both thresholds must be met; SQLite never returns freed pages to the OS on its own.
    constexpr long long VACUUM_MIN_FREE_BYTES = 4LL * 1024 * 1024;
    constexpr double VACUUM_MIN_FREE_RATIO = 0.50;

    constexpr int INCREMENTAL_VACUUM_PAGES = 1024;
    constexpr unsigned long MAINTENANCE_DELAY_MS = 30000;

    struct DbError {
        std::string what;
        int code = -1; // primary SQLite result code, -1 when the exception is not SQLite's
        int extended = -1;
    };

    DbError DescribeDbError(const std::exception& e);

    // Says which file could not be opened.
    struct DbOpenError : SQLite::Exception {
        std::string path;
        DbOpenError(const SQLite::Exception& e, const std::string& file) : SQLite::Exception(e), path(file) {}
    };

    // Read-only, corrupt or not a database: the file itself is unusable and retrying cannot help.
    bool IsFatalDbError(const DbError& err);

    // An existing database file (or its -wal/-shm) this user cannot read and write: Unix access() fails with EACCES/EPERM;
    // Windows the read-only attribute or, with Qt >= 6.6, the NTFS ACL. A missing file is not denied.
    bool DbFilesDenied(const QString& dbFile);

    // Logs (rate-limited per query) and shows one passive notice per query per window; never blocks the caller.
    void NotifyError(const std::string& query, const DbError& err);

    inline void NotifyError(const std::string& query, const std::exception& e) {
        NotifyError(query, DescribeDbError(e));
    }

    // Sibling marker asking the next start to quarantine and recreate the file.
    std::string DbRebuildMarkerPath(const std::string& dbPath);

    class Database {
        SQLite::Database db;
        std::string path_;
        std::atomic<int> writeCount{0};
        std::recursive_mutex writeMutex_;
        bool sealed_ = false; // guarded by writeMutex_
        // Counts inside a transaction too, but runs only outside one: SQLite refuses a checkpoint there.
        void maybeCheckpoint(int count);
        void maybeVacuum();
    public:
        // Throws DbOpenError.
        explicit Database(const std::string& path, bool incrementalVacuum = false) try
            : db(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE, BUSY_TIMEOUT_MS), path_(path) {
            // Must precede journal_mode: WAL writes the header, after which auto_vacuum no longer takes.
            if (incrementalVacuum) db.exec("PRAGMA auto_vacuum = INCREMENTAL");
            db.exec("PRAGMA foreign_keys = ON");
            db.exec("PRAGMA journal_mode = WAL");
            db.exec("PRAGMA synchronous = NORMAL");
            db.exec("PRAGMA mmap_size = 67108864"); // 64MB
        } catch (const SQLite::Exception& e) {
            throw DbOpenError(e, path);
        }

        // Not safe from the constructor: a VACUUM there stalls startup.
        void RunMaintenance();

        [[nodiscard]] const std::string& Path() const { return path_; }

        // Transactions span the connection: hold this to write, or to read rows a writer may be replacing. Take it after repo locks.
        std::recursive_mutex& WriteMutex() { return writeMutex_; }

        // From now on every write is dropped without a report: execThrow changes no row, transaction() returns false.
        void Seal() {
            std::lock_guard lock(writeMutex_);
            sealed_ = true;
        }

    private:

        // Explicit overloads avoid ambiguity on Linux (int32_t/int64_t/uint32_t).
        template<typename T>
        std::enable_if_t<std::is_integral_v<std::decay_t<T>>> bindOne(SQLite::Statement& query, int index, T&& value) {
            query.bind(index, static_cast<int64_t>(value));
        }
        template<typename T>
        std::enable_if_t<std::is_floating_point_v<std::decay_t<T>>> bindOne(SQLite::Statement& query, int index, T&& value) {
            query.bind(index, static_cast<double>(value));
        }
        void bindOne(SQLite::Statement& query, int index, const std::string& value) {
            query.bind(index, value);
        }
        void bindOne(SQLite::Statement& query, int index, const char* value) {
            query.bind(index, value);
        }

        template<typename T, typename... Rest>
        void bindArgs(SQLite::Statement& query, int index, T&& first, Rest&&... rest) {
            bindOne(query, index, std::forward<T>(first));
            bindArgs(query, index + 1, std::forward<Rest>(rest)...);
        }

        void bindArgs(SQLite::Statement& query, int index) {
        }

        // Safe to call from any thread.
        void checkpointWal();

    public:
        // False after fn threw, which is reported as op.
        template<typename Fn>
        static bool attempt(const std::string& op, const Fn& fn) {
            try {
                fn();
                return true;
            } catch (const std::exception& e) {
                NotifyError(op, e);
                return false;
            }
        }

        // Throws instead of swallowing, so a caller's explicit transaction aborts as one unit. Returns the number of changed rows.
        template<typename... Args>
        int execThrow(const std::string& sql, Args&&... args) {
            // Without the lock it would join and share the fate of a transaction another thread has open.
            std::lock_guard lock(writeMutex_);
            if (sealed_) return 0;
            SQLite::Statement query(db, sql);
            bindArgs(query, 1, std::forward<Args>(args)...);
            const int changes = query.exec();
            maybeCheckpoint(1);
            return changes;
        }

        // The number of changed rows, -1 after an error.
        template<typename... Args>
        int execChanges(const std::string& sql, Args&&... args) {
            int changes = -1;
            attempt(sql, [&] { changes = execThrow(sql, std::forward<Args>(args)...); });
            return changes;
        }

        template<typename... Args>
        void exec(const std::string& sql, Args&&... args) {
            execChanges(sql, std::forward<Args>(args)...);
        }

        // BEGIN IMMEDIATE .. COMMIT under WriteMutex(); body returning false rolls back quietly, a throw rolls back and is reported as op.
        bool transaction(const std::string& op, const std::function<bool()>& body);

        // transaction() for a body that gives up only by throwing. False when nothing was stored.
        bool write(const std::string& op, const std::function<void()>& body) {
            return transaction(op, [&body] { body(); return true; });
        }

        template<typename... Args>
        std::unique_ptr<SQLite::Statement> queryThrow(const std::string& sql, Args&&... args) {
            auto query = std::make_unique<SQLite::Statement>(db, sql);
            bindArgs(*query, 1, std::forward<Args>(args)...);
            return query;
        }

        // The cells of one row, in the order a statement names them. A NULL is an empty text.
        using Value = std::variant<int64_t, std::string>;
        using Row = std::vector<Value>;

        // The row a SELECT stands on, as a copy.
        static Row rowOf(SQLite::Statement& statement);

        // Runs sql once with each row's cells and returns how many rows changed. Throws; for a transaction's body.
        int writeRows(const std::string& sql, const std::vector<Row>& rows);

        // Calls row(statement) for each result and throws on every error; row must not lock a repo.
        template<typename Fn, typename... Args>
        void read(const std::string& sql, const Fn& row, Args&&... args) {
            // A SELECT left open makes another thread's write fail at once when the scan connection has written in between.
            std::lock_guard lock(writeMutex_);
            const auto statement = queryThrow(sql, std::forward<Args>(args)...);
            while (statement->executeStep()) row(*statement);
        }

        // read() with a WHERE for the listed ids added; the rows come in no order.
        template<typename Fn>
        void readByIds(const std::string& select, const QList<int>& ids, const Fn& row) {
            for (qsizetype off = 0; off < ids.size(); off += BATCH_LIMIT_READ) {
                read(select + " WHERE id IN (" + IdList(ids.mid(off, BATCH_LIMIT_READ)) + ")", row);
            }
        }

        // "1,2,3"
        static std::string IdList(const QList<int>& ids);

        // Throws; for a transaction's body.
        void deleteByIds(const std::string& table, const QList<int>& ids);

        // The first of n new ids of an entity_ids counter. Throws; for the transaction that stores the rows.
        int nextId(const std::string& counter, int n = 1);

        std::set<std::string> columnNames(const std::string& table);

        // Creates the table, or adds the columns that one of an older database lacks and returns their names. Throws.
        std::set<std::string> createTable(const std::string& table, const std::vector<std::pair<std::string, std::string>>& nameAndDdl,
                                          const std::string& constraints = {});

        // createTable for a table that is there.
        std::set<std::string> addMissingColumns(const std::string& table, const std::vector<std::pair<std::string, std::string>>& nameAndDdl);

        bool execBatchSettingsReplace(const std::vector<std::pair<std::string, std::string>>& keyValues);

        // entity_ids is always retained so restored IDs stay consistent; caller must delete destPath first. Throws on failure.
        // excludedSettingKeys (DB key names) are left out of a settings backup.
        void backupSelective(const std::string& destPath, const BackupParts& parts, const QStringList& excludedSettingKeys = {});

        // Copies the columns both schemas have, but skips a route rule with data in one this schema lacks. Throws on failure.
        // preservedSettingKeys (DB key names) keep this database's values when settings are restored.
        RestoreResult restoreSelective(const std::string& srcPath, const BackupParts& parts, const QStringList& preservedSettingKeys,
                                       bool otherDevice);
    };
}
