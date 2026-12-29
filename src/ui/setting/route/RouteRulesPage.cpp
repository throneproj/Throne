#include "include/ui/setting/route/RouteRulesPage.h"

#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/setting/route/RouteEndpointPanel.h"
#include "include/ui/setting/route/RouteQuickLists.h"
#include "include/ui/setting/route/RouteRuleEditor.h"
#include "include/ui/setting/route/RouteRuleList.h"
#include "include/ui/utils/ThemedIcon.hpp"

#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleOption>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {
    QLabel* rulesPageLabel(const QString& text, QWidget* parent, bool wrap, qreal scale) {
        auto* label = new QLabel(text, parent);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(wrap);
        label->setProperty("colorRole", QStringLiteral("muted"));
        if (scale != 1.0) {
            QFont font = label->font();
            if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * scale);
            else if (font.pixelSize() > 0) font.setPixelSize(qMax(8, qRound(font.pixelSize() * scale)));
            label->setFont(font);
        }
        return label;
    }

    QPushButton* rulesPageButton(const QString& text, QWidget* parent) {
        auto* button = new QPushButton(text, parent);
        button->setAutoDefault(false);
        return button;
    }

    // Plain text, as names come from profiles.
    bool rulesPageConfirm(QWidget* parent, const QString& title, const QString& text) {
        QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::No, parent);
        box.setTextFormat(Qt::PlainText);
        box.setDefaultButton(QMessageBox::Yes);
        return box.exec() == QMessageBox::Yes;
    }

    // An endpoint's rule only goes with its endpoint, which takes a question.
    void rulesPageNotice(QWidget* parent, QMessageBox::Icon icon, const QString& title, const QString& text) {
        QMessageBox box(icon, title, text, QMessageBox::Ok, parent);
        box.setTextFormat(Qt::PlainText);
        box.exec();
    }

    // The rules as last copied: JSON holds only the name of a rule's profile, and several can share it.
    QList<Configs::RouteRule>& rulesPageCopied() {
        static QList<Configs::RouteRule> rules;
        return rules;
    }

    QJsonArray rulesPageJson(const QList<Configs::RouteRule>& rules) {
        QJsonArray out;
        for (const auto& rule : rules) out << rule.to_share_json();
        return out;
    }

    bool rulesPageDeletable(const Configs::RouteProfile& profile, const RouteEditor::Row& row) {
        if (row.kind != RouteEditor::RowKind::QuickList) return row.kind == RouteEditor::RowKind::Rule;
        for (int i = qMax(0, row.first); i < row.first + row.count && i < profile.Rules.size(); ++i) {
            if (!profile.Rules.at(i)->isEmpty()) return true;
        }
        return false;
    }

    // QPushButton sizes an icon-only button by its icon alone; this one is square and as tall as a text button.
    class RulesPageIconButton : public QPushButton {
    public:
        RulesPageIconButton(const QString& icon, const QString& name, QWidget* parent) : QPushButton(parent) {
            setIcon(ThemedIcon(icon));
            setToolTip(name);
            setAccessibleName(name);
            setAutoDefault(false);
        }

        [[nodiscard]] QSize sizeHint() const override {
            QStyleOptionButton option;
            initStyleOption(&option);
            const QSize contents(iconSize().width(), fontMetrics().size(Qt::TextShowMnemonic, QStringLiteral("X")).height());
            const int side = style()->sizeFromContents(QStyle::CT_PushButton, &option, contents, this).height();
            return {side, side};
        }

        [[nodiscard]] QSize minimumSizeHint() const override {
            return sizeHint();
        }
    };

    // Sized by the page it shows: a QStackedWidget's own hints take the largest page, hidden ones included.
    class RulesPageStack : public QStackedWidget {
    public:
        using QStackedWidget::QStackedWidget;

        [[nodiscard]] QSize sizeHint() const override {
            const QWidget* page = currentWidget();
            return page != nullptr ? page->sizeHint() : QStackedWidget::sizeHint();
        }

        [[nodiscard]] QSize minimumSizeHint() const override {
            const QWidget* page = currentWidget();
            return page != nullptr ? page->minimumSizeHint() : QStackedWidget::minimumSizeHint();
        }

        [[nodiscard]] bool hasHeightForWidth() const override {
            const QWidget* page = currentWidget();
            return page != nullptr && page->hasHeightForWidth();
        }

        [[nodiscard]] int heightForWidth(int width) const override {
            const QWidget* page = currentWidget();
            return page != nullptr ? page->heightForWidth(width) : -1;
        }
    };
} // namespace

