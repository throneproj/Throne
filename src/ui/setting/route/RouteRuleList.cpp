#include "include/ui/setting/route/RouteRuleList.h"

#include "include/database/ProfilesRepo.h"
#include "include/global/Configs.hpp"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/setting/route/RouteQuickLists.h"

#include <QAbstractListModel>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDrag>
#include <QHash>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTextDocument>

#include <algorithm>
#include <utility>

namespace {
    constexpr int ruleListPad = 10;
    constexpr int ruleListGap = 8;
    constexpr int ruleListVPad = 4;
    constexpr int ruleListDotSize = 7;
    constexpr int ruleListPillGap = 10;
    constexpr char ruleListMime[] = "application/x-throne-route-row";

    QFont ruleListSmallFont(const QFont& base) {
        QFont font = base;
        if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * 0.9);
        else if (font.pixelSize() > 0) font.setPixelSize(qMax(8, qRound(font.pixelSize() * 0.9)));
        return font;
    }

    QFont ruleListBoldSmallFont(const QFont& base) {
        QFont font = ruleListSmallFont(base);
        font.setWeight(QFont::DemiBold);
        return font;
    }

    int ruleListBoxWidth(const QStyle* style, const QWidget* widget) {
        return qMax(style->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, widget), 14) + 4;
    }

    // Wide enough for the highest row number, at least two digits.
    int ruleListNumberWidth(const QFontMetrics& small, int rows) {
        int digits = 2;
        for (int n = rows; n >= 100; n /= 10) ++digits;
        return small.horizontalAdvance(QString(digits, QLatin1Char('8')));
    }

    // Left to right; QStyle::visualRect mirrors them for right-to-left.
    struct RuleListColumns {
        QRect box;
        QRect number;
        QRect text;
        int right = 0;
    };

    RuleListColumns ruleListColumns(const QRect& rect, int boxWidth, int numberWidth) {
        RuleListColumns columns;
        int x = rect.left() + ruleListPad;
        columns.box = QRect(x, rect.top(), boxWidth, rect.height());
        x += boxWidth + ruleListGap - 2;
        columns.number = QRect(x, rect.top(), numberWidth, rect.height());
        x += numberWidth + ruleListGap;
        columns.right = rect.right() - ruleListPad;
        columns.text = QRect(x, rect.top(), qMax(0, columns.right - x + 1), rect.height());
        return columns;
    }

    void ruleListPaintLink(QPainter* painter, const QPointF& center, const QColor& color) {
        painter->save();
        painter->translate(center);
        painter->rotate(-45);
        painter->setPen(QPen(color, 1.4));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(QRectF(-6.5, -2.4, 7.5, 4.8), 2.4, 2.4);
        painter->drawRoundedRect(QRectF(-1.0, -2.4, 7.5, 4.8), 2.4, 2.4);
        painter->restore();
    }

    void ruleListPaintCheck(QPainter* painter, const QRect& column, int indicator, bool checked, bool enabled) {
        const auto& tokens = themeManager()->tokens;
        const auto* look = themeManager()->look();
        const int side = qBound(12, qRound(indicator * 0.75), 13);
        const QRectF box(column.left() + (column.width() - side) / 2, column.top() + (column.height() - side) / 2, side, side);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        if (!enabled) painter->setOpacity(painter->opacity() * 0.4);
        if (checked) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(look != nullptr ? look->fill : tokens.accent);
            painter->drawRoundedRect(box, 3, 3);
            const auto at = [&box](qreal x, qreal y) { return QPointF(box.left() + x * box.width(), box.top() + y * box.height()); };
            const QPointF mark[] = {at(0.26, 0.52), at(0.43, 0.69), at(0.75, 0.33)};
            const QColor tick = look != nullptr ? look->onFill : ContrastSeparated(tokens.surface, tokens.accent, 4.5);
            painter->setPen(QPen(tick, side / 8.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(Qt::NoBrush);
            painter->drawPolyline(mark, 3);
        } else {
            painter->setPen(QPen(RouteEditor::Mix(tokens.onSurface, tokens.surface, 0.5), 1));
            painter->setBrush(Qt::NoBrush);
            painter->drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        }
        painter->restore();
    }

    // QuickLists' strings, so their translations carry over.
    QString ruleListEntryCount(qsizetype count) {
        return count == 1 ? QCoreApplication::translate("QuickLists", "1 entry") : QCoreApplication::translate("QuickLists", "%1 entries").arg(count);
    }

    QString ruleListEndpointSummary(const Configs::RouteProfile& profile, int endpointId) {
        if (const int owner = RouteEditor::InnerHopOwner(profile, endpointId); owner >= 0)
            return RouteRuleList::tr("Inner hop of %1, from the Endpoints tab").arg(RouteEditor::ProfileName(owner));
        const auto ent = Configs::dataManager->profilesRepo->GetProfile(endpointId);
        if (ent == nullptr || ent->outbound == nullptr) return RouteRuleList::tr("From the Endpoints tab");
        return RouteRuleList::tr("%1 endpoint, from the Endpoints tab").arg(ent->outbound->DisplayType());
    }

    QString ruleListPointerKey(const void* pointer) {
        return QString::number(static_cast<qulonglong>(reinterpret_cast<quintptr>(pointer)), 16);
    }
} // namespace

