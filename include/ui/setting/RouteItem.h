#pragma once

#include <QDialog>
#include <QList>
#include <QPair>
// dialog_manage_routes.h declares a QShortcut member and takes the class from here.
#include <QShortcut>

#include <memory>

#include "include/database/entities/RouteProfile.h"
#include "ui_RouteItem.h"

class QCheckBox;
class QCloseEvent;
class QKeyEvent;
class QLabel;
class RouteDnsEditor;
class RouteQuickListsPage;
class RouteRulesPage;

namespace Validation {
    class Form;
}

class RouteItem : public QDialog {
    Q_OBJECT

public:
    explicit RouteItem(QWidget *parent = nullptr, const std::shared_ptr<Configs::RouteProfile>& routeChain = nullptr);
    ~RouteItem() override;

    std::shared_ptr<Configs::RouteProfile> chain;

public slots:
    void accept() override;

    // Asks before throwing away changes.
    void reject() override;

signals:
    void settingsChanged(std::shared_ptr<Configs::RouteProfile> routingChain);

protected:
    void closeEvent(QCloseEvent *event) override;

    void keyPressEvent(QKeyEvent *event) override;

    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct EndpointRow {
        int profileId = -1;
        bool innerHops = false;
        QWidget* widget = nullptr;
        QLabel* subtitle = nullptr;
        QCheckBox* toggle = nullptr;
    };

    // A rule, which undo keeps as the same object, with a copy of its contents. Steps share the copies of unchanged rules.
    struct SavedRule {
        std::shared_ptr<Configs::RouteRule> rule;
        std::shared_ptr<const Configs::RouteRule> contents;

        bool operator==(const SavedRule& other) const {
            return rule == other.rule && (contents == other.contents || *contents == *other.contents);
        }
    };

    // What undo covers. The other text fields undo their own typing, and the DNS tab is left out.
    struct EditState {
        QList<SavedRule> rules;
        // Profile id and inner hops, in row order.
        QList<QPair<int, bool>> endpoints;
        int defaultOutbound = 0;
        bool autoUpdate = false;
        qint64 remoteLastUpdate = 0;

        bool operator==(const EditState& other) const = default;
    };

    struct Step {
        EditState state;
        // Where the change was made.
        QWidget* tab = nullptr;
    };

    // A rule's text field changed key by key.
    struct TypedField {
        const Configs::RouteRule* rule = nullptr;
        QString Configs::RouteRule::* field = nullptr;

        bool operator==(const TypedField& other) const = default;
    };

    Ui::RouteItem *ui;

    Validation::Form* form = nullptr;

    RouteRulesPage* rulesPage = nullptr;

    RouteQuickListsPage* quickListsPage = nullptr;

    RouteDnsEditor* dnsEditor = nullptr;

    QList<QPair<QString, int>> endpointCandidates;

    QList<EndpointRow> endpointRows;

    // The state Cancel compares against.
    QString openedFingerprint;

    // Set once the user agreed to discard, so closing does not ask twice.
    bool discardConfirmed = false;

    // The state as of the last step; edits are found by comparing against it.
    EditState present;

    QList<Step> undoSteps;

    QList<Step> redoSteps;

    // The field the last step typed in, so more typing there joins it.
    TypedField lastTyped;

    // While opening, fetching and restoring, whose changes are not steps of their own.
    bool historyHeld = true;

    void setupHeader();

    void setupRemoteSection();

    void fetchRemote(bool applyToChain);

    void setupEndpointsSection();

    void refreshEndpointCandidates();

    void addEndpointRow(int profileId, bool innerHops);

    void removeEndpointRow(int profileId);

    [[nodiscard]] QList<int> listedEndpointIDs() const;

    [[nodiscard]] QList<int> listedInnerHopEndpointIDs() const;

    void setEndpointRowInnerHops(int profileId, bool innerHops);

    // One endpointPreferredBy rule per listed endpoint and opened-up inner hop, keeping existing rules where they sit.
    void syncEndpointRules();

    void refreshEndpointSubtitles();

    void reloadRules();

    void setDefaultOutbound(int outboundID);

    [[nodiscard]] int defaultOutbound() const;

    [[nodiscard]] QString fingerprint() const;

    [[nodiscard]] QList<QPair<int, bool>> endpointState() const;

    [[nodiscard]] EditState captureState() const;

    // The field that alone differs between the states, when it is one edited by typing.
    [[nodiscard]] static TypedField typedField(const EditState& before, const EditState& after);

    // Makes what changed since the last step an undo step; call after every edit.
    void recordStep();

    void restoreState(const EditState& state);

    // Undo with (undoSteps, redoSteps), redo with them swapped.
    void stepHistory(QList<Step>& from, QList<Step>& to);

    // True when nothing changed or the user chose to discard.
    bool confirmDiscard();
};