RouteRulesPage::RouteRulesPage(std::shared_ptr<Configs::RouteProfile> routeProfile, QWidget* parent) : QWidget(parent), profile(std::move(routeProfile)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter);

    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);
    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(6);
    newButton = rulesPageButton(tr("New rule"), left);
    duplicateButton = new RulesPageIconButton(QStringLiteral("copy"), tr("Duplicate"), left);
    deleteButton = new RulesPageIconButton(QStringLiteral("trash"), tr("Delete"), left);
    filterEdit = new QLineEdit(left);
    filterEdit->setPlaceholderText(tr("Filter rules"));
    filterEdit->setToolTip(tr("Filter by name, domain or app"));
    filterEdit->setClearButtonEnabled(true);
    toolbar->addWidget(newButton);
    toolbar->addWidget(duplicateButton);
    toolbar->addWidget(deleteButton);
    toolbar->addWidget(filterEdit, 1);
    leftLayout->addLayout(toolbar);
    list = new RouteRuleList(profile, left);
    leftLayout->addWidget(list, 1);

    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);

    detailScroll = new QScrollArea(right);
    detailScroll->setWidgetResizable(true);
    detailScroll->setFrameShape(QFrame::NoFrame);
    detailScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* detail = new QWidget(detailScroll);
    auto* detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(12, 4, 12, 12);
    stack = new RulesPageStack(detail);
    detailLayout->addWidget(stack);
    placeholder = new QWidget(stack);
    auto* placeholderLayout = new QVBoxLayout(placeholder);
    placeholderText = rulesPageLabel({}, placeholder, true, 1.0);
    placeholderText->setAlignment(Qt::AlignCenter);
    placeholderLayout->addWidget(placeholderText);
    ruleEditor = new RouteRuleEditor(stack);
    quickListEditor = new QuickListEditor(profile, stack);
    endpointPanel = new EndpointRulePanel(profile, stack);
    stack->addWidget(placeholder);
    stack->addWidget(ruleEditor);
    stack->addWidget(quickListEditor);
    stack->addWidget(endpointPanel);
    stack->setCurrentWidget(placeholder);
    detailScroll->setWidget(detail);
    detail->installEventFilter(this);
    rightLayout->addWidget(detailScroll, 1);

    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    // Weights until the handle is dragged; without them the list's size hint takes most of the width.
    splitter->setSizes({700, 1300});

    newButton->setToolTip(tr("Right-click to import from the clipboard"));
    newButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(newButton, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) { showImportMenu(newButton->mapToGlobal(pos)); });
    connect(list, &RouteRuleList::emptyMenuRequested, this, &RouteRulesPage::showImportMenu);
    auto* copyShortcut = new QShortcut(QKeySequence::Copy, list);
    copyShortcut->setContext(Qt::WidgetShortcut);
    connect(copyShortcut, &QShortcut::activated, this, &RouteRulesPage::copySelected);
    auto* pasteShortcut = new QShortcut(QKeySequence::Paste, this);
    pasteShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    pasteShortcut->setAutoRepeat(false);
    connect(pasteShortcut, &QShortcut::activated, this, &RouteRulesPage::importFromClipboard);

    connect(newButton, &QPushButton::clicked, this, &RouteRulesPage::addRule);
    connect(duplicateButton, &QPushButton::clicked, this, [this] { duplicateRow(list->selectedRow()); });
    connect(deleteButton, &QPushButton::clicked, this, &RouteRulesPage::deleteSelected);
    connect(filterEdit, &QLineEdit::textChanged, list, &RouteRuleList::setFilter);
    connect(list, &RouteRuleList::selectedRowsChanged, this, &RouteRulesPage::onSelectionChanged);
    connect(list, &RouteRuleList::moveRequested, this, &RouteRulesPage::moveSelected);
    connect(list, &RouteRuleList::toggleRequested, this, &RouteRulesPage::toggleRows);
    connect(list, &RouteRuleList::deleteRequested, this, &RouteRulesPage::deleteSelected);
    connect(list, &RouteRuleList::menuRequested, this, &RouteRulesPage::showRowMenu);
    connect(ruleEditor, &RouteRuleEditor::changed, this, [this] { rowEdited(rowOf(ruleEditor->rule())); });
    connect(quickListEditor, &QuickListEditor::changed, this, &RouteRulesPage::scheduleQuickListRebuild);
    connect(endpointPanel, &EndpointRulePanel::openEndpointsRequested, this, &RouteRulesPage::openEndpointsRequested);

    onSelectionChanged();
    fitDetailWidth();
}