struct RouteRuleListLook {
    // The row's rules when the look was computed; rebuild() matches looks to the new rows by it.
    QString key;
    QString title;
    QString titleSuffix;
    QString summary;
    QString pill;
    QString issue;
    // What the filter searches: title, summary and every value.
    QString haystack;
    RouteEditor::Tone tone = RouteEditor::Tone::Neutral;
    bool error = false;
    bool dimmed = false;
    bool endpoint = false;
    bool checkable = false;
    bool checked = false;
    bool everythingElse = false;
    bool mutedTitle = false;
    bool italicTitle = false;
};

// One entry per row plus "Everything else"; each row's look is computed when the row changes, never while painting.
class RouteRuleListModel : public QAbstractListModel {
public:
    RouteRuleListModel(std::shared_ptr<Configs::RouteProfile> routeProfile, QObject* parent)
        : QAbstractListModel(parent), profile(std::move(routeProfile)) {
        finalLook.everythingElse = true;
        finalLook.title = RouteRuleList::tr("Everything else");
        finalLook.summary = RouteRuleList::tr("The default route. Always last, set above the list.");
        setFinalRoute(profile->defaultOutboundID);
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : static_cast<int>(rowList.size()) + 1;
    }

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() || index.row() > rowList.size()) return {};
        const RouteRuleListLook& look = lookOf(index.row());
        switch (role) {
            case Qt::DisplayRole:
            case Qt::AccessibleTextRole: return look.title + look.titleSuffix;
            case Qt::AccessibleDescriptionRole: return look.summary + QStringLiteral(" · ") + look.pill;
            case Qt::ToolTipRole: {
                const QString tip = look.issue.isEmpty() ? look.summary : look.issue;
                return tip.isEmpty() ? QVariant() : QVariant(Qt::convertFromPlainText(tip));
            }
            case Qt::CheckStateRole:
                return look.checkable ? QVariant(look.checked ? Qt::Checked : Qt::Unchecked) : QVariant();
            default: return {};
        }
    }

    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override {
        if (!index.isValid()) return Qt::NoItemFlags;
        if (index.row() >= rowList.size()) return Qt::ItemIsEnabled;
        return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    }

    [[nodiscard]] const QList<RouteEditor::Row>& rows() const { return rowList; }

    [[nodiscard]] const RouteRuleListLook& lookOf(int row) const {
        return row >= 0 && row < looks.size() ? looks.at(row) : finalLook;
    }

    [[nodiscard]] bool matches(int row, const QString& text) const {
        return row < 0 || row >= looks.size() || looks.at(row).haystack.contains(text, Qt::CaseInsensitive);
    }

    void rebuild(bool recompute) {
        // Keys from the stored looks: callers change profile->Rules before calling, so keyOf(old row) would name the new rules.
        QHash<QString, RouteRuleListLook> previous;
        if (!recompute) {
            for (const auto& look : std::as_const(looks)) {
                if (!look.key.isEmpty()) previous.insert(look.key, look);
            }
        }
        beginResetModel();
        rowList = RouteEditor::BuildRows(*profile);
        looks.clear();
        looks.reserve(rowList.size());
        for (const auto& row : rowList) {
            const auto it = previous.constFind(keyOf(row));
            looks.append(it != previous.cend() ? it.value() : computeLook(row));
        }
        endResetModel();
    }

    void refreshRow(int row) {
        if (row < 0 || row >= rowList.size()) return;
        looks[row] = computeLook(rowList.at(row));
        emit dataChanged(index(row), index(row));
    }

    void setFinalRoute(int outboundID) {
        const RouteEditor::Then then = RouteEditor::ThenOfOutbound(outboundID);
        finalLook.pill = RouteEditor::ThenLabel(then);
        finalLook.tone = RouteEditor::ToneOf(then);
        const int last = static_cast<int>(rowList.size());
        emit dataChanged(index(last), index(last));
    }

