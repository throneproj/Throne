#include "include/ui/setting/route/RouteThenPicker.h"

#include "include/global/Configs.hpp"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/utils/SearchListPopup.h"

#include <QListWidgetItem>
#include <QPointer>
#include <QStyleOptionButton>
#include <QStylePainter>

#include <functional>
#include <utility>

namespace {
    constexpr int thenPickerMaxProfiles = 8;
    constexpr int thenPickerArrowGap = 8;

    class ThenPickerPopup : public SearchListPopup {
    public:
        using Pick = std::function<void(RouteEditor::Then, int)>;

        ThenPickerPopup(QWidget* anchorWidget, const Configs::RouteRule& rule, Pick onPick)
            : SearchListPopup(anchorWidget), pick(std::move(onPick)) {
            current = RouteEditor::ThenOf(rule);
            currentProfile = current == RouteEditor::Then::Profile ? rule.outboundID : -1;
            offerBypass = getOS() == Linux || current == RouteEditor::Then::Bypass;
        }

    protected:
        void fill(const QString& needle) override {
            using RouteEditor::Then;
            const auto matches = [&needle](const QString& text) { return needle.isEmpty() || text.contains(needle, Qt::CaseInsensitive); };

            QList<Then> others;
            // Throne already sniffs and hijacks DNS before the profile's rules, so these are offered only to a rule that has one.
            if (current == Then::HijackDns || current == Then::Sniff) others.append(current);
            others << Then::Resolve << Then::RouteOptions;
            if (offerBypass) others.append(Then::Bypass);
            const QList<QPair<QString, QList<Then>>> sections = {
                {RouteThenPicker::tr("Send through"), {Then::Proxy, Then::Direct, Then::NoWarp}},
                {RouteThenPicker::tr("Stop it"), {Then::Block}},
                {RouteThenPicker::tr("Other actions"), others},
            };
            for (const auto& [title, offers] : sections) {
                bool headed = false;
                for (const Then then : offers) {
                    const QString label = RouteEditor::ThenLabel(then);
                    if (!matches(label)) continue;
                    if (!headed) addSection(title);
                    headed = true;
                    addThen(label, then, -1);
                }
            }

            QList<QPair<QString, int>> profiles;
            int more = 0;
            if (currentProfile >= 0) {
                const QString label = RouteEditor::ProfileLabel(currentProfile);
                if (matches(label)) profiles.append({label, currentProfile});
            }
            for (const auto& [label, id] : RouteEditor::ProfileChoices()) {
                if (id == currentProfile || !matches(label)) continue;
                if (profiles.size() < thenPickerMaxProfiles) profiles.append({label, id});
                else ++more;
            }
            if (!profiles.isEmpty()) {
                addSection(RouteThenPicker::tr("A specific profile"));
                for (const auto& [label, id] : profiles) addThen(label, Then::Profile, id);
            }
            if (more > 0) addNote(RouteThenPicker::tr("%n more profiles: type to find them.", nullptr, more));
        }

        std::function<void()> pickOf(const QListWidgetItem* item) override {
            const auto then = static_cast<RouteEditor::Then>(item->data(optionRole).toInt());
            const int profileId = item->data(optionRole + 1).toInt();
            return [callback = pick, then, profileId] {
                if (callback) callback(then, profileId);
            };
        }

    private:
        void addThen(const QString& label, RouteEditor::Then then, int profileId) {
            auto* item = addOption(label, then == current && (then != RouteEditor::Then::Profile || profileId == currentProfile));
            item->setData(optionRole, static_cast<int>(then));
            item->setData(optionRole + 1, profileId);
        }

        Pick pick;
        RouteEditor::Then current = RouteEditor::Then::Other;
        int currentProfile = -1;
        bool offerBypass = false;
    };
} // namespace

RouteThenPicker::RouteThenPicker(QWidget* parent) : QPushButton(parent) {
    setAutoDefault(false);
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    connect(this, &QPushButton::clicked, this, &RouteThenPicker::openPopup);
    refresh();
}