RouteRulesPage::~RouteRulesPage() = default;

void RouteRulesPage::reload() {
    rebuild(selected, true);
}

void RouteRulesPage::restore(const QList<std::shared_ptr<Configs::RouteRule>>& changed) {
    const int before = list->selectedRows().value(0, -1);
    ruleEditor->restore(changed);
    rebuild(selected, true);
    if (!isVisible()) return;
    const QList<int> kept = list->selectedRows();
    // All of them, so undoing a deletion selects again what it deleted.
    const QList<int> rows = rowsOf(changed);
    if (!std::includes(kept.cbegin(), kept.cend(), rows.cbegin(), rows.cend())) selectRows(rows);
    else if (const int row = qMin(before, static_cast<int>(list->rows().size()) - 1); kept.isEmpty() && list->isRowShown(row)) list->setSelectedRows({row});
    // Out of a field that may be gone, and where the shortcut keeps working.
    list->setFocus(Qt::OtherFocusReason);
}

void RouteRulesPage::setDefaultOutbound(int outboundID) {
    list->setDefaultOutbound(outboundID);
}

void RouteRulesPage::selectRule(const std::shared_ptr<Configs::RouteRule>& rule) {
    if (const QList<int> rows = rowsOf({rule}); !rows.isEmpty()) selectRows(rows);
}

void RouteRulesPage::focusList() {
    list->setFocus(Qt::MouseFocusReason);
}