private:
    [[nodiscard]] QString keyOf(const RouteEditor::Row& row) const {
        const auto& rules = profile->Rules;
        if (row.first < 0 || row.count < 1 || row.first + row.count > rules.size()) return {};
        return QStringLiteral("%1:%2:%3:%4")
            .arg(static_cast<int>(row.kind))
            .arg(ruleListPointerKey(rules.at(row.first).get()), ruleListPointerKey(rules.at(row.first + row.count - 1).get()))
            .arg(row.count);
    }

    [[nodiscard]] RouteRuleListLook computeLook(const RouteEditor::Row& row) const {
        RouteRuleListLook look;
        const auto& rules = profile->Rules;
        if (row.first < 0 || row.count < 1 || row.first + row.count > rules.size()) return look;
        look.key = keyOf(row);
        QStringList hay;
        switch (row.kind) {
            case RouteEditor::RowKind::QuickList: {
                const auto entries = QuickLists::Entries(*profile, row.first, row.count);
                bool anyOn = false;
                for (int i = row.first; i < row.first + row.count; ++i) anyOn = anyOn || !rules.at(i)->disabled;
                const RouteEditor::Then then = RouteEditor::ThenOfList(row.list);
                look.title = RouteRuleList::tr("Quick list");
                look.titleSuffix = QStringLiteral(" · ") + (entries.isEmpty() ? RouteRuleList::tr("empty") : ruleListEntryCount(entries.size()));
                look.mutedTitle = true;
                look.italicTitle = true;
                look.summary = QuickLists::Summary(entries);
                if (!anyOn) look.summary = RouteRuleList::tr("Off · %1").arg(look.summary);
                look.pill = RouteEditor::ThenLabel(then);
                look.tone = RouteEditor::ToneOf(then);
                look.dimmed = entries.isEmpty() || !anyOn;
                look.checkable = true;
                look.checked = anyOn;
                hay << look.pill;
                for (const auto& entry : entries) {
                    hay << entry.value;
                    if (!look.error && !entry.issue.message.isEmpty() && entry.issue.severity == Validation::Severity::Error) {
                        look.error = true;
                        look.issue = RouteRuleList::tr("Entry \"%1\": %2").arg(entry.value, entry.issue.message);
                    }
                }
                break;
            }
            case RouteEditor::RowKind::Endpoint: {
                const auto& rule = rules.at(row.first);
                look.title = RouteRuleList::tr("Endpoint");
                look.mutedTitle = true;
                look.italicTitle = true;
                look.endpoint = true;
                look.summary = ruleListEndpointSummary(*profile, rule->outboundID);
                look.pill = RouteEditor::ThenLabel(*rule);
                look.tone = RouteEditor::ToneOf(*rule);
                hay << look.pill;
                break;
            }
            case RouteEditor::RowKind::Rule: {
                const auto& rule = rules.at(row.first);
                const QString summary = RouteEditor::RuleSummary(*rule);
                const bool named = !rule->name.trimmed().isEmpty();
                look.title = named ? rule->name : summary;
                look.mutedTitle = !named;
                look.summary = rule->disabled ? RouteRuleList::tr("Off · %1").arg(summary) : summary;
                look.pill = RouteEditor::ThenLabel(*rule);
                look.tone = RouteEditor::ToneOf(*rule);
                look.dimmed = rule->disabled;
                look.checkable = true;
                look.checked = !rule->disabled;
                for (const auto& issue : RouteEditor::RuleProblems(*rule)) {
                    if (issue.severity != Validation::Severity::Error) continue;
                    look.error = true;
                    look.issue = issue.message;
                    break;
                }
                for (const QString& attr : RouteEditor::SetConditions(*rule)) hay << rule->get_current_value_string(attr);
                hay << look.pill;
                break;
            }
        }
        hay << look.title << look.summary;
        look.haystack = hay.join(QLatin1Char('\n'));
        return look;
    }

    std::shared_ptr<Configs::RouteProfile> profile;
    QList<RouteEditor::Row> rowList;
    QList<RouteRuleListLook> looks;
    RouteRuleListLook finalLook;
};

