#include <QStyle>
#include <QApplication>
#include <QFile>
#include <QFont>
#include <QPalette>
#include <QColor>
#include <QMap>
#include <QProxyStyle>
#include <QScopedValueRollback>
#include <QStyleFactory>
#include "include/ui/utils/ShellColors.h"
#include <QStyleOptionViewItem>
#include <QTableView>

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QStyleHints>
#endif

#ifdef Q_OS_MACOS
#include <QEvent>
#include <QFormLayout>
#include <QWidget>
#endif

#include <algorithm>
#include <cmath>

#include "include/ui/setting/ThemeManager.hpp"

#include <QGlobalStatic>

Q_GLOBAL_STATIC(ThemeManager, themeManagerInstance)

ThemeManager *themeManager() {
    return themeManagerInstance();
}

extern QString ReadFileText(const QString &path);

namespace {
    // Qt 6.12.1's windows11 style marks every cell of a selected table row and insets all table text to clear the mark;
    // tables keep the 6.12.0 look, without either (#2184).
    class Windows11TableStyle : public QProxyStyle {
    public:
        using QProxyStyle::QProxyStyle;

        QRect subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const override {
            const bool cellPart = element == SE_ItemViewItemText || element == SE_ItemViewItemDecoration || element == SE_ItemViewItemCheckIndicator;
            // The inset keys on the widget argument, while the cell layout itself reads the option's widget.
            if (cellPart && qobject_cast<const QTableView *>(widget)) return QProxyStyle::subElementRect(element, option, nullptr);
            return QProxyStyle::subElementRect(element, option, widget);
        }

        void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget) const override {
            if (element == PE_PanelItemViewRow && option->state & State_Selected && qobject_cast<const QTableView *>(widget)) {
                if (const auto *cell = qstyleoption_cast<const QStyleOptionViewItem *>(option)) {
                    QStyleOptionViewItem unmarked(*cell);
                    unmarked.state &= ~State_Selected;
                    QProxyStyle::drawPrimitive(element, &unmarked, painter, widget);
                    return;
                }
            }
            QProxyStyle::drawPrimitive(element, option, painter, widget);
        }
    };
}

struct ThemeColors {
    QColor window, windowText;
    QColor base, alternateBase;
    QColor text;
    QColor button, buttonText;
    QColor brightText;
    QColor highlight, highlightedText;
    QColor link;            // also the running row's header mark
    QColor tooltipBase, tooltipText;
    QColor placeholder;
    QColor disabledText;
    QColor runningRow;      // between the sheet's row stripes and its selection fill
};

static QPalette buildThemePalette(const ThemeColors &c) {
    QPalette p;

    const auto setAll = [&](QPalette::ColorRole role, const QColor &col) {
        p.setColor(QPalette::Active, role, col);
        p.setColor(QPalette::Inactive, role, col);
        p.setColor(QPalette::Disabled, role, col);
    };

    setAll(QPalette::Window,          c.window);
    setAll(QPalette::WindowText,      c.windowText);
    setAll(QPalette::Base,            c.base);
    setAll(QPalette::AlternateBase,   c.alternateBase);
    setAll(QPalette::Text,            c.text);
    setAll(QPalette::Button,          c.button);
    setAll(QPalette::ButtonText,      c.buttonText);
    setAll(QPalette::BrightText,      c.brightText);
    setAll(QPalette::ToolTipBase,     c.tooltipBase);
    setAll(QPalette::ToolTipText,     c.tooltipText);
    setAll(QPalette::Highlight,       c.highlight);
    setAll(QPalette::HighlightedText, c.highlightedText);
    setAll(QPalette::Link,            c.link);
    setAll(QPalette::LinkVisited,     c.link);
    setAll(QPalette::PlaceholderText, c.placeholder);

    // Frames and bevels the stylesheet doesn't cover fall back to Qt's light defaults otherwise.
    setAll(QPalette::Light,    c.button.lighter(130));
    setAll(QPalette::Midlight, c.button.lighter(115));
    setAll(QPalette::Mid,      c.button.darker(130));
    setAll(QPalette::Dark,     c.button.darker(160));
    setAll(QPalette::Shadow,   c.window.darker(180));

    // Must follow setAll(), which wrote the Disabled group too.
    p.setColor(QPalette::Disabled, QPalette::WindowText,      c.disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text,            c.disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText,      c.disabledText);
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, c.disabledText);
    p.setColor(QPalette::Disabled, QPalette::Link,            c.disabledText);

    return p;
}