QList<Validation::FormIssue> RouteRulesPage::issues() {
    quickListEditor->finishEdit();
    // That, or Save's focus-out from the quick-list text box, may have added a rule after its row.
    runQuickListRebuild();
    QList<Validation::FormIssue> out;
    const QPointer<RouteRulesPage> self(this);
    // Rejected text is not in the list yet, and saving would drop it. A list whose only entry is being edited has no row.
    if (const Configs::RuleIssue pending = quickListEditor->pendingIssue(); !pending.message.isEmpty()) {
        Validation::FormIssue item;
        item.severity = pending.severity;
        item.label = tr("%1 list").arg(RouteEditor::ListName(RouteEditor::ListOfType(quickListEditor->rule()->type)));
        item.message = QStringLiteral("\"%1\": %2").arg(RouteEditor::ElideValue(pending.value), pending.message);
        item.reveal = [self]() -> QWidget* {
            if (self.isNull()) return nullptr;
            self->selectRule(self->quickListEditor->rule());
            self->showPage(self->quickListEditor);
            return self->quickListEditor->revealPending();
        };
        out << item;
    }
    const auto& rows = list->rows();
    for (int row = 0; row < rows.size(); ++row) {
        const RouteEditor::Row& current = rows.at(row);
        if (current.first < 0 || current.first >= profile->Rules.size()) continue;
        if (current.kind == RouteEditor::RowKind::Rule) {
            const auto rule = profile->Rules.at(current.first);
            const QString base = tr("Rule %1 \"%2\"").arg(QString::number(row + 1), rule->name);
            QList<Configs::RuleIssue> problems = RouteEditor::RuleProblems(*rule);
            // Values typed but rejected are not in the rule yet, and saving would drop them.
            if (rule == ruleEditor->rule()) {
                if (Configs::RuleIssue pending = ruleEditor->pendingIssue(); !pending.message.isEmpty()) problems.prepend(pending);
            }
            for (const auto& issue : std::as_const(problems)) {
                const bool then = issue.attr.isEmpty() || issue.attr == QLatin1String("action") || issue.attr == QLatin1String("outbound");
                Validation::FormIssue item;
                item.severity = issue.severity;
                item.label = base + QStringLiteral(" › ") + (then ? tr("Then") : RouteEditor::ConditionLabel(issue.attr));
                item.message = issue.value.isEmpty() ? issue.message : QStringLiteral("\"%1\": %2").arg(RouteEditor::ElideValue(issue.value), issue.message);
                item.reveal = [self, rule, attr = issue.attr, value = issue.value]() -> QWidget* {
                    if (self.isNull()) return nullptr;
                    self->selectRule(rule);
                    if (self->ruleEditor->rule() != rule) return self->list;
                    return self->ruleEditor->reveal(attr, value);
                };
                out << item;
            }
        } else if (current.kind == RouteEditor::RowKind::QuickList) {
            const auto entries = QuickLists::Entries(*profile, current.first, current.count);
            for (int i = 0; i < entries.size(); ++i) {
                const QuickLists::Entry& entry = entries.at(i);
                if (entry.issue.message.isEmpty()) continue;
                Validation::FormIssue item;
                // A turned-off list never blocks saving.
                item.severity = entry.rule != nullptr && entry.rule->disabled ? Validation::Severity::Warning : entry.issue.severity;
                item.label = tr("%1 list").arg(RouteEditor::ListName(current.list));
                item.message = tr("Entry %1 (\"%2\"): %3").arg(QString::number(i + 1), RouteEditor::ElideValue(entry.value), entry.issue.message);
                item.reveal = [self, entry]() -> QWidget* {
                    if (self.isNull()) return nullptr;
                    self->selectRule(entry.rule);
                    return self->quickListEditor->revealEntry(entry);
                };
                out << item;
            }
        }
    }
    return out;
}

std::shared_ptr<Configs::RouteRule> RouteRulesPage::firstRuleOf(int row) const {
    const auto& rows = list->rows();
    if (row < 0 || row >= rows.size()) return nullptr;
    const int first = rows.at(row).first;
    return first >= 0 && first < profile->Rules.size() ? profile->Rules.at(first) : nullptr;
}

int RouteRulesPage::rowOf(const std::shared_ptr<Configs::RouteRule>& rule) const {
    if (rule == nullptr) return -1;
    return RouteEditor::RowOfRule(list->rows(), static_cast<int>(profile->Rules.indexOf(rule)));
}