namespace {
    class RuleListDelegate : public QStyledItemDelegate {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;

        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            const auto* model = static_cast<const RouteRuleListModel*>(index.model());
            const RouteRuleListLook& look = model->lookOf(index.row());
            const auto& tokens = themeManager()->tokens;
            const QWidget* widget = option.widget;
            const QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
            const auto visual = [&option](const QRect& rect) { return QStyle::visualRect(option.direction, option.rect, rect); };
            const Qt::Alignment leftAlign = QStyle::visualAlignment(option.direction, Qt::AlignLeft | Qt::AlignVCenter);

            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            QColor background;
            if (look.everythingElse) background = RouteEditor::Mix(tokens.onSurface, tokens.surface, 0.045);
            else if (option.state & QStyle::State_Selected) background = RouteEditor::SelectionTint((option.state & QStyle::State_HasFocus) ? 0.2 : 0.14);
            else if (option.state & QStyle::State_MouseOver) background = RouteEditor::Mix(tokens.onSurface, tokens.surface, 0.035);
            if (background.isValid()) painter->fillRect(option.rect, background);
            painter->setPen(QPen(RouteEditor::Mix(tokens.onSurface, tokens.surface, 0.1), 1));
            painter->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());
            // Ctrl+arrows move the current row without selecting it.
            if ((option.state & QStyle::State_HasFocus) && !(option.state & QStyle::State_Selected)) {
                painter->setPen(QPen(tokens.accent, 1));
                painter->drawRect(QRectF(option.rect).adjusted(0.5, 0.5, -0.5, -1.5));
            }

            const QRect content = option.rect.adjusted(0, 0, 0, -1);
            const QFont smallFont = ruleListSmallFont(option.font);
            const QFontMetrics small(smallFont);
            const RuleListColumns columns = ruleListColumns(content, ruleListBoxWidth(style, widget), ruleListNumberWidth(small, model->rowCount() - 1));
            const QColor faint = RouteEditor::Mix(tokens.muted, tokens.surface, 0.75);

