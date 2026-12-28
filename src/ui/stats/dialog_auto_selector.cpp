#include "include/ui/stats/dialog_auto_selector.h"

#include "include/configs/outbounds/autoselector.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/ItemViewFit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace
{
    enum Column {
        ColRank = 0,
        ColTier,
        ColName,
        ColState,
        ColLatency,
        ColChecks,
        ColDials,
        ColTraffic,
        ColLastOK,
        ColNote,
        ColCount
    };

    QString agoText(qint64 ms)
    {
        if (ms <= 0) return QObject::tr("never");
        const auto secs = (QDateTime::currentMSecsSinceEpoch() - ms) / 1000;
        if (secs < 5) return QObject::tr("just now");
        if (secs < 60) return QObject::tr("%1s ago").arg(secs);
        if (secs < 3600) return QObject::tr("%1m ago").arg(secs / 60);
        return QObject::tr("%1h ago").arg(secs / 3600);
    }

    QString stateText(const Stats::AutoSelectorMemberView &member)
    {
        if (member.state == "ok") return QObject::tr("Working");
        if (member.state == "degraded") return QObject::tr("Unstable");
        if (member.state == "untested") return QObject::tr("Not checked");
        if (member.state == "dead") return QObject::tr("Failing");
        if (member.state == "cooldown") return QObject::tr("Paused");
        if (member.state == "suspect") return QObject::tr("Suspect");
        if (member.isStalled()) return QObject::tr("Stalls");
        return member.state;
    }

    int stateOrder(const Stats::AutoSelectorMemberView &member)
    {
        if (member.state == "ok") return 0;
        if (member.state == "degraded") return 1;
        if (member.state == "untested") return 2;
        if (member.state == "suspect") return 3;
        if (member.state == "cooldown") return 4;
        if (member.isStalled()) return 5;
        return 6; // dead
    }

    QString realTrafficTip(const Stats::AutoSelectorMemberView &member)
    {
        const auto firstReply = member.firstByteMs > 0
                                    ? QObject::tr("Time to the first reply: %1 ms on average.")
                                          .arg(member.firstByteMs)
                                    : QObject::tr("Time to the first reply: none yet.");
        const auto recent = QObject::tr("Recently %1 answered and %2 failed.")
                                .arg(member.recentAnswered)
                                .arg(member.recentFailed);
        return firstReply + QLatin1Char('\n') + recent;
    }

    struct Key {
        bool known = false;
        double value = 0;
    };

    Key latencyKey(const Stats::AutoSelectorMemberView &m) { return {m.samples > 0 && m.averageMs > 0, static_cast<double>(m.averageMs)}; }

    Key checksKey(const Stats::AutoSelectorMemberView &m)
    {
        if (m.samples <= 0) return {};
        return {true, static_cast<double>(m.samples - m.failures) / m.samples};
    }

    Key dialsKey(const Stats::AutoSelectorMemberView &m)
    {
        if (m.dialTotal <= 0) return {};
        return {true, static_cast<double>(m.dialTotal - m.dialFail) / m.dialTotal};
    }

    Key lastOKKey(const Stats::AutoSelectorMemberView &m) { return {m.lastOKms > 0, static_cast<double>(m.lastOKms)}; }

    struct FailbackContext {
        // -1 unless the priority strategy chose the member in use; a pin holds it whatever the tiers say.
        int selectedPriority = -1;
        int checks = 0;
        qint64 delayMs = 0;
    };

    FailbackContext failbackContext(const Stats::AutoSelectorView &view)
    {
        FailbackContext context;
        if (!view.prioritized() || (!view.pinnedTag.isEmpty() && view.pinnedTag == view.selectedTag)) return context;
        context.selectedPriority = view.selectedPriority();
        context.checks = view.failbackChecks;
        context.delayMs = view.failbackDelayMs;
        return context;
    }

    QString noteText(const Stats::AutoSelectorMemberView &member, const FailbackContext &failback)
    {
        if (member.pinned) {
            if (member.selected) return QObject::tr("your choice, carrying traffic now");
            return QObject::tr("your choice, but not usable right now");
        }
        if (member.selected) return QObject::tr("carrying traffic now");
        if (member.priority < failback.selectedPriority && member.isUsable()) {
            if (member.streak < failback.checks) {
                return QObject::tr("recovering — %1 of %2 checks passed").arg(member.streak).arg(failback.checks);
            }
            const auto remainingMs = member.lastFailureMs + failback.delayMs - QDateTime::currentMSecsSinceEpoch();
            if (remainingMs > 0) return QObject::tr("recovering — moving back in %1s").arg((remainingMs + 999) / 1000);
            return QObject::tr("recovering");
        }
        if (member.isSuspect()) {
            const auto remainingMs = member.suspectUntilMs - QDateTime::currentMSecsSinceEpoch();
            if (remainingMs > 0) return QObject::tr("real connections failing — retried in %1s").arg((remainingMs + 999) / 1000);
            return QObject::tr("real connections failing — retried soon");
        }
        if (member.isStalled()) return QObject::tr("connections freeze once data flows");
        if (member.state == "cooldown") {
            const auto secs = (member.cooldownUntilMs - QDateTime::currentMSecsSinceEpoch()) / 1000;
            if (secs > 0) return QObject::tr("failed to connect, retrying in %1s").arg(secs);
            return QObject::tr("failed to connect");
        }
        if (member.state == "dead") {
            return member.lastError.isEmpty() ? QObject::tr("every check failed") : member.lastError;
        }
        if (member.qualified) return QObject::tr("ready to take over");
        if (member.state == "untested") {
            return member.active ? QObject::tr("check in progress") : QObject::tr("queued for checking");
        }
        if (member.failures > 0) return QObject::tr("%1 of %2 checks failed").arg(member.failures).arg(member.samples);
        return {};
    }
}