QList<int> RouteRulesPage::rowsOf(const QList<std::shared_ptr<Configs::RouteRule>>& rules) const {
    QList<int> rows;
    for (const auto& rule : rules) {
        if (const int row = rowOf(rule); row >= 0) rows << row;
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    return rows;
}

std::shared_ptr<Configs::RouteRule> RouteRulesPage::selectedRule() const {
    return selected.size() == 1 ? selected.first() : nullptr;
}

void RouteRulesPage::selectRows(const QList<int>& rows) {
    if (!std::all_of(rows.cbegin(), rows.cend(), [this](int row) { return list->isRowShown(row); })) filterEdit->clear();
    list->setSelectedRows(rows);
}

void RouteRulesPage::rebuild(const QList<std::shared_ptr<Configs::RouteRule>>& keep, bool recompute, bool keepDraft) {
    list->rebuild(recompute);
    // The rebuilt list selects nothing and says nothing, so the page shows the rows itself.
    if (const QList<int> rows = rowsOf(keep); !rows.isEmpty()) list->setSelectedRows(rows);
    // Editing moves an entry into the input. Keep the editor open when that was its last entry.
    else if (!keepDraft) onSelectionChanged();
}

void RouteRulesPage::onSelectionChanged() {
    const auto& rows = list->rows();
    const QList<int> picked = list->selectedRows();
    const auto before = selectedRule();
    selected.clear();
    for (const int row : picked) selected << firstRuleOf(row);
    const auto rule = selectedRule();
    if (rule == nullptr) {
        ruleEditor->setRule(nullptr);
        placeholderText->setText(picked.isEmpty() ? tr("Select a rule to edit it.") : tr("%n rules selected", nullptr, static_cast<int>(picked.size())));
        showPage(placeholder);
    } else {
        const RouteEditor::Row current = rows.at(picked.first());
        switch (current.kind) {
            case RouteEditor::RowKind::Rule:
                ruleEditor->setRule(rule);
                showPage(ruleEditor);
                break;
            case RouteEditor::RowKind::QuickList:
                ruleEditor->setRule(nullptr);
                quickListEditor->setRow(current, rows);
                showPage(quickListEditor);
                break;
            case RouteEditor::RowKind::Endpoint:
                ruleEditor->setRule(nullptr);
                endpointPanel->setRule(rule);
                showPage(endpointPanel);
                break;
        }
    }
    if (rule != before) detailScroll->verticalScrollBar()->setValue(0);
    updateActions();
}

void RouteRulesPage::showPage(QWidget* page) {
    if (stack->currentWidget() == page) return;
    stack->setCurrentWidget(page);
    stack->updateGeometry();
    fitDetailWidth();
}

// The editor pane never scrolls sideways, so the splitter must leave it the shown page's minimum width.
void RouteRulesPage::fitDetailWidth() {
    const QWidget* detail = detailScroll->widget();
    const int need = detail->minimumSizeHint().width() + detailScroll->verticalScrollBar()->sizeHint().width() + 2 * detailScroll->frameWidth();
    if (detailScroll->minimumWidth() != need) detailScroll->setMinimumWidth(need);
}

bool RouteRulesPage::eventFilter(QObject* watched, QEvent* event) {
    if (watched == detailScroll->widget() && event->type() == QEvent::LayoutRequest) fitDetailWidth();
    return QWidget::eventFilter(watched, event);
}

void RouteRulesPage::updateActions() {
    const auto& rows = list->rows();
    const int row = list->selectedRow();
    const bool valid = row >= 0 && row < rows.size();
    const RouteEditor::RowKind kind = valid ? rows.at(row).kind : RouteEditor::RowKind::Rule;
    duplicateButton->setEnabled(valid && kind == RouteEditor::RowKind::Rule);
    const QList<int> picked = list->selectedRows();
    deleteButton->setEnabled((valid && kind == RouteEditor::RowKind::Endpoint) ||
                             std::any_of(picked.cbegin(), picked.cend(), [&](int at) { return rulesPageDeletable(*profile, rows.at(at)); }));
    QString tip = tr("Delete");
    if (valid && kind == RouteEditor::RowKind::QuickList) tip = tr("Remove all entries");
    else if (valid && kind == RouteEditor::RowKind::Endpoint) tip = tr("Remove endpoint");
    deleteButton->setToolTip(tip);
    deleteButton->setAccessibleName(tip);
}

void RouteRulesPage::rowEdited(int row) {
    if (row >= 0) list->refreshRow(row);
    emit changed();
}

void RouteRulesPage::scheduleQuickListRebuild() {
    if (quickListRebuildQueued) return;
    quickListRebuildQueued = true;
    quickListEdited = quickListEditor->rule();
    // Later: the editor emits from its own handlers, and a rule it added after its row reshapes the rows.
    QTimer::singleShot(0, this, [this] { runQuickListRebuild(); });
}

void RouteRulesPage::runQuickListRebuild() {
    if (!quickListRebuildQueued) return;
    quickListRebuildQueued = false;
    const auto edited = std::exchange(quickListEdited, nullptr);
    const bool draft = edited && selectedRule() == edited && stack->currentWidget() == quickListEditor && quickListEditor->hasPendingEntry();
    rebuild(selected, false, draft);
    if (const int row = rowOf(edited); row >= 0) list->refreshRow(row);
    updateActions();
    emit changed();
}

int RouteRulesPage::insertionIndex() const {
    const int count = static_cast<int>(profile->Rules.size());
    const QList<int> picked = list->selectedRows();
    if (picked.isEmpty()) return count;
    const RouteEditor::Row& last = list->rows().at(picked.last());
    return qBound(0, last.first + last.count, count);
}

void RouteRulesPage::addRule() {
    QSet<QString> taken;
    for (const auto& rule : std::as_const(profile->Rules)) taken.insert(rule->name);
    int number = 1;
    while (taken.contains(tr("Rule %1").arg(number))) ++number;
    auto rule = std::make_shared<Configs::RouteRule>();
    rule->name = tr("Rule %1").arg(number);

    profile->Rules.insert(insertionIndex(), rule);
    // The new row must show, and a filter would hide it.
    if (!filterEdit->text().isEmpty()) filterEdit->clear();
    rebuild({rule}, false);
    ruleEditor->focusName();
    emit changed();
}

void RouteRulesPage::duplicateRow(int row) {
    const auto& rows = list->rows();
    if (row < 0 || row >= rows.size() || rows.at(row).kind != RouteEditor::RowKind::Rule) return;
    const int at = rows.at(row).first;
    const auto source = firstRuleOf(row);
    if (source == nullptr) return;
    QSet<QString> taken;
    for (const auto& rule : std::as_const(profile->Rules)) taken.insert(rule->name);
    const QString base = tr("%1 copy").arg(source->name);
    QString name = base;
    for (int n = 2; taken.contains(name); ++n) name = QStringLiteral("%1 (%2)").arg(base, QString::number(n));
    auto copy = std::make_shared<Configs::RouteRule>(*source);
    copy->name = name;
    copy->remote = false;
    profile->Rules.insert(at + 1, copy);
    rebuild({copy}, false);
    emit changed();
}

QList<std::shared_ptr<Configs::RouteRule>> RouteRulesPage::exportableRules() const {
    QList<std::shared_ptr<Configs::RouteRule>> out;
    for (const int row : list->selectedRows()) {
        if (list->rows().at(row).kind != RouteEditor::RowKind::Rule) continue;
        const auto rule = firstRuleOf(row);
        if (rule == nullptr) continue;
        const QString action = rule->effective_action();
        const bool routes = action == QLatin1String("route") || action == QLatin1String("bypass");
        if (!routes || rule->outboundID < 0 || RouteEditor::ProfileExists(rule->outboundID)) out << rule;
    }
    return out;
}

void RouteRulesPage::copySelected() {
    QList<Configs::RouteRule> rules;
    for (const auto& rule : exportableRules()) rules << *rule;
    if (rules.isEmpty()) return;
    QGuiApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(rulesPageJson(rules)).toJson()).trimmed());
    rulesPageCopied() = rules;
}