            if (!look.everythingElse) {
                if (look.checkable) {
                    ruleListPaintCheck(painter, visual(columns.box), style->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, widget), look.checked,
                                       option.state.testFlag(QStyle::State_Enabled));
                } else if (look.endpoint) {
                    ruleListPaintLink(painter, QRectF(visual(columns.box)).center(), tokens.muted);
                }
                painter->setFont(smallFont);
                painter->setPen(faint);
                painter->drawText(visual(columns.number), QStyle::visualAlignment(option.direction, Qt::AlignRight | Qt::AlignVCenter),
                                  QString::number(index.row() + 1));
            }

            if (look.dimmed) painter->setOpacity(0.5);
            const QFont pillFont = ruleListBoldSmallFont(option.font);
            const QFontMetrics pillMetrics(pillFont);
            QSize pill = RouteEditor::PillSize(pillMetrics, look.pill);
            pill.setWidth(qMin(pill.width(), qMax(RouteEditor::PillSize(pillMetrics, QString(12, QLatin1Char('x'))).width(), columns.text.width() / 2)));
            const QRect pillRect(columns.right - pill.width() + 1, content.top() + (content.height() - pill.height()) / 2, pill.width(), pill.height());
            painter->setFont(pillFont);
            RouteEditor::PaintPill(painter, visual(pillRect), look.pill, look.tone);

            int x = columns.text.left();
            if (look.error) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(tokens.danger);
                painter->drawEllipse(visual(QRect(x, content.top() + (content.height() - ruleListDotSize) / 2, ruleListDotSize, ruleListDotSize)));
                x += ruleListDotSize + 6;
            }
            QFont titleFont = option.font;
            titleFont.setItalic(look.italicTitle);
            if (look.everythingElse) titleFont.setWeight(QFont::DemiBold);
            const QFontMetrics titleMetrics(titleFont);
            const int space = qMax(0, pillRect.left() - ruleListPillGap - x);
            const QString title = titleMetrics.elidedText(look.title, Qt::ElideRight, space);
            painter->setFont(titleFont);
            painter->setPen(look.mutedTitle ? tokens.muted : tokens.onSurface);
            painter->drawText(visual(QRect(x, content.top(), space, content.height())), leftAlign, title);
            const int titleWidth = RouteEditor::TextWidth(titleMetrics, title);
            if (!look.titleSuffix.isEmpty() && title == look.title && titleWidth < space) {
                const QRect suffix(x + titleWidth, content.top(), space - titleWidth, content.height());
                painter->setFont(option.font);
                painter->setPen(faint);
                painter->drawText(visual(suffix), leftAlign, QFontMetrics(option.font).elidedText(look.titleSuffix, Qt::ElideRight, suffix.width()));
            }
            painter->restore();
        }

        [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const override {
            const int pill = RouteEditor::PillSize(QFontMetrics(ruleListBoldSmallFont(option.font)), QString()).height();
            // No width: the list makes every row as wide as its viewport.
            return {0, qMax(QFontMetrics(option.font).height(), pill) + 2 * ruleListVPad + 1};
        }

        bool editorEvent(QEvent*, QAbstractItemModel*, const QStyleOptionViewItem&, const QModelIndex&) override {
            return false;
        }
    };
} // namespace

RouteRuleList::RouteRuleList(std::shared_ptr<Configs::RouteProfile> profile, QWidget* parent)
    : QListView(parent), rowModel(new RouteRuleListModel(std::move(profile), this)) {
    setModel(rowModel);
    setItemDelegate(new RuleListDelegate(this));
    setUniformItemSizes(true);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setDropIndicatorShown(false);
    setAutoScroll(true);
    setAccessibleName(tr("Rules"));
    rowModel->rebuild(true);
    connect(themeManager(), &ThemeManager::themeChanged, this, [this] { viewport()->update(); });
}

RouteRuleList::~RouteRuleList() = default;

void RouteRuleList::rebuild(bool recompute) {
    rowModel->rebuild(recompute);
    for (int row = 0; row < rows().size(); ++row) applyFilter(row);
}

const QList<RouteEditor::Row>& RouteRuleList::rows() const {
    return rowModel->rows();
}

void RouteRuleList::refreshRow(int row) {
    rowModel->refreshRow(row);
    if (!selectedRows().contains(row)) applyFilter(row);
}

void RouteRuleList::setDefaultOutbound(int outboundID) {
    rowModel->setFinalRoute(outboundID);
}

void RouteRuleList::setFilter(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed == filter) return;
    const auto before = selectedRows().size();
    filter = trimmed;
    for (int row = 0; row < rows().size(); ++row) applyFilter(row);
    if (const QList<int> shown = selectedRows(); shown.size() != before) setSelectedRows(shown);
}

bool RouteRuleList::isRowShown(int row) const {
    return row >= 0 && row < rows().size() && !isRowHidden(row);
}