// The keys define "custom theme".
static const QMap<QString, ThemeColors> &customThemes() {
    static const QMap<QString, ThemeColors> themes = [] {
        QMap<QString, ThemeColors> m;

        m["flatgray"] = {
            .window = "#FFFFFF", .windowText = "#57595B",
            .base = "#FFFFFF", .alternateBase = "#F6F6F6",
            .text = "#57595B",
            .button = "#F2F2F2", .buttonText = "#57595B",
            .brightText = "#FFFFFF",
            .highlight = "#D6D6D6", .highlightedText = "#2D2F31",
            .link = "#2A6CB0",
            .tooltipBase = "#FFFFFF", .tooltipText = "#57595B",
            .placeholder = "#9AA0A6", .disabledText = "#B0B0B0",
            .runningRow = "#CADAEB",
        };

        m["lightblue"] = {
            .window = "#EAF7FF", .windowText = "#386487",
            .base = "#FFFFFF", .alternateBase = "#DAEFFF",
            .text = "#386487",
            .button = "#DEF0FE", .buttonText = "#386487",
            .brightText = "#FFFFFF",
            .highlight = "#C0DCF2", .highlightedText = "#1B3B57",
            .link = "#1D6FB8",
            .tooltipBase = "#EAF7FF", .tooltipText = "#386487",
            .placeholder = "#7F9DB5", .disabledText = "#A6BCCE",
            .runningRow = "#B7D5ED",
        };

        m["softpink"] = {
            .window = "#FFF0FB", .windowText = "#883983",
            .base = "#FFFFFF", .alternateBase = "#FBDDF5",
            .text = "#883983",
            .button = "#FCE1F6", .buttonText = "#883983",
            .brightText = "#FFFFFF",
            .highlight = "#F1C1E7", .highlightedText = "#5A2456",
            .link = "#B92BA6",
            .tooltipBase = "#FFF0FB", .tooltipText = "#883983",
            .placeholder = "#C08BBA", .disabledText = "#CBA6C6",
            .runningRow = "#EEBFE6",
        };

        m["blacksoft"] = {
            .window = "#444444", .windowText = "#DCDCDC",
            .base = "#444444", .alternateBase = "#525252",
            .text = "#DCDCDC",
            .button = "#484848", .buttonText = "#DCDCDC",
            .brightText = "#FFFFFF",
            .highlight = "#646464", .highlightedText = "#FFFFFF",
            .link = "#5AB0FF",
            .tooltipBase = "#484848", .tooltipText = "#DCDCDC",
            .placeholder = "#9A9A9A", .disabledText = "#808080",
            .runningRow = "#4B647C",
        };

        m["shadowrocket"] = {
            .window = "#0B0B0D", .windowText = "#FAFAFA",
            .base = "#18181B", .alternateBase = "#18181B",
            .text = "#FAFAFA",
            .button = "#222226", .buttonText = "#FAFAFA",
            .brightText = "#F87171",
            .highlight = "#2F2F35", .highlightedText = "#FAFAFA",
            .link = "#0A84FF",
            .tooltipBase = "#18181B", .tooltipText = "#FAFAFA",
            .placeholder = "#A1A1AA", .disabledText = "#5B5B63",
            .runningRow = "#0F2A4A",
        };

        // Mirrors the bundled darkstyle.qss.
        m["qdarkstyle"] = {
            .window = "#19232D", .windowText = "#DFE1E2",
            .base = "#19232D", .alternateBase = "#37414F",
            .text = "#DFE1E2",
            .button = "#455364", .buttonText = "#DFE1E2",
            .brightText = "#FFFFFF",
            .highlight = "#346792", .highlightedText = "#DFE1E2",
            .link = "#6FC0FF",
            .tooltipBase = "#346792", .tooltipText = "#DFE1E2",
            .placeholder = "#9DA9B5", .disabledText = "#788D9C",
            .runningRow = "#2E4A62",
        };

        return m;
    }();
    return themes;
}

