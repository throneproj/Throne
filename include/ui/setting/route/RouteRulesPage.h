#pragma once

#include <QWidget>

#include <memory>

#include "include/database/entities/RouteProfile.h"
#include "include/ui/utils/ValidationForm.h"

class EndpointRulePanel;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QuickListEditor;
class RouteRuleEditor;
class RouteRuleList;

// The Rules tab: every rule in the order sing-box checks them, with the selected row's editor beside the list.
class RouteRulesPage : public QWidget {
    Q_OBJECT

public:
    // Edits profile->Rules in place: profile is the dialog's working copy.
    explicit RouteRulesPage(std::shared_ptr<Configs::RouteProfile> profile, QWidget* parent = nullptr);
    ~RouteRulesPage() override;

    // After something else replaced or re-synced profile->Rules; keeps the selection when its rule survived.
    void reload();

    // After undo or redo put back profile->Rules; changed lists the rules whose contents it wrote or that it brought back.
    void restore(const QList<std::shared_ptr<Configs::RouteRule>>& changed);

    // The route the "Everything else" row shows.
    void setDefaultOutbound(int outboundID);

    void selectRule(const std::shared_ptr<Configs::RouteRule>& rule);

    // As a click would: ends typing in the editor and leaves the selection alone.
    void focusList();

    // Every row's problems for the dialog's Form; each reveal selects the row and returns the widget to focus.
    QList<Validation::FormIssue> issues();

signals:
    // Rules added, removed, moved, turned on or off, or edited.
    void changed();
    void openEndpointsRequested();
    // Delete on an endpoint row, confirmed: the dialog removes that endpoint, which drops its rule.
    void endpointRemovalRequested(int profileId);
    // Delete on an inner hop's rule, confirmed: the dialog stops routing to that endpoint's inner hops.
    void innerHopsOffRequested(int ownerProfileId);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] std::shared_ptr<Configs::RouteRule> firstRuleOf(int row) const;
    // The row holding rule, which need not be its first one.
    [[nodiscard]] int rowOf(const std::shared_ptr<Configs::RouteRule>& rule) const;
    // The rows holding rules, each once, in ascending order.
    [[nodiscard]] QList<int> rowsOf(const QList<std::shared_ptr<Configs::RouteRule>>& rules) const;
    // The only selected row's first rule, null for none or several.
    [[nodiscard]] std::shared_ptr<Configs::RouteRule> selectedRule() const;
    // Clears the filter when it hides one of them.
    void selectRows(const QList<int>& rows);
    // Rows from profile->Rules again, then the rows holding keep are selected.
    void rebuild(const QList<std::shared_ptr<Configs::RouteRule>>& keep, bool recompute, bool keepDraft = false);
    void onSelectionChanged();
    void showPage(QWidget* page);
    void fitDetailWidth();
    void updateActions();
    void rowEdited(int row);
    void scheduleQuickListRebuild();
    void runQuickListRebuild();

    // Where a new rule goes: after the selected rows, else last.
    [[nodiscard]] int insertionIndex() const;
    void addRule();
    void duplicateRow(int row);
    // The selected rules that have JSON; quick lists and endpoint rows are left out.
    [[nodiscard]] QList<std::shared_ptr<Configs::RouteRule>> exportableRules() const;
    void copySelected();
    void importFromClipboard();
    void showImportMenu(const QPoint& globalPos);
    void deleteSelected();
    void removeEndpoint(int row);
    void moveSelected(int gap);
    // Whether all of them that have a check box are off.
    [[nodiscard]] bool rowsDisabled(const QList<int>& picked) const;
    // Turns them off when any is on, else on.
    void toggleRows(QList<int> picked);
    void showRowMenu(const QPoint& globalPos);
    // The first rule of the nearest shown row after the last of them, else before it.
    [[nodiscard]] std::shared_ptr<Configs::RouteRule> neighbourOf(const QList<int>& picked) const;

    std::shared_ptr<Configs::RouteProfile> profile;
    // The selected rows' first rules: rows are rebuilt, rules keep their identity.
    QList<std::shared_ptr<Configs::RouteRule>> selected;

    QPushButton* newButton = nullptr;
    QPushButton* duplicateButton = nullptr;
    QPushButton* deleteButton = nullptr;
    QLineEdit* filterEdit = nullptr;
    RouteRuleList* list = nullptr;
    QScrollArea* detailScroll = nullptr;
    QStackedWidget* stack = nullptr;
    RouteRuleEditor* ruleEditor = nullptr;
    QuickListEditor* quickListEditor = nullptr;
    EndpointRulePanel* endpointPanel = nullptr;
    QWidget* placeholder = nullptr;
    QLabel* placeholderText = nullptr;
    bool quickListRebuildQueued = false;
    std::shared_ptr<Configs::RouteRule> quickListEdited;
};