void RouteRuleList::applyFilter(int row) {
    if (row < 0 || row >= rows().size()) return;
    setRowHidden(row, !filter.isEmpty() && !rowModel->matches(row, filter));
}

QList<int> RouteRuleList::selectedRows() const {
    QList<int> selected;
    // Leaves hidden rows out, unlike the selection model's.
    const QModelIndexList indexes = selectedIndexes();
    for (const QModelIndex& index : indexes) selected.append(index.row());
    std::sort(selected.begin(), selected.end());
    return selected;
}

int RouteRuleList::selectedRow() const {
    const QList<int> selected = selectedRows();
    return selected.size() == 1 ? selected.first() : -1;
}

void RouteRuleList::setSelectedRows(const QList<int>& picked) {
    if (picked.isEmpty()) {
        selectionModel()->clear();
        return;
    }
    QItemSelection selection;
    for (const int row : picked) {
        if (isRowHidden(row)) setRowHidden(row, false);
        selection.select(rowModel->index(row), rowModel->index(row));
    }
    selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
    // Select, not NoUpdate: the next Shift+arrow then adds to these rows instead of replacing them.
    selectionModel()->setCurrentIndex(rowModel->index(picked.last()), QItemSelectionModel::Select);
    scrollTo(rowModel->index(picked.last()));
    scrollTo(rowModel->index(picked.first()));
}

void RouteRuleList::selectionChanged(const QItemSelection& selected, const QItemSelection& deselected) {
    QListView::selectionChanged(selected, deselected);
    const QList<int> shown = selectedRows();
    if (shown.size() == selectionModel()->selectedIndexes().size()) {
        emit selectedRowsChanged();
        return;
    }
    // Ctrl+A and typing a name reach hidden rows too; selecting the shown ones comes back here.
    QItemSelection selection;
    for (const int row : shown) selection.select(rowModel->index(row), rowModel->index(row));
    selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
}

QModelIndex RouteRuleList::moveCursor(CursorAction cursorAction, Qt::KeyboardModifiers modifiers) {
    const QModelIndex next = QListView::moveCursor(cursorAction, modifiers);
    if (!next.isValid() || isRowShown(next.row())) return next;
    // Home goes to the first row even when it is hidden, End to "Everything else".
    const int count = static_cast<int>(rows().size());
    const int step = next.row() < count ? 1 : -1;
    for (int row = step > 0 ? 0 : count - 1; row >= 0 && row < count; row += step) {
        if (isRowShown(row)) return rowModel->index(row);
    }
    return currentIndex();
}

void RouteRuleList::focusInEvent(QFocusEvent* event) {
    QListView::focusInEvent(event);
    // The base class makes a row current without selecting it.
    if (event->reason() == Qt::MouseFocusReason || event->reason() == Qt::ActiveWindowFocusReason) return;
    if (const int row = currentIndex().row(); selectedRows().isEmpty() && isRowShown(row)) setSelectedRows({row});
}

void RouteRuleList::keyPressEvent(QKeyEvent* event) {
    const QList<int> selected = selectedRows();
    const int key = event->key();
    if (key == Qt::Key_Delete && event->modifiers() == Qt::NoModifier) {
        // One deletion per press: holding the key must not empty the list.
        if (!selected.isEmpty() && !event->isAutoRepeat()) QMetaObject::invokeMethod(this, [this] { emit deleteRequested(); }, Qt::QueuedConnection);
        event->accept();
        return;
    }
    if (key == Qt::Key_Space && event->modifiers() == Qt::NoModifier && !selected.isEmpty()) {
        QMetaObject::invokeMethod(this, [this, selected] { emit toggleRequested(selected); }, Qt::QueuedConnection);
        event->accept();
        return;
    }
    // macOS counts the arrows as keypad keys.
    if ((key == Qt::Key_Up || key == Qt::Key_Down) && (event->modifiers() & ~Qt::KeypadModifier) == Qt::AltModifier) {
        if (!selected.isEmpty() && filter.isEmpty()) requestMove(key == Qt::Key_Up ? qMax(0, selected.first() - 1) : selected.last() + 2);
        event->accept();
        return;
    }
    QListView::keyPressEvent(event);
}

