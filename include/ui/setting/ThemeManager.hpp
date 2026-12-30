#pragma once

#include "include/ui/setting/ThroneLook.hpp"

#include <QObject>
#include <QPalette>
#include <QColor>
#include <QHash>
#include <QIcon>
#include <QStyle>

#include <array>
#include <optional>

class QStyleOptionViewItem;

// Semantic text colours for one kind of profile row, each 4.5:1 against that row's background.
struct RowTextColors {
    QColor success;
    QColor warning;
    QColor danger;
    QColor muted;
    QColor info;
};

// UI colours resolved from the installed palette, then contrast-repaired against `surface`.
// Use these rather than palette(...) in a QSS: stylesheet palette() resolves against
// QGuiApplication::palette() regardless of the widget, and only ever the Active group.
struct ThemeTokens {
    QColor surface;
    QColor onSurface;
    QColor accent;
    QColor muted;
    QColor tag;
    QColor danger;
    QColor warning;
    QColor success;
    QColor info;
    std::array<QColor, 5> chartSeries;
    QColor chartContext;
    QColor pinnedRow; // translucent, painted over the row stripe
    RowTextColors rowText;
    RowTextColors pinnedRowText;
    // Custom themes only; invalid under a Qt style, which keeps the Link-coloured running row.
    QColor runningRow;
    QColor onRunningRow;
    QColor runningMark;
    QColor onRunningMark;
    RowTextColors runningRowText;
};

class ThemeManager : public QObject {
    Q_OBJECT
public:
    QString system_style_name = "";
    QPalette system_palette;     // snapshot of the OS palette, taken on first apply
    QString current_theme = "0"; // int: 0:system 1+:builtin string: QStyleFactory
    ThemeTokens tokens;          // rebuilt by every ApplyTheme(), before themeChanged fires

    void ApplyTheme(const QString &theme, bool force = false);
    // The Throne theme's colours, for widgets that paint themselves; null under every other theme.
    const ThroneLook *look() const { return m_look ? &*m_look : nullptr; }
    int paneCornerRadius() const { return m_paneCornerRadius; }
    // Selected table cells wear SoftSelectionFill under the usual Text colour, not Highlight under HighlightedText.
    bool softTableSelection() const { return m_softTableSelection; }

    // QStyle::standardIcon loads from the system on every call: about 9 ms for a message box icon on Windows.
    QIcon standardIcon(QStyle::StandardPixmap pixmap);
signals:
    void themeChanged(QString themeName);

private:
    std::optional<ThroneLook> m_look;
    int m_paneCornerRadius = 0;
    bool m_softTableSelection = false;
    QHash<int, QIcon> standardIcons; // the current style's; ApplyTheme() reloads the message box icons
    bool applying = false;
};

ThemeManager *themeManager();

// Walks color's HSL lightness away from surface until their contrast ratio reaches ratio; hue and saturation stay.
QColor ContrastSeparated(const QColor &color, const QColor &surface, double ratio);

// The calm colour the toolbar icons wear: hue at low saturation, kept 3:1 off surface.
QColor MutedTint(int hue, const QColor &surface);

// A selected table row's band: translucent Highlight, so the row's own fill shows through.
QColor SoftSelectionFill(const QStyleOptionViewItem &option);