DialogAutoSelector::DialogAutoSelector(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("Auto Selector Stats"));

    auto *layout = new QVBoxLayout(this);

    m_selector = new QComboBox(this);
    m_selector->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_selector->hide();
    connect(m_selector, &QComboBox::activated, this, [this](int index) {
        m_groupTag = m_selector->itemData(index).toString();
        refresh();
    });
    layout->addWidget(m_selector, 0, Qt::AlignLeading);

    m_headline = new QLabel(this);
    auto headlineFont = m_headline->font();
    headlineFont.setBold(true);
    m_headline->setFont(headlineFont);
    m_headline->setWordWrap(true);
    layout->addWidget(m_headline);

    m_detail = new QLabel(this);
    m_detail->setWordWrap(true);
    layout->addWidget(m_detail);

    auto *controls = new QHBoxLayout();
    m_onlyProblems = new QCheckBox(tr("Only show profiles with problems"), this);
    connect(m_onlyProblems, &QCheckBox::toggled, this, [this] { refresh(); });
    controls->addWidget(m_onlyProblems);
    controls->addStretch();

    m_pin = new QPushButton(tr("Use this profile"), this);
    m_pin->setToolTip(tr("Prefer the selected profile over the ranking while it works."));
    connect(m_pin, &QPushButton::clicked, this, [this] { applySelection(highlightedTag()); });
    controls->addWidget(m_pin);

    m_release = new QPushButton(tr("Back to automatic"), this);
    m_release->setToolTip(tr("Stop preferring a particular profile and let the ranking decide again."));
    connect(m_release, &QPushButton::clicked, this, [this] { applySelection({}); });
    controls->addWidget(m_release);

    m_recheck = new QPushButton(tr("Check all now"), this);
    m_recheck->setToolTip(tr("Re-measure every running profile now."));
    connect(m_recheck, &QPushButton::clicked, this, [this] {
        m_footer->setText(tr("Re-checking every profile..."));
        Stats::autoSelectorMonitor->RequestRecheck(m_groupTag, [self = QPointer<DialogAutoSelector>(this)](const QString &error) {
            if (self && !error.isEmpty()) self->m_footer->setText(error);
        });
    });
    controls->addWidget(m_recheck);
    layout->addLayout(controls);

    m_table = new QTableWidget(this);
    m_table->setItemDelegate(new ItemViewFit::Delegate(m_table));
    m_table->setColumnCount(ColCount);
    m_table->setHorizontalHeaderLabels({"#", tr("Tier"), tr("Profile"), tr("Status"), tr("Latency"),
                                        tr("Checks"), tr("Connects"), tr("Real traffic"), tr("Last OK"), tr("Notes")});
    m_table->setColumnHidden(ColTier, true);
    m_table->setColumnHidden(ColTraffic, true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setAlternatingRowColors(true);

    auto *header = m_table->horizontalHeader();
    header->setSectionsClickable(true);
    header->setSortIndicatorShown(true);
    header->setSortIndicator(m_sortColumn, m_sortOrder);
    connect(header, &QHeaderView::sectionClicked, this, &DialogAutoSelector::onHeaderClicked);
    // Stretch would fight the user's column widths on every poll.
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(true);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &DialogAutoSelector::updateSelectionButtons);
    connect(m_table, &QTableWidget::itemDoubleClicked, this, [this](QTableWidgetItem *) {
        applySelection(highlightedTag());
    });
    layout->addWidget(m_table, 1);

    m_footer = new QLabel(this);
    m_footer->setWordWrap(true);
    layout->addWidget(m_footer);

    refresh();
    fitToColumns();
}