static double relLuminance(const QColor &c) {
    const auto channel = [](double v) {
        v /= 255.0;
        return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c.red()) + 0.7152 * channel(c.green()) + 0.0722 * channel(c.blue());
}

static double contrastRatio(const QColor &a, const QColor &b) {
    const double la = relLuminance(a), lb = relLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

static QColor blendToward(const QColor &from, const QColor &to, double keep) {
    return QColor::fromRgbF(from.redF()   * keep + to.redF()   * (1 - keep),
                            from.greenF() * keep + to.greenF() * (1 - keep),
                            from.blueF()  * keep + to.blueF()  * (1 - keep));
}

// Walks HSL lightness away from `surface` until the ratio is met; hue and saturation survive.
static QColor separate(QColor c, const QColor &surface, double target) {
    const int dir = relLuminance(surface) > 0.5 ? -1 : 1;
    for (int i = 0; i < 24 && contrastRatio(c, surface) < target; ++i) {
        int h, s, l, a;
        c.getHsl(&h, &s, &l, &a);
        const int next = qBound(0, l + dir * 10, 255);
        if (next == l) break;
        c.setHsl(h < 0 ? 0 : h, s, next, a); // getHsl reports -1 for achromatic; s is 0 there anyway
    }
    return c;
}

QColor ContrastSeparated(const QColor &color, const QColor &surface, double ratio) {
    return separate(color, surface, ratio);
}

QColor MutedTint(int hue, const QColor &surface) {
    const QColor muted = QColor::fromHslF(static_cast<float>(qMax(0, hue) % 360) / 360.0f, 0.38f, surface.lightnessF() < 0.5f ? 0.68f : 0.42f);
    return separate(muted, surface, 3.0);
}

static QColor paletteAccent(const QPalette &pal) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    return pal.color(QPalette::Active, QPalette::Accent);
#else
    return pal.color(QPalette::Active, QPalette::Highlight);
#endif
}

// Prefers a surface the theme already defines, so the chip looks native to it; falls back to
// stepping the window itself and mixing in a trace of accent.
static QColor selectedFill(const QPalette &pal, const QColor &surface, const QColor &onSurface,
                           const QColor &accent) {
    for (const auto role : {QPalette::AlternateBase, QPalette::Base, QPalette::Button, QPalette::Midlight}) {
        const QColor c = pal.color(QPalette::Active, role);
        if (contrastRatio(c, surface) >= 1.35 && contrastRatio(onSurface, c) >= 4.5) return c;
    }
    return blendToward(accent, separate(surface, surface, 1.5), 0.22);
}

static ThemeTokens resolveTokens(const QPalette &pal) {
    ThemeTokens t;
    t.surface   = pal.color(QPalette::Active, QPalette::Window);
    t.onSurface = pal.color(QPalette::Active, QPalette::WindowText);

    t.accent  = separate(paletteAccent(pal), t.surface, 3.0);
    t.muted   = separate(blendToward(t.onSurface, t.surface, 0.62), t.surface, 4.0);
    t.tag     = separate(QColor(0xFB, 0x72, 0x99), t.surface, 4.0);
    t.danger  = separate(QColor(0xC6, 0x28, 0x28), t.surface, 4.5);
    // 4.5 would darken it to brown on a light surface; 3.0 keeps it reading as yellow.
    t.warning = separate(QColor(0xE0, 0x9B, 0x1A), t.surface, 3.0);
    t.success = separate(QColor(0x2E, 0x7D, 0x32), t.surface, 4.5);
    t.info    = separate(QColor(0x32, 0x99, 0xFF), t.surface, 4.0);
    const std::array<QColor, 5> series{QColor(0x2A, 0x78, 0xD6), QColor(0xEB, 0x68, 0x34), QColor(0x1B, 0xAF, 0x7A),
                                       QColor(0xE0, 0x69, 0x9A), QColor(0x5B, 0x4B, 0xC4)};
    for (size_t i = 0; i < series.size(); ++i) t.chartSeries[i] = separate(series[i], t.surface, 3.0);
    t.chartContext = separate(QColor(0x7D, 0x87, 0x96), t.surface, 3.0);
    t.pinnedRow = t.success;
    t.pinnedRow.setAlphaF(0.14f);
    return t;
}

