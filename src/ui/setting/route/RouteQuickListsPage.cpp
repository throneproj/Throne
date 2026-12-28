#include "include/ui/setting/route/RouteQuickListsPage.h"

#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/setting/route/RouteQuickLists.h"

#include <QGridLayout>
#include <QPointer>
#include <QShowEvent>
#include <QTimer>

#include <algorithm>
#include <utility>

RouteQuickListsPage::RouteQuickListsPage(std::shared_ptr<Configs::RouteProfile> routeProfile, QWidget* parent)
    : QWidget(parent), profile(std::move(routeProfile)) {
    auto* grid = new QGridLayout(this);
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(14);
    const auto& order = RouteEditor::QuickListOrder();
    for (int i = 0; i < order.size(); ++i) {
        auto* editor = new QuickListEditor(profile, this);
        editor->setCompact(true);
        grid->addWidget(editor, i / 2, i % 2);
        connect(editor, &QuickListEditor::changed, this, [this] {
            edited = true;
            scheduleRefresh();
        });
        editors << editor;
    }
    for (int i = 0; i < 2; ++i) {
        grid->setRowStretch(i, 1);
        grid->setColumnStretch(i, 1);
    }
    rebind();
}

RouteQuickListsPage::~RouteQuickListsPage() = default;

void RouteQuickListsPage::scheduleRefresh() {
    if (refreshQueued) return;
    refreshQueued = true;
    // Later: an editor emits from its own handlers, and the refresh re-binds it too.
    QTimer::singleShot(0, this, [this] { flush(); });
}

void RouteQuickListsPage::flush() {
    if (!refreshQueued) return;
    refreshQueued = false;
    // The Rules tab reports a change per key typed there, so a hidden page re-binds once, when shown.
    if (isVisible()) rebind();
    else stale = true;
    if (std::exchange(edited, false)) emit changed();
}

QList<Validation::FormIssue> RouteQuickListsPage::issues() {
    for (auto* editor : std::as_const(editors)) editor->finishEdit();
    // That, or Save's focus-out from a text box, can have just changed entries here.
    flush();
    if (stale) rebind();
    QList<Validation::FormIssue> out;
    const auto& order = RouteEditor::QuickListOrder();
    for (int i = 0; i < editors.size() && i < order.size(); ++i) {
        const Configs::RuleIssue pending = editors.at(i)->pendingIssue();
        if (pending.message.isEmpty()) continue;
        Validation::FormIssue item;
        item.severity = pending.severity;
        item.label = QuickListEditor::tr("%1 list").arg(RouteEditor::ListName(order.at(i)));
        item.message = QStringLiteral("\"%1\": %2").arg(RouteEditor::ElideValue(pending.value), pending.message);
        item.reveal = [editor = QPointer<QuickListEditor>(editors.at(i))]() -> QWidget* {
            return editor.isNull() ? nullptr : editor->revealPending();
        };
        out << item;
    }
    return out;
}

void RouteQuickListsPage::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (stale) rebind();
}

void RouteQuickListsPage::rebind() {
    stale = false;
    const auto& order = RouteEditor::QuickListOrder();
    for (int i = 0; i < editors.size() && i < order.size(); ++i) {
        const auto list = order.at(i);
        // Each time anew: the editor before can have added a rule.
        const auto all = RouteEditor::BuildRows(*profile, true);
        // The note naming a list's other rows numbers them as the Rules tab shows them.
        const auto shown = RouteEditor::BuildRows(*profile);
        const auto run = std::find_if(all.cbegin(), all.cend(), [list](const RouteEditor::Row& row) {
            return row.kind == RouteEditor::RowKind::QuickList && row.list == list;
        });
        // No run only once saving has dropped the empty rules.
        const bool found = run != all.cend();
        editors.at(i)->setRow(found ? *run : RouteEditor::Row{RouteEditor::RowKind::QuickList, -1, 0, list}, shown);
        editors.at(i)->setEnabled(found);
    }
}
