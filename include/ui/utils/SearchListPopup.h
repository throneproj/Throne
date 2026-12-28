#pragma once

#include <QFrame>
#include <QPointer>

#include <functional>

class QLineEdit;
class QListWidget;
class QListWidgetItem;

// A search field over a list of options, dropped from the widget that opens it; the search field keeps the focus throughout.
class SearchListPopup : public QFrame {
public:
    explicit SearchListPopup(QWidget* anchorWidget);

    void popUp();

protected:
    // Adds what matches the search text; the list is empty before.
    virtual void fill(const QString& needle) = 0;
    // What picking the option does; it runs after the popup closed and must not use it.
    virtual std::function<void()> pickOf(const QListWidgetItem* item) = 0;

    void addSection(const QString& title);
    void addNote(const QString& text);
    // Data roles from optionRole on are the caller's.
    QListWidgetItem* addOption(const QString& label, bool isCurrent);
    static constexpr int optionRole = Qt::UserRole + 10;

    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void bridgeInputMethod(bool on);
    void syncInputMethod(Qt::InputMethodQueries queries) const;
    [[nodiscard]] QRectF toInputItem(const QRectF& rect) const;
    void rebuild();
    void moveCurrent(int step);
    void pickItem(const QListWidgetItem* item);
    void fit();

    QPointer<QWidget> anchor;
    QLineEdit* search = nullptr;
    QListWidget* list = nullptr;
    bool placed = false;
    bool above = false;
    bool bridged = false;
    bool anchorTookInput = false;
};