static QColor over(const QColor &top, const QColor &bottom) {
    return top.alpha() == 255 ? top : blendToward(top, bottom, top.alphaF());
}

static RowTextColors readableOn(const ThemeTokens &t, std::initializer_list<QColor> rows) {
    const auto walk = [rows](QColor c) {
        for (const QColor &row : rows) c = separate(c, row, 4.5);
        return c;
    };
    return {walk(t.success), walk(t.warning), walk(t.danger), walk(t.muted), walk(t.info)};
}

// Each kind of row gets its own set: one set for all of them goes pale wherever one background is light.
// windows11's AlternateBase is a translucent wash over Base, and darkstyle.qss paints item views unstriped.
static void resolveRowText(ThemeTokens &t, const QPalette &pal, bool unstriped) {
    const QColor base = over(pal.color(QPalette::Active, QPalette::Base), t.surface);
    const QColor stripe = unstriped ? base : over(pal.color(QPalette::Active, QPalette::AlternateBase), base);
    t.rowText = readableOn(t, {base, stripe});
    t.pinnedRowText = readableOn(t, {over(t.pinnedRow, base), over(t.pinnedRow, stripe)});
    if (t.runningRow.isValid()) t.runningRowText = readableOn(t, {t.runningRow});
}

// Literal hex only, so no rule here can resolve against the wrong palette or be served stale
// from QStyleSheetStyle's render-rule cache.
static QString overlayStyleSheet(const ThemeTokens &t) {
    const auto hex = [](const QColor &c) { return c.name(QColor::HexRgb); };
    QString sheet = QStringLiteral(
        "*[colorRole=\"muted\"] { color: %1; }\n"
        "*[colorRole=\"tag\"] { color: %2; }\n"
        "*[colorRole=\"danger\"] { color: %3; }\n"
        "*[colorRole=\"success\"] { color: %4; }\n"
        // The tray menu's connected status line, which TrayMenu marks :read-only.
        "QMenu::item:read-only { color: %5; }\n"
        // Colour only: any border rule makes QStyleSheetStyle replace the native frame.
        "QLineEdit[invalid=\"true\"], QLineEdit[invalid=\"true\"]:focus, QLineEdit[invalid=\"true\"]:hover,\n"
        "QPlainTextEdit[invalid=\"true\"], QTextEdit[invalid=\"true\"],\n"
        "QAbstractSpinBox[invalid=\"true\"], QAbstractSpinBox[invalid=\"true\"]:focus, QAbstractSpinBox[invalid=\"true\"]:hover { color: %3; }\n"
        // A menu-style popup paints its items under the combo's rule, as :active and never :editable or :read-only.
        "QComboBox[invalid=\"true\"]:editable, QComboBox[invalid=\"true\"]:editable:focus, QComboBox[invalid=\"true\"]:editable:hover,\n"
        "QComboBox[invalid=\"true\"]:read-only, QComboBox[invalid=\"true\"]:read-only:focus, QComboBox[invalid=\"true\"]:read-only:hover,\n"
        // Qt polishes a non-editable combo's inactive palette without :read-only.
        "QComboBox[invalid=\"true\"]:!editable:!active { color: %3; }\n"
    ).arg(hex(t.muted), hex(t.tag), hex(t.danger), hex(t.success), hex(MutedTint(t.success.hslHue(), t.surface)));
#ifdef Q_OS_MACOS
    // QMacStyle centres non-document tabs and elides them instead of scrolling.
    sheet += QStringLiteral(
        "QTabWidget::tab-bar { alignment: left; }\n"
        "QTabBar { tabbar-prefer-no-arrows: 0; tabbar-elide-mode: %1; }\n"
    ).arg(int(Qt::ElideNone));
#endif
    return sheet;
}