// A QTableWidget's size hint is a fixed default unrelated to its column count.
void DialogAutoSelector::fitToColumns()
{
    int needed = 2 * m_table->frameWidth() + m_table->verticalScrollBar()->sizeHint().width() + 24;
    for (int column = 0; column < ColCount; column++) needed += m_table->columnWidth(column);

    const auto available = QGuiApplication::primaryScreen()->availableGeometry().size();
    const QSize target(std::max({needed, sizeHint().width(), 900}), std::max(sizeHint().height(), 620));
    resize(target.boundedTo(available));
}

QString DialogAutoSelector::highlightedTag() const
{
    const auto rows = m_table->selectionModel() != nullptr ? m_table->selectionModel()->selectedRows()
                                                           : QModelIndexList{};
    if (rows.isEmpty()) return {};
    // The tag rides on the name cell: sorting and filtering reorder rows under the selection.
    const auto *item = m_table->item(rows.first().row(), ColName);
    return item == nullptr ? QString() : item->data(Qt::UserRole).toString();
}

void DialogAutoSelector::updateSelectionButtons()
{
    const auto tag = highlightedTag();
    m_pin->setEnabled(!m_selecting && !tag.isEmpty() && tag != m_pinnedTag);
    m_release->setEnabled(!m_selecting && !m_pinnedTag.isEmpty());
}

void DialogAutoSelector::applySelection(const QString &tag)
{
    if (m_selecting || (tag.isEmpty() && m_pinnedTag.isEmpty())) return;
    m_selecting = true;
    updateSelectionButtons();
    Stats::autoSelectorMonitor->RequestSelect(m_groupTag, tag, [self = QPointer<DialogAutoSelector>(this), groupTag = m_groupTag, tag](const QString &error) {
        if (self) self->selectionApplied(groupTag, tag, error);
    });
}

void DialogAutoSelector::selectionApplied(const QString &groupTag, const QString &tag, const QString &error)
{
    m_selecting = false;
    if (!error.isEmpty() || !currentView().valid || groupTag != m_groupTag) {
        refresh();
        if (!error.isEmpty()) m_footer->setText(tr("Could not change the profile: %1").arg(error));
        return;
    }
    // The core applies this at once, but the table only catches up on the next poll.
    m_pinnedTag = tag;
    m_footer->setText(tag.isEmpty() ? tr("Back to automatic — the selector will choose again.")
                                    : tr("Now using your chosen profile."));
    updateSelectionButtons();
}

Stats::AutoSelectorView DialogAutoSelector::currentView()
{
    const auto views = Stats::autoSelectorMonitor->Snapshots();
    auto picked = std::ranges::find(views, m_groupTag, &Stats::AutoSelectorView::groupTag);
    if (picked == views.end()) picked = views.begin();
    if (picked != views.end()) m_groupTag = picked->groupTag;

    bool listed = m_selector->count() == views.size();
    QStringList labels;
    for (const auto &view : views) {
        const auto i = static_cast<int>(labels.size());
        labels << (view.forRule ? tr("%1 (routing rules)").arg(view.name) : view.name);
        listed = listed && m_selector->itemText(i) == labels[i] && m_selector->itemData(i).toString() == view.groupTag;
    }
    // Refilling on every poll would close the open list.
    if (!listed) {
        m_selector->clear();
        for (int i = 0; i < labels.size(); i++) m_selector->addItem(labels[i], views[i].groupTag);
    }
    m_selector->setCurrentIndex(m_selector->findData(m_groupTag));
    m_selector->setVisible(views.size() > 1);
    return picked == views.end() ? Stats::AutoSelectorView{} : *picked;
}

