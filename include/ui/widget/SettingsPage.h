#pragma once

#include <QList>
#include <QWidget>

class QAction;
class QMenu;
class QComboBox;

// In-window replacement for the toolbar menus: every entry of the given menus becomes a row,
// grouped in rounded cards like iOS Settings. Rows just trigger the menu's own QAction.
class SettingsPage : public QWidget {
    Q_OBJECT
public:
    struct Section {
        QString title;
        QList<QAction *> actions;
        bool themePicker = false; // first row is a theme chooser
    };

    explicit SettingsPage(const QList<Section> &sections, QWidget *parent = nullptr);

    void setCurrentTheme(const QString &theme);
    // A rounded card with one row per action, for pages that compose their own layout.
    static QWidget *cardOf(const QList<QAction *> &actions, QWidget *parent);

signals:
    void themePicked(const QString &theme);

private:
    QComboBox *themeCombo = nullptr;
};