static QColor paneBorder(const ThemeTokens &t) {
    return separate(blendToward(t.onSurface, t.surface, 0.32), t.surface, 1.9);
}


// Sidebar, connect card, settings cards and chips: drawn from the active palette so every theme gets them.
static QString shellStyleSheet(const QPalette &pal) {
    const auto c = ShellColors::from(pal);
    const auto n = [](const QColor &x) { return x.name(); };
    return QStringLiteral(
        "QWidget#centralwidget{background:%8;}"
        "QWidget#contentPane{background:transparent;}"
        "QWidget#headerBar{background:transparent;}"
        "QStackedWidget#pages{background:%10;}"
        "QFrame#sidebar{background:%9;border:none;border-top-left-radius:14px;border-bottom-left-radius:14px;margin:4px 0px 0px 0px;}"
        "QFrame#sidebar QPushButton{background:transparent;border:none;border-radius:6px;padding:7px 10px;text-align:left;color:%4;font-weight:500;}"
        "QFrame#sidebar QPushButton:hover{background:%2;color:%5;}"
        "QFrame#sidebar QPushButton:checked{background:%2;color:%5;}"
        "QFrame#sidebarStatus{background:%6;border:1px solid %3;border-radius:8px;}"
        "QFrame#sidebarStatus QLabel{color:%4;font-size:11px;background:transparent;}"
        "QFrame#sidebarStatus QLabel[statusRole=\"title\"]{color:%5;font-size:12px;font-weight:600;}"
        "QFrame#connectCard,QFrame#settingsCard{background:%1;border:1px solid %3;border-radius:10px;}"
        "QLabel#cardTitle{font-weight:500;color:%5;background:transparent;}"
        "QLabel#cardSubtitle{font-size:11px;color:%4;background:transparent;}"
        "QLabel#cardEmoji{background:transparent;}"
        "QFrame#cardSeparator{background:%3;border:none;}"
        "QLabel#settingsHeading{color:%4;font-size:11px;font-weight:600;padding:6px 4px 0 4px;background:transparent;}"
        "QLabel#pageTitle{font-size:14px;font-weight:600;color:%5;background:transparent;}"
        "QPushButton#backButton{background:transparent;border:none;color:%5;padding:4px 8px;border-radius:6px;}"
        "QPushButton#backButton:hover{background:%2;}"
        "QPushButton#chip{background:%1;border:1px solid %3;border-radius:12px;padding:3px 12px;color:%5;font-size:12px;}"
        "QPushButton#chip:hover{background:%2;}"
        "QScrollArea#homeScroll,QWidget#homeBody,QWidget#settingsPage,QWidget#settingsBody{background:transparent;border:none;}"
        "QLabel#activeBadge{background:%7;color:white;border-radius:9px;padding:2px 10px;font-size:11px;font-weight:600;}"
        "QLabel#appTitle{font-size:15px;font-weight:700;color:%5;background:transparent;}"
        "QToolButton#plusButton{background:transparent;border:none;border-radius:15px;}"
        "QToolButton#plusButton:hover{background:%2;}"
        "QDialog QScrollArea,QDialog QScrollArea > QWidget > QWidget{background:transparent;border:none;}"
        "QListWidget#basicNav{background:transparent;border:none;outline:0;}"
        "QListWidget#basicNav::item{padding:8px 10px;border-radius:8px;color:%4;margin:1px 0;}"
        "QListWidget#basicNav::item:selected{background:%2;color:%5;}"
        "QListWidget#basicNav::item:hover:!selected{background:%1;}"
        "#DialogBasicSettings QGroupBox{background:%1;border:1px solid %3;border-radius:12px;margin-top:24px;padding:14px 12px 10px 12px;}"
        "#DialogBasicSettings QGroupBox::title{subcontrol-origin:margin;subcontrol-position:top left;left:6px;top:-21px;padding:0;color:%4;font-size:11px;font-weight:600;}"
        "#DialogBasicSettings QLineEdit#basicSearch{border-radius:8px;padding:6px 10px;}"
        "QTabWidget#tabWidget::pane{border:none;background:transparent;margin:0;}"
        "#RouteItem QTabBar::tab{background:transparent;border:none;border-radius:14px;padding:6px 18px;color:%4;font-weight:500;margin:2px 3px 6px 0;}"
        "#RouteItem QTabBar::tab:selected{background:%2;color:%5;}"
        "#RouteItem QTabBar::tab:hover:!selected{background:%1;color:%5;}"
        "#RouteItem QLineEdit,#RouteItem QComboBox{background:%1;border:1px solid %3;border-radius:10px;padding:7px 10px;}"
        "#RouteItem QLabel#nameLabel,#RouteItem QLabel#defaultLabel{color:%5;font-weight:500;background:transparent;}"
        "#RouteItem QFrame#settingsCard QLineEdit,#RouteItem QFrame#settingsCard QComboBox{background:%2;border:1px solid %3;border-radius:8px;padding:5px 10px;}"
        "QWidget#quickListCard{background:%1;border:1px solid %3;border-radius:12px;}"
        "QWidget#quickListCard QAbstractScrollArea{background:transparent;border:none;}"
        "QLabel#countChip{background:%2;color:%4;border-radius:9px;padding:1px 9px;font-size:11px;font-weight:600;}"
        "#RouteItem QAbstractScrollArea{background:%1;border:1px solid %3;border-radius:12px;}"
        "#RouteItem QListView,#RouteItem QTreeView{padding:4px;}"
        "#RouteItem QPushButton{border-radius:10px;padding:7px 14px;}"
        "#RouteItem QFrame#remoteBox{background:%1;border:1px solid %3;border-radius:12px;}"
        "QTabWidget#stats_widget::pane{border:none;background:transparent;margin-top:6px;}"
        "QTabWidget#stats_widget > QTabBar::tab{background:transparent;border:none;border-radius:14px;padding:6px 16px;color:%4;font-weight:500;margin-right:2px;}"
        "QTabWidget#stats_widget > QTabBar::tab:selected{background:%2;color:%5;}"
        "QTabWidget#stats_widget > QTabBar::tab:hover:!selected{background:%1;}"
        "QTabBar#logCategoryBar::tab{background:transparent;border:none;border-bottom:2px solid transparent;border-radius:0;padding:6px 12px;color:%4;margin-right:2px;}"
        "QTabBar#logCategoryBar::tab:selected{background:transparent;border-bottom:2px solid %7;color:%5;}"
        "QTabBar#logCategoryBar::tab:hover:!selected{color:%5;}"
        "QTreeView#serverList{background:transparent;border:none;}"
        "QTreeView#serverList::item,QTreeView#serverList::item:hover,QTreeView#serverList::item:selected{background:transparent;border:none;padding:0;}")
        .arg(n(c.surface), n(c.hover), n(c.border), n(c.muted), n(c.text), n(ShellColors::mix(c.window, c.text, c.dark ? 0.03 : 0.02)), n(c.accent), n(ShellColors::mix(c.surface, c.text, 0.05)), n(ShellColors::mix(c.window, c.surface, 0.3)), n(ShellColors::mix(c.window, QColor(Qt::black), 0.6)));
}