void DialogAutoSelector::refresh()
{
    const auto view = currentView();
    if (!view.valid) {
        m_headline->setText(tr("No auto selector is running."));
        m_detail->clear();
        m_footer->clear();
        m_table->setRowCount(0);
        m_recheck->setEnabled(false);
        m_pinnedTag.clear();
        updateSelectionButtons();
        return;
    }
    m_recheck->setEnabled(view.membersTotal > 0);
    m_pinnedTag = view.pinnedTag;
    updateSelectionButtons();
    m_headline->setText(view.summary());
    m_detail->setText(view.detail());

    QStringList footer;
    if (view.suspended) {
        footer << tr("Checks are paused because this machine has no network connection. "
                     "No profile is being blamed for it, and the ranking is frozen until the "
                     "connection returns.");
    } else if (view.phase != "idle") {
        if (view.roundsCompleted > 0) footer << tr("Last check round %1.").arg(agoText(view.lastRoundMs));
        if (view.nextRoundMs > 0) {
            const auto secs = (view.nextRoundMs - QDateTime::currentMSecsSinceEpoch()) / 1000;
            if (secs > 0) footer << tr("Next in %1s.").arg(secs);
        }
    }
    if (const int tier = view.selectedPriority(); view.prioritized() && tier >= 0) {
        footer << tr("Using tier %1: %2.").arg(QString::number(tier + 1), view.tierLabel(tier));
        if (failbackContext(view).selectedPriority > 0) {
            footer << tr("It moves back up once a profile from a higher tier passes %1 checks in a row and goes %2 s "
                         "without a failure.")
                          .arg(view.failbackChecks)
                          .arg(view.failbackDelayMs / 1000);
        }
    }
    if (view.passive) {
        footer << tr("Learning from real connections: %n site(s) remember a profile.", nullptr, view.sitesRemembered);
    }
    if (!view.pinnedTag.isEmpty()) {
        const auto pinnedName = view.pinnedName.isEmpty() ? view.pinnedTag : view.pinnedName;
        footer << (view.pinnedTag == view.selectedTag
                       ? tr("Using %1 because you chose it.").arg(pinnedName)
                       : tr("You chose %1, but it is not working right now, so the selector picked "
                            "another. It will go back to yours once it recovers.")
                             .arg(pinnedName));
    }
    if (!view.lastSwitchReason.isEmpty() && view.lastSwitchMs > 0) {
        footer << tr("Last switch %1 (%2).").arg(agoText(view.lastSwitchMs), view.lastSwitchReason);
    }
    if (view.forRule && view.membersTotal > Configs::autoSelector::kRulePoolSize) {
        footer << tr("Only routing rules use this selector, so it keeps up with %1 profiles at a time and moves on to the next ones when all of them fail.")
                      .arg(Configs::autoSelector::kRulePoolSize);
    }
    if (view.exhaustedSinceMs > 0) {
        footer << tr("Nothing is working right now — if this holds, the selector will rebuild from the "
                     "next best profiles.");
    }
    m_footer->setText(footer.join(" "));

    if (m_table->isColumnHidden(ColTier) == view.prioritized()) m_table->setColumnHidden(ColTier, !view.prioritized());
    if (m_table->isColumnHidden(ColTraffic) == view.passive) m_table->setColumnHidden(ColTraffic, !view.passive);
    buildRows(view);
}

void DialogAutoSelector::sortRows(QList<Stats::AutoSelectorMemberView> &rows, const Stats::AutoSelectorView &view) const
{
    const bool ascending = m_sortOrder == Qt::AscendingOrder;
    const int column = m_sortColumn;
    const auto failback = failbackContext(view);

    const auto compareKeys = [ascending](const Key &left, const Key &right, bool &decided) {
        decided = true;
        if (left.known != right.known) return left.known; // unknowns always last
        if (!left.known) { decided = false; return false; }
        if (left.value == right.value) { decided = false; return false; }
        return ascending ? left.value < right.value : left.value > right.value;
    };

    std::stable_sort(rows.begin(), rows.end(),
                     [&](const Stats::AutoSelectorMemberView &a, const Stats::AutoSelectorMemberView &b) {
        bool decided = false;
        bool result = false;
        switch (column) {
            case ColTier:
                if (a.priority != b.priority) return ascending ? a.priority < b.priority : a.priority > b.priority;
                break;
            case ColName: {
                const int cmp = QString::compare(a.name.isEmpty() ? a.tag : a.name,
                                                 b.name.isEmpty() ? b.tag : b.name, Qt::CaseInsensitive);
                if (cmp != 0) return ascending ? cmp < 0 : cmp > 0;
                break;
            }
            case ColState:
                if (stateOrder(a) != stateOrder(b))
                    return ascending ? stateOrder(a) < stateOrder(b) : stateOrder(a) > stateOrder(b);
                break;
            case ColLatency: result = compareKeys(latencyKey(a), latencyKey(b), decided); break;
            case ColChecks: result = compareKeys(checksKey(a), checksKey(b), decided); break;
            case ColDials: result = compareKeys(dialsKey(a), dialsKey(b), decided); break;
            case ColTraffic:
                if (a.recentFailed != b.recentFailed)
                    return ascending ? a.recentFailed < b.recentFailed : a.recentFailed > b.recentFailed;
                if (a.passiveFailed != b.passiveFailed)
                    return ascending ? a.passiveFailed < b.passiveFailed : a.passiveFailed > b.passiveFailed;
                break;
            case ColLastOK: result = compareKeys(lastOKKey(a), lastOKKey(b), decided); break;
            case ColNote: {
                const int cmp = QString::compare(noteText(a, failback), noteText(b, failback), Qt::CaseInsensitive);
                if (cmp != 0) return ascending ? cmp < 0 : cmp > 0;
                break;
            }
            default: // ColRank
                if (a.rank != b.rank) return ascending ? a.rank < b.rank : a.rank > b.rank;
                break;
        }
        if (decided) return result;
        // Rank is the tiebreak everywhere, so equal rows don't shuffle between polls.
        return a.rank < b.rank;
    });
}