void RouteRulesPage::importFromClipboard() {
    focusList();
    // An entry the quick-list editor just took in may have added a rule.
    runQuickListRebuild();

    QString text = QGuiApplication::clipboard()->text().trimmed();
    // Rules picked out of a config come without brackets, often with the comma that followed them.
    if (text.endsWith(QLatin1Char(','))) text.chop(1);
    if (text.startsWith(QLatin1Char('{'))) text = QLatin1Char('[') + text + QLatin1Char(']');
    const QJsonArray array = QJsonDocument::fromJson(text.toUtf8()).array();

    QList<std::shared_ptr<Configs::RouteRule>> rules;
    QString error, warnings;
    if (!array.isEmpty()) {
        if (rulesPageJson(rulesPageCopied()) == array) {
            for (const auto& rule : std::as_const(rulesPageCopied())) rules << std::make_shared<Configs::RouteRule>(rule);
        } else {
            rules = Configs::RouteProfile::parseJsonArray(array, &error, &warnings);
        }
    }
    // An endpoint's rule belongs to the endpoints of the profile it came from.
    rules.removeIf([](const auto& rule) { return rule->type == Configs::endpointPreferredBy; });
    if (rules.isEmpty()) {
        rulesPageNotice(this, QMessageBox::Warning, tr("Import from clipboard"), error.isEmpty() ? tr("The clipboard has no routing rule in JSON.") : error);
        return;
    }

    QSet<QString> taken;
    for (const auto& rule : std::as_const(profile->Rules)) taken.insert(rule->name);
    int at = insertionIndex();
    for (const auto& rule : std::as_const(rules)) {
        // A quick list's rule would start a second list of the same kind.
        rule->type = Configs::custom;
        rule->remote = false;
        if (!rule->name.trimmed().isEmpty()) rule->name = Configs::RouteProfile::NumberedRuleName(rule->name, taken);
        taken.insert(rule->name);
        profile->Rules.insert(at++, rule);
    }
    // The new rows must show, and a filter would hide them.
    if (!filterEdit->text().isEmpty()) filterEdit->clear();
    rebuild(rules, false);
    emit changed();
    if (!warnings.isEmpty()) rulesPageNotice(this, QMessageBox::Information, tr("Imported with warnings"), warnings.trimmed());
}

