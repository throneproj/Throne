#pragma once

#include "include/configs/sub/SubscriptionParser.hpp"

#include <QHash>
#include <QStringList>

#include <functional>

namespace Subscription {
    // Aggregates per-item parse reports: identical (severity, field, message) issues collapse into one line with a count.
    class ImportReport {
    public:
        struct Line {
            Validation::Severity severity;
            QString field;
            QString message;
            int count = 0;
            // Source labels, never the raw link.
            QStringList examples;
        };

        // A button of the report box; run is called on the UI thread.
        struct Action {
            QString label;
            std::function<void()> run;
        };

        void add(const ParseReport &report);
        void addFatal(const QString &reason);
        void setImported(int count);
        void addAction(const QString &label, std::function<void()> run);
        // Runs scrub over every stored message and example, so the report can be shown without its URLs.
        void redact(const std::function<QString(const QString &)> &scrub);

        [[nodiscard]] int imported() const { return importedCount; }
        [[nodiscard]] int failed() const { return failedCount; }
        [[nodiscard]] int warned() const { return warnedCount; }
        [[nodiscard]] bool hasProblems() const;
        // A refused item, a fatal reason or an Error issue.
        [[nodiscard]] bool hasErrors() const;

        // "Imported 12 profile(s). 3 could not be imported. 5 imported with warnings." then one fatal reason per line.
        [[nodiscard]] QString summary() const;
        // Grouped lines, errors first: "[error] port: Must be a number from 1 to 65535. (3×, e.g. a, b, c)".
        [[nodiscard]] QString details(int maxLines = 50) const;
        // The grouped issues, errors first.
        [[nodiscard]] QList<Line> lines() const;
        [[nodiscard]] QStringList fatalReasons() const { return fatal; }
        [[nodiscard]] const QList<Action> &actions() const { return actionList; }
        // The subscriptions the documents point to without carrying their profiles, each URL once.
        [[nodiscard]] const QList<LinkedSubscription> &linkedSubscriptions() const { return linked; }

    private:
        using Group = Line;

        int importedCount = 0;
        int failedCount = 0;
        int warnedCount = 0;
        QStringList fatal;
        QList<Group> groups;
        QHash<QString, qsizetype> groupIndex;
        QList<Action> actionList;
        QList<LinkedSubscription> linked;
    };

    // Thread-safe: queues a non-modal box on the UI thread; a repeat with the same title updates the open box and its action buttons.
    // Without a GUI it logs the report.
    void ShowImportReport(const QString &title, const ImportReport &report);
}