// windows11 insets the first tab, never opens the selected one into the pane (zero base overlap) and marks it with a 45% fill.
static QString windows11TabStyleSheet(const QPalette &pal, const ThemeTokens &t) {
    const auto hex = [](const QColor &c) { return c.name(QColor::HexRgb); };
    const QColor border = paneBorder(t);
    const QColor hover = separate(blendToward(t.accent, t.surface, 0.10), t.surface, 1.10);
    QColor selected = selectedFill(pal, t.surface, t.onSurface, t.accent);
    // Readability of onSurface on the chip outranks how far the chip sits from the window.
    for (int i = 0; i < 8 && contrastRatio(t.onSurface, selected) < 4.5; ++i) {
        selected = blendToward(selected, t.surface, 0.6);
    }
    return QStringLiteral(
        "QTabWidget::pane { margin-top: 1px; border: 1px solid %1; border-radius: 4px; background: %7; }\n"
        "#profilesTableView, #masterLogBrowser, #connections { border: none; }\n"
        "QTabBar { background: transparent; qproperty-drawBase: 0; }\n"
        "QTabBar::tab {\n"
        "    background: transparent;\n"
        "    color: %2;\n"
        "    border: 1px solid %1;\n"
        "    border-radius: 4px;\n"
        "    padding: 2px 6px;\n"
        "    margin-right: 1px;\n"
        "}\n"
        "QTabBar::tab:hover:!selected { background: %3; }\n"
        "QTabBar::tab:selected { background: %4; color: %2; border: 1px solid %5; }\n"
        "QTabBar::tab:disabled { color: %6; }\n"
    ).arg(hex(border), hex(t.onSurface), hex(hover), hex(selected), hex(t.accent), hex(t.muted),
          hex(pal.color(QPalette::Active, QPalette::Base)));
}