void RouteThenPicker::setRule(const std::shared_ptr<Configs::RouteRule>& value) {
    rule = value;
    refresh();
}

void RouteThenPicker::refresh() {
    setEnabled(rule != nullptr);
    if (rule == nullptr) {
        setAccessibleName({});
        setToolTip({});
    } else {
        setAccessibleName(RouteEditor::ThenLabel(*rule));
        setToolTip(RouteEditor::ThenOf(*rule) == RouteEditor::Then::Profile ? RouteEditor::ProfileLabel(rule->outboundID) : QString());
    }
    updateGeometry();
    update();
}

QSize RouteThenPicker::contentSize(bool minimum) const {
    QFont pillFont = font();
    pillFont.setWeight(QFont::DemiBold);
    const QFontMetrics pillMetrics(pillFont);
    const QString label = rule != nullptr ? RouteEditor::ThenLabel(*rule) : RouteEditor::ThenLabel(RouteEditor::Then::Proxy);
    QSize pill = RouteEditor::PillSize(pillMetrics, label);
    if (minimum) pill.setWidth(qMin(pill.width(), RouteEditor::PillSize(pillMetrics, QString(10, QLatin1Char('x'))).width()));
    const int arrowWidth = fontMetrics().horizontalAdvance(QChar(0x25BE));
    return {pill.width() + thenPickerArrowGap + arrowWidth, qMax(pill.height(), fontMetrics().height())};
}

QSize RouteThenPicker::sizeHint() const {
    QStyleOptionButton option;
    initStyleOption(&option);
    return style()->sizeFromContents(QStyle::CT_PushButton, &option, contentSize(false), this);
}

QSize RouteThenPicker::minimumSizeHint() const {
    QStyleOptionButton option;
    initStyleOption(&option);
    return style()->sizeFromContents(QStyle::CT_PushButton, &option, contentSize(true), this);
}

void RouteThenPicker::paintEvent(QPaintEvent*) {
    QStylePainter painter(this);
    QStyleOptionButton option;
    initStyleOption(&option);
    option.text.clear();
    option.icon = QIcon();
    painter.drawControl(QStyle::CE_PushButtonBevel, option);
    if (rule == nullptr) return;

    const QRect contents = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
    const QString label = RouteEditor::ThenLabel(*rule);
    QFont pillFont = font();
    pillFont.setWeight(QFont::DemiBold);
    const QSize pill = RouteEditor::PillSize(QFontMetrics(pillFont), label);
    const QString arrow(QChar(0x25BE));
    const int arrowWidth = fontMetrics().horizontalAdvance(arrow);
    const int pillWidth = qMax(0, qMin(pill.width(), contents.width() - thenPickerArrowGap - arrowWidth));
    const QRect pillRect(contents.left(), contents.center().y() - pill.height() / 2, pillWidth, pill.height());
    painter.setFont(pillFont);
    RouteEditor::PaintPill(&painter, pillRect, label, RouteEditor::ToneOf(*rule));
    painter.setFont(font());
    painter.setPen(themeManager()->tokens.muted);
    painter.drawText(QRect(pillRect.right() + 1 + thenPickerArrowGap, contents.top(), arrowWidth, contents.height()), Qt::AlignCenter, arrow);
}

void RouteThenPicker::openPopup() {
    if (rule == nullptr) return;
    auto* popup = new ThenPickerPopup(this, *rule, [guard = QPointer<RouteThenPicker>(this)](RouteEditor::Then then, int profileId) {
        if (guard == nullptr || guard->rule == nullptr) return;
        Configs::RouteRule& target = *guard->rule;
        const RouteEditor::Then was = RouteEditor::ThenOf(target);
        if (then == was && (then != RouteEditor::Then::Profile || profileId == target.outboundID)) return;
        RouteEditor::SetThen(target, then, profileId);
        guard->refresh();
        emit guard->picked();
    });
    popup->popUp();
}
