#pragma once

#include <QWidget>

#include <memory>

#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/utils/ValidationForm.h"

// The four quick lists (Direct, Proxy, Block, Bypass WARP): simple rules edited as typed entries.
namespace QuickLists {
    struct Entry {
        // domain, suffix, keyword, regex, ruleset, ip, processName or processPath.
        QString prefix;
        QString value;
        std::shared_ptr<Configs::RouteRule> rule;
        // The rule attribute holding the value, e.g. domain_suffix.
        QString attr;
        // RouteProfile::CheckSimpleRule's verdict; an empty message when the value is fine.
        Configs::RuleIssue issue;
    };

    // The entries of profile.Rules[first, first + count), sorted by type and then by value.
    QList<Entry> Entries(const Configs::RouteProfile& profile, int first, int count);

    // The lines Canonical takes from typed or pasted text: one per value, with Clash rule and hosts file lines read.
    QStringList SplitLines(const QString& text);

    // "prefix:value" for a line typed by its prefix or by its shape; empty, with *error set, when it is neither.
    QString Canonical(const QString& line, QString* error);

    // Into from, the rule an edited line came from, unless an update replaces it; else into the row's rule of that kind that takes
    // new lines, else into a new rule placed right after the row.
    bool Add(Configs::RouteProfile& profile, const RouteEditor::Row& row, const QString& line, QString* error,
             const std::shared_ptr<Configs::RouteRule>& from = nullptr);

    // Leaves the rule in place even when its row disappears.
    void Remove(const Entry& entry);

    // Gives each missing list a backing rule to fill.
    void EnsureLists(Configs::RouteProfile& profile);

    QString TypeLabel(const QString& prefix);

    int ErrorCount(const QList<Entry>& entries);

    // "14 entries · 1 error · suffix, ip, process", or "Empty, left out of the config".
    QString Summary(const QList<Entry>& entries);
} // namespace QuickLists

// A quick list row's editor: its entries with their errors, and a field that adds lines.
class QuickListEditor : public QWidget {
    Q_OBJECT

public:
    explicit QuickListEditor(std::shared_ptr<Configs::RouteProfile> profile, QWidget* parent = nullptr);
    ~QuickListEditor() override;

    // rows is the whole row list, for the note naming the list's other rows.
    void setRow(const RouteEditor::Row& row, const QList<RouteEditor::Row>& rows);
    // The first rule of that row.
    [[nodiscard]] std::shared_ptr<Configs::RouteRule> rule() const;
    bool hasPendingEntry() const;

    // Puts the entry an edit moved into the add field back, as corrected there; a correction that fails stays, with its error.
    void finishEdit();

    // An entry an edit moved into the add field goes with it.
    void clearField();

    // A body-sized title, for a cell among the other lists rather than a page of its own.
    void setCompact(bool compact);

    // Selects that entry; returns the widget to focus.
    QWidget* revealEntry(const QuickLists::Entry& entry);

    // The first line rejected by "Edit as text" while it is still open, or by finishEdit(): saving would drop that text.
    [[nodiscard]] Configs::RuleIssue pendingIssue() const;

    // Puts the cursor on the first rejected line; returns the widget to focus.
    QWidget* revealPending();

signals:
    // Entries were added or removed; a new rule may now follow the row, so rows must be rebuilt.
    void changed();

private:
    struct Private;
    std::unique_ptr<Private> d;

    void reload(int current, int scroll);
    // leaving: not asked for with Enter, so a value the list already holds goes without a word.
    void submit(bool leaving = false);
    // Hands over what the add field holds; what fails stays in it, with its error.
    void submitPending();
    // Puts the entry an edit moved into the field back as it was.
    void returnMoved();
    void removeEntries(QList<int> rows);
    void editEntry(int row);
    void showEntryMenu(const QPoint& globalPos);
    void openText();
    void closeText();
    // Leaves the text open, its failing lines marked, when any line is not an entry.
    bool applyText(bool focus);
};