void DialogAutoSelector::onHeaderClicked(int column)
{
    if (column == m_sortColumn) {
        m_sortOrder = m_sortOrder == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
    } else {
        m_sortColumn = column;
        m_sortOrder = (column == ColLastOK || column == ColChecks || column == ColDials)
                          ? Qt::DescendingOrder
                          : Qt::AscendingOrder;
    }
    m_table->horizontalHeader()->setSortIndicator(m_sortColumn, m_sortOrder);
    refresh();
}

void DialogAutoSelector::buildRows(const Stats::AutoSelectorView &view)
{
    const bool filtered = m_onlyProblems->isChecked();
    QList<Stats::AutoSelectorMemberView> rows;
    for (const auto &member : view.members) {
        if (filtered && !member.hasProblem()) continue;
        rows << member;
    }
    sortRows(rows, view);
    const auto failback = failbackContext(view);

    // A full reset on every poll would fight the user's scroll position.
    if (m_table->rowCount() != rows.size()) m_table->setRowCount(static_cast<int>(rows.size()));

    const auto setCell = [this](int row, int column, const QString &text, const QString &tip = {}) {
        auto *item = m_table->item(row, column);
        if (item == nullptr) {
            item = new QTableWidgetItem();
            m_table->setItem(row, column, item);
        }
        if (item->text() != text) item->setText(text);
        if (item->toolTip() != tip) item->setToolTip(tip);
    };

    for (int row = 0; row < rows.size(); row++) {
        const auto &member = rows[row];
        setCell(row, ColRank, QString::number(member.rank));
        setCell(row, ColTier, QString::number(member.priority + 1), view.tierLabel(member.priority));
        setCell(row, ColName, member.name.isEmpty() ? member.tag : member.name, member.tag);
        setCell(row, ColState, stateText(member));
        setCell(row, ColLatency, member.averageMs > 0 ? tr("%1 ms").arg(member.averageMs) : QStringLiteral("-"),
                member.minMs > 0 ? tr("Best %1 ms, worst %2 ms").arg(member.minMs).arg(member.maxMs) : QString());
        setCell(row, ColChecks,
                member.samples > 0 ? tr("%1 / %2 ok").arg(member.samples - member.failures).arg(member.samples)
                                   : QStringLiteral("-"));
        setCell(row, ColDials,
                member.dialTotal > 0 ? tr("%1 / %2 ok").arg(member.dialTotal - member.dialFail).arg(member.dialTotal)
                                     : QStringLiteral("-"),
                tr("Real connection attempts made by apps through this profile."));
        setCell(row, ColTraffic,
                member.passiveAnswered > 0 || member.passiveFailed > 0
                    ? tr("%1 ok / %2 failed").arg(member.passiveAnswered).arg(member.passiveFailed)
                    : QString(),
                realTrafficTip(member));
        setCell(row, ColLastOK, agoText(member.lastOKms));
        setCell(row, ColNote, noteText(member, failback));

        auto *nameItem = m_table->item(row, ColName);
        nameItem->setData(Qt::UserRole, member.tag);
        auto font = nameItem->font();
        if (font.bold() != member.selected || font.italic() != member.pinned) {
            font.setBold(member.selected);
            font.setItalic(member.pinned);
            nameItem->setFont(font);
        }
    }
    if (!m_columnsSized && !rows.isEmpty()) {
        m_columnsSized = true;
        auto *header = m_table->horizontalHeader();
        // With the stretch on, the last column reports the table's current width, not its content's.
        header->setStretchLastSection(false);
        m_table->resizeColumnsToContents();
        m_table->setColumnWidth(ColName, std::max(m_table->columnWidth(ColName), 220));
        m_table->setColumnWidth(ColNote, std::max(m_table->columnWidth(ColNote), 260));
        // The first poll can land after the dialog is already up, so re-fit here.
        fitToColumns();
        header->setStretchLastSection(true);
    }
}