// QMacStyle cuts its pane border where its own centred tab bar would be (clipTabBarFrame), so the sheet draws the pane.
static QString macPaneStyleSheet(const ThemeTokens &t) {
    return QStringLiteral(
        "QTabWidget::pane { border: 1px solid %1; border-radius: 6px; }\n"
        "#profilesTableView, #masterLogBrowser, #connections { border: none; }\n"
    ).arg(paneBorder(t).name(QColor::HexRgb));
}

#ifdef Q_OS_MACOS
// Rewrites only values equal to QMacStyle's form defaults: centred form, right-aligned labels, fields at size hint.
class UniformFormLayouts : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Polish && watched->isWidgetType()) {
            if (auto *layout = static_cast<QWidget *>(watched)->layout()) {
                normalize(qobject_cast<QFormLayout *>(layout));
                for (auto *form : layout->findChildren<QFormLayout *>()) normalize(form);
            }
        }
        return false;
    }

private:
    static void normalize(QFormLayout *form) {
        if (!form) return;
        if (form->fieldGrowthPolicy() == QFormLayout::FieldsStayAtSizeHint)
            form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        if (form->formAlignment() == (Qt::AlignHCenter | Qt::AlignTop))
            form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
        if (form->labelAlignment() == Qt::AlignRight)
            form->setLabelAlignment(Qt::AlignLeft);
    }
};
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
// The native title bars follow the requested scheme; each request re-reads the whole platform theme, so repeats are skipped.
static void requestColorScheme(Qt::ColorScheme scheme) {
    static auto requested = Qt::ColorScheme::Unknown;
    if (scheme == requested) return;
    requested = scheme;
    qApp->styleHints()->setColorScheme(scheme);
}
#endif