void RouteRulesPage::showImportMenu(const QPoint& globalPos) {
    QMenu menu(this);
    QAction* paste = menu.addAction(tr("Import from clipboard"));
    paste->setShortcut(QKeySequence::Paste);
    if (menu.exec(globalPos) == paste) importFromClipboard();
}

void RouteRulesPage::deleteSelected() {
    const auto& rows = list->rows();
    QList<int> picked = list->selectedRows();
    if (picked.size() == 1 && rows.at(picked.first()).kind == RouteEditor::RowKind::Endpoint) {
        removeEndpoint(picked.first());
        return;
    }
    picked.removeIf([&](int row) { return !rulesPageDeletable(*profile, rows.at(row)); });
    if (picked.isEmpty()) return;
    const auto next = neighbourOf(picked);
    QList<std::shared_ptr<Configs::RouteRule>> gone;
    for (const int row : std::as_const(picked)) {
        const RouteEditor::Row& current = rows.at(row);
        if (current.kind == RouteEditor::RowKind::Rule) {
            gone << firstRuleOf(row);
            continue;
        }
        if (firstRuleOf(row) == quickListEditor->rule()) quickListEditor->clearField();
        // A quick list's rules stay, empty: saving drops them.
        for (int i = qMax(0, current.first); i < current.first + current.count && i < profile->Rules.size(); ++i) {
            const auto& rule = profile->Rules.at(i);
            for (const QString& attr : RouteEditor::SetConditions(*rule)) rule->set_field_value(attr, {});
        }
    }
    profile->Rules.removeIf([&gone](const auto& rule) { return gone.contains(rule); });
    rebuild({next}, false);
    emit changed();
}

void RouteRulesPage::removeEndpoint(int row) {
    const auto rule = firstRuleOf(row);
    if (rule == nullptr) return;
    const int endpointId = rule->outboundID;
    // The old dialog's questions, kept under its context.
    const QString title = QCoreApplication::translate("RouteItem", "Endpoint rule");
    if (const int owner = RouteEditor::InnerHopOwner(*profile, endpointId); owner >= 0) {
        const QString text = QCoreApplication::translate("RouteItem",
                                                         "This rule belongs to \"%1\", an inner hop of the endpoint \"%2\".\n\n"
                                                         "Stop routing to that endpoint's inner hops?")
                                 .arg(RouteEditor::ProfileName(endpointId), RouteEditor::ProfileName(owner));
        if (rulesPageConfirm(this, title, text)) emit innerHopsOffRequested(owner);
        return;
    }
    const QString text = QCoreApplication::translate("RouteItem",
                                                     "This rule belongs to the endpoint \"%1\" and cannot be deleted on its own.\n\n"
                                                     "Remove that endpoint from this routing profile as well?")
                             .arg(RouteEditor::ProfileName(endpointId));
    if (rulesPageConfirm(this, title, text)) emit endpointRemovalRequested(endpointId);
}

void RouteRulesPage::moveSelected(int gap) {
    if (!RouteEditor::MoveRows(*profile, list->rows(), list->selectedRows(), gap)) return;
    rebuild(selected, true);
    emit changed();
}

