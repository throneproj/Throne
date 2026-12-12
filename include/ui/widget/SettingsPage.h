#pragma once

#include <QList>
#include <QPixmap>
#include <QWidget>
#include <functional>

class QAction;
class QFrame;
class QLabel;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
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
    // The small upper-case caption above a card.
    static QLabel *heading(const QString &text, QWidget *parent);
    // The rounded frame cards are made of: no margins, rows stacked with no gap (its layout is a QVBoxLayout).
    static QFrame *newCard(QWidget *parent);
    // A hairline between two rows of a card, inset by leftMargin to start under the row's text.
    static void addCardSeparator(QVBoxLayout *card, int leftMargin);
    // A scrolling in-window page (added to `pages`); `body` receives the layout its content goes into.
    static QWidget *newScrollPage(QStackedWidget *pages, QVBoxLayout *&body);
    // Empties a page's layout and schedules its widgets for deletion, ready to be rebuilt.
    static void clearPage(QVBoxLayout *body);

signals:
    void themePicked(const QString &theme);

private:
    QComboBox *themeCombo = nullptr;
};

// A clickable row of a card: a leading picture, a title with a detail line, an optional badge and any number of
// small icon buttons on the right. Shared by the Routing profiles and the Subscriptions groups.
class ListRow : public QWidget {
public:
    std::function<void()> onClick;

    ListRow(const QPixmap &leading, const QString &title, const QString &detail, int minHeight, bool wrapDetail,
            const QString &badge, QWidget *parent);

    QToolButton *addButton(const QString &iconName, const QString &tip);

protected:
    void mouseReleaseEvent(QMouseEvent *event) override;
};