void ThemeManager::ApplyTheme(const QString &theme, bool force) {
    // A scheme request re-enters through MainWindow's colorSchemeChanged handler; the outer call finishes the job.
    if (applying) return;
    const QScopedValueRollback guard(applying, true);

    if (this->system_style_name.isEmpty()) {
        this->system_style_name = qApp->style()->name();
        this->system_palette = qApp->palette();
#ifdef Q_OS_MACOS
        qApp->installEventFilter(new UniformFormLayouts(qApp));
#endif
    }

    if (this->current_theme == theme && !force) {
        return;
    }

    const auto lowerTheme = theme.toLower();
    const auto &themes = customThemes();
    const bool leavingCustom = themes.contains(current_theme.toLower());
    const bool enteringCustom = themes.contains(lowerTheme);
    const ThemeColors colors = themes.value(lowerTheme);

    QString themeSheet;
    bool windows11Tabs = false;
    bool macosPane = false;

    if (enteringCustom) {
        // The whole palette goes on first, or a colour role leaks from Qt or the previous theme.
        qApp->setPalette(buildThemePalette(colors));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        // After the palette: Qt darkens a title bar only while the app palette is dark.
        requestColorScheme(colors.windowText.lightness() > colors.window.lightness() ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
#endif
        themeSheet = lowerTheme == "qdarkstyle" ? ReadFileText(":/qdarkstyle/dark/darkstyle.qss")
                                                : ReadFileText(":/qss/" + lowerTheme + ".css");
    } else {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        // Before restyling: a style takes its palette from the platform theme, which honours the requested scheme.
        requestColorScheme(Qt::ColorScheme::Unknown);
#endif
        if (leavingCustom) {
            // Drop the outgoing sheet before restyling, or its rules paint a frame against the
            // incoming palette. A QStyleFactory style owns its own palette.
            qApp->setStyleSheet("");
            qApp->setPalette(system_palette);
        }
        const QString styleName = lowerTheme == "system" ? system_style_name : theme;
        windows11Tabs = styleName.compare(QStringLiteral("windows11"), Qt::CaseInsensitive) == 0;
        if (QStyle *style = QStyleFactory::create(styleName)) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 1)
            if (windows11Tabs) style = new Windows11TableStyle(style);
#endif
            qApp->setStyle(style);
        }
        macosPane = styleName.compare(QStringLiteral("macos"), Qt::CaseInsensitive) == 0;
    }

    // Inner radius of the pane's one-pixel border; square themes must also clear old masks.
    m_paneCornerRadius = macosPane ? 5 : (windows11Tabs || lowerTheme == "qdarkstyle" ? 3 : 0);

    // After setStyle(), which reinstalls the style's palette. Setting the sheet last is also
    // what clears the render-rule cache; a bare setPalette() does not.
    tokens = resolveTokens(qApp->palette());
    if (enteringCustom) {
        tokens.runningRow = colors.runningRow;
        tokens.onRunningRow = separate(colors.link, colors.runningRow, 4.5);
        tokens.runningMark = colors.link;
        const QColor light = Qt::white, dark(0x1E, 0x1E, 0x1E);
        tokens.onRunningMark = contrastRatio(light, colors.link) >= contrastRatio(dark, colors.link) ? light : dark;
    }
    resolveRowText(tokens, qApp->palette(), lowerTheme == "qdarkstyle");
    QString sheet = themeSheet + overlayStyleSheet(tokens) + shellStyleSheet(qApp->palette());
    if (windows11Tabs) sheet += windows11TabStyleSheet(qApp->palette(), tokens);
    if (macosPane) sheet += macPaneStyleSheet(tokens);
    qApp->setStyleSheet(sheet);

    // Every setStyle() above - setStyleSheet() runs one itself whenever it installs or drops the
    // proxy - refills Qt's per-class platform font table (QMenu/QAbstractItemView/QMessageBox...),
    // which outranks the app font. Re-asserting the font drops the table; the second sheet call is
    // a plain repolish that re-resolves the widgets the table already stamped (#1829).
    qApp->setFont(qApp->font());
    qApp->setStyleSheet(sheet);

    current_theme = theme;
    standardIcons.clear();
    // Loaded with the restyle, so the next dialog's validation marks don't pay for them.
    for (const auto pixmap : {QStyle::SP_MessageBoxCritical, QStyle::SP_MessageBoxWarning}) standardIcon(pixmap);

    emit themeChanged(theme);
}

QIcon ThemeManager::standardIcon(QStyle::StandardPixmap pixmap) {
    auto it = standardIcons.constFind(pixmap);
    if (it == standardIcons.constEnd()) it = standardIcons.insert(pixmap, QApplication::style()->standardIcon(pixmap));
    return *it;
}