bool RouteRulesPage::rowsDisabled(const QList<int>& picked) const {
    const auto& rows = list->rows();
    for (const int row : picked) {
        const RouteEditor::Row& current = rows.at(row);
        if (current.kind == RouteEditor::RowKind::Endpoint) continue;
        for (int i = qMax(0, current.first); i < current.first + current.count && i < profile->Rules.size(); ++i) {
            if (!profile->Rules.at(i)->disabled) return false;
        }
    }
    return true;
}

void RouteRulesPage::toggleRows(QList<int> picked) {
    const auto& rows = list->rows();
    picked.removeIf([&rows](int row) { return row < 0 || row >= rows.size() || rows.at(row).kind == RouteEditor::RowKind::Endpoint; });
    if (picked.isEmpty()) return;
    const bool disabled = !rowsDisabled(picked);
    for (const int row : std::as_const(picked)) {
        const RouteEditor::Row current = rows.at(row);
        for (int i = qMax(0, current.first); i < current.first + current.count && i < profile->Rules.size(); ++i) profile->Rules.at(i)->disabled = disabled;
        list->refreshRow(row);
        if (firstRuleOf(row) == selectedRule()) {
            if (current.kind == RouteEditor::RowKind::Rule) ruleEditor->refresh();
            else quickListEditor->setRow(current, rows);
        }
    }
    emit changed();
}

void RouteRulesPage::showRowMenu(const QPoint& globalPos) {
    const auto& rows = list->rows();
    const QList<int> picked = list->selectedRows();
    if (picked.isEmpty()) return;

    QMenu menu(this);
    QAction* duplicate = nullptr;
    if (picked.size() == 1 && rows.at(picked.first()).kind == RouteEditor::RowKind::Rule) {
        duplicate = menu.addAction(tr("Duplicate"));
    }
    QAction* copy = nullptr;
    if (std::any_of(picked.cbegin(), picked.cend(), [&rows](int row) { return rows.at(row).kind == RouteEditor::RowKind::Rule; })) {
        copy = menu.addAction(tr("Export"));
        copy->setShortcut(QKeySequence::Copy);
        copy->setEnabled(!exportableRules().isEmpty());
        menu.addSeparator();
    }
    QAction* top = menu.addAction(tr("Move to top"));
    top->setEnabled(picked.last() >= picked.size());
    QAction* bottom = menu.addAction(tr("Move to bottom"));
    bottom->setEnabled(picked.first() < rows.size() - picked.size());
    QAction* toggle = nullptr;
    if (std::any_of(picked.cbegin(), picked.cend(), [&rows](int row) { return rows.at(row).kind != RouteEditor::RowKind::Endpoint; })) {
        menu.addSeparator();
        toggle = menu.addAction(rowsDisabled(picked) ? tr("Enable") : tr("Disable"));
    }
    menu.addSeparator();
    // Named and enabled like the toolbar's button, which stands for the same rows.
    QAction* remove = menu.addAction(deleteButton->toolTip());
    remove->setEnabled(deleteButton->isEnabled());

    const QAction* action = menu.exec(globalPos);
    if (action == nullptr) return;
    // The menu ran its own event loop: read the selection again.
    if (action == duplicate) duplicateRow(list->selectedRow());
    else if (action == copy) {
        copySelected();
        QToolTip::showText(globalPos, tr("Copied!"), this, {}, 1500);
    }
    else if (action == top) moveSelected(0);
    else if (action == bottom) moveSelected(static_cast<int>(list->rows().size()));
    else if (action == toggle) toggleRows(list->selectedRows());
    else if (action == remove) deleteSelected();
}

std::shared_ptr<Configs::RouteRule> RouteRulesPage::neighbourOf(const QList<int>& picked) const {
    const int count = static_cast<int>(list->rows().size());
    for (int i = picked.last() + 1; i < count; ++i) {
        if (list->isRowShown(i)) return firstRuleOf(i);
    }
    for (int i = picked.last() - 1; i >= 0; --i) {
        if (list->isRowShown(i) && !picked.contains(i)) return firstRuleOf(i);
    }
    return nullptr;
}