bool RouteRuleList::onCheckBox(int row, const QPoint& pos) const {
    if (!rowModel->lookOf(row).checkable) return false;
    const QRect rect = visualRect(rowModel->index(row));
    const QFontMetrics small(ruleListSmallFont(font()));
    const RuleListColumns columns = ruleListColumns(rect, ruleListBoxWidth(style(), this), ruleListNumberWidth(small, rowModel->rowCount() - 1));
    return QStyle::visualRect(layoutDirection(), rect, columns.box).contains(pos);
}

void RouteRuleList::mousePressEvent(QMouseEvent* event) {
    pressRow = -1;
    ownPress = true;
    const QPoint pos = event->position().toPoint();
    const QModelIndex index = indexAt(pos);
    // "Everything else" and the empty space below it neither select nor clear the selection.
    if (!index.isValid() || index.row() >= rows().size()) {
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    const int row = index.row();
    if (event->button() == Qt::LeftButton && onCheckBox(row, pos)) {
        setFocus(Qt::MouseFocusReason);
        QMetaObject::invokeMethod(this, [this, row] { emit toggleRequested({row}); }, Qt::QueuedConnection);
        event->accept();
        return;
    }
    ownPress = false;
    QListView::mousePressEvent(event);
    // Ctrl+click can have just deselected the row.
    if (event->button() == Qt::LeftButton && selectedRows().contains(row)) {
        pressRow = row;
        pressPos = pos;
    }
}

void RouteRuleList::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() & Qt::LeftButton) {
        // Below the drag distance the press stays a click, so the selection does not follow the mouse.
        if (pressRow >= 0 && filter.isEmpty() && (event->position().toPoint() - pressPos).manhattanLength() >= QApplication::startDragDistance()) {
            const int row = pressRow;
            pressRow = -1;
            startRowDrag(row);
        }
        event->accept();
        return;
    }
    QListView::mouseMoveEvent(event);
}

void RouteRuleList::mouseReleaseEvent(QMouseEvent* event) {
    pressRow = -1;
    if (ownPress) event->accept();
    else QListView::mouseReleaseEvent(event);
}

void RouteRuleList::contextMenuEvent(QContextMenuEvent* event) {
    const QList<int> selected = selectedRows();
    int row = -1;
    QPoint global = event->globalPos();
    if (event->reason() == QContextMenuEvent::Keyboard) {
        row = selected.contains(currentIndex().row()) ? currentIndex().row() : selected.value(0, -1);
        if (row >= 0) global = viewport()->mapToGlobal(visualRect(rowModel->index(row)).center());
    } else {
        const QModelIndex index = indexAt(event->pos());
        if (index.isValid() && index.row() < rows().size()) row = index.row();
    }
    if (row < 0) {
        QMetaObject::invokeMethod(this, [this, global] { emit emptyMenuRequested(global); }, Qt::QueuedConnection);
        event->accept();
        return;
    }
    if (!selected.contains(row)) setSelectedRows({row});
    QMetaObject::invokeMethod(this, [this, global] { emit menuRequested(global); }, Qt::QueuedConnection);
    event->accept();
}

QPixmap RouteRuleList::rowPixmap(int row) const {
    const QModelIndex index = rowModel->index(row);
    const QSize size = visualRect(index).size();
    const QFont badgeFont = ruleListBoldSmallFont(font());
    const QString count = QString::number(selectedRows().size());
    const QRect badge(QPoint(size.width() + ruleListGap, 0), RouteEditor::PillSize(QFontMetrics(badgeFont), count));
    const bool several = selectedRow() < 0;
    const qreal ratio = devicePixelRatioF();
    QPixmap pixmap((several ? size + QSize(ruleListGap + badge.width(), 0) : size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.rect = QRect(QPoint(0, 0), size);
    option.state |= QStyle::State_Selected;
    option.state &= ~QStyle::State_MouseOver;
    painter.setOpacity(0.9);
    painter.fillRect(option.rect, themeManager()->tokens.surface);
    itemDelegate()->paint(&painter, option, index);
    if (several) {
        painter.setFont(badgeFont);
        RouteEditor::PaintPill(&painter, badge.translated(0, (size.height() - badge.height()) / 2), count, RouteEditor::Tone::Neutral);
    }
    return pixmap;
}

void RouteRuleList::startRowDrag(int row) {
    auto* mime = new QMimeData;
    mime->setData(QString::fromLatin1(ruleListMime), QByteArray::number(row));
    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->setPixmap(rowPixmap(row));
    drag->setHotSpot(pressPos - visualRect(rowModel->index(row)).topLeft());
    dragRow = row;
    droppedAt = -1;
    drag->exec(Qt::MoveAction, Qt::MoveAction);
    dragRow = -1;
    dropGap = -1;
    stopAutoScroll();
    setState(NoState);
    viewport()->update();
    if (droppedAt >= 0) requestMove(droppedAt);
    droppedAt = -1;
}

// 0..rows: the gap above that row; rows is the gap above "Everything else", the lowest one.
int RouteRuleList::dropGapAt(const QPoint& pos) const {
    const int count = static_cast<int>(rows().size());
    if (count == 0) return 0;
    const QModelIndex index = indexAt(pos);
    if (!index.isValid()) return pos.y() < visualRect(rowModel->index(0)).top() ? 0 : count;
    if (index.row() >= count) return count;
    const QRect rect = visualRect(index);
    return pos.y() < rect.center().y() ? index.row() : index.row() + 1;
}

int RouteRuleList::dropIndicatorY(int gap) const {
    const int count = static_cast<int>(rows().size());
    if (count == 0) return 0;
    if (gap < count) return visualRect(rowModel->index(gap)).top();
    return visualRect(rowModel->index(count - 1)).bottom() + 1;
}

void RouteRuleList::dragEnterEvent(QDragEnterEvent* event) {
    if (event->source() != this || dragRow < 0 || !event->mimeData()->hasFormat(QString::fromLatin1(ruleListMime))) {
        event->ignore();
        return;
    }
    setState(DraggingState);
    event->setDropAction(Qt::MoveAction);
    event->accept();
}

void RouteRuleList::dragMoveEvent(QDragMoveEvent* event) {
    if (event->source() != this || dragRow < 0) {
        event->ignore();
        return;
    }
    // The base class finds no drop target in this model; it only scrolls near the edges.
    QListView::dragMoveEvent(event);
    const int gap = dropGapAt(event->position().toPoint());
    if (gap != dropGap) {
        dropGap = gap;
        viewport()->update();
    }
    event->setDropAction(Qt::MoveAction);
    event->accept();
}

void RouteRuleList::dragLeaveEvent(QDragLeaveEvent* event) {
    QListView::dragLeaveEvent(event);
    dropGap = -1;
    viewport()->update();
}

void RouteRuleList::dropEvent(QDropEvent* event) {
    stopAutoScroll();
    setState(NoState);
    const int gap = dropGapAt(event->position().toPoint());
    dropGap = -1;
    viewport()->update();
    if (event->source() != this || dragRow < 0) {
        event->ignore();
        return;
    }
    // Not the base class: it would hand the drop to the model, and a move there deletes the source row.
    droppedAt = gap;
    event->setDropAction(Qt::MoveAction);
    event->accept();
}

void RouteRuleList::paintEvent(QPaintEvent* event) {
    QListView::paintEvent(event);
    if (dropGap < 0 || rows().isEmpty()) return;
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(themeManager()->tokens.accent, 2, Qt::SolidLine, Qt::RoundCap));
    const qreal y = dropIndicatorY(dropGap);
    painter.drawLine(QPointF(ruleListPad / 2.0, y), QPointF(viewport()->width() - ruleListPad / 2.0, y));
}

void RouteRuleList::changeEvent(QEvent* event) {
    QListView::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) scheduleDelayedItemsLayout();
}

void RouteRuleList::requestMove(int gap) {
    QMetaObject::invokeMethod(this, [this, gap] { emit moveRequested(gap); }, Qt::QueuedConnection);
}
