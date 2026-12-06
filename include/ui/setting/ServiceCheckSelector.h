#pragma once

#include <QList>
#include <QPushButton>
#include <QStringList>
#include <QWidget>

class QAction;
class QCheckBox;
class QGridLayout;
class QLabel;

namespace Engine::ServiceChecks {
    struct Definitions;
}

// Turns Service Check's services on and off, one row per category; the definitions load off the UI thread.
class ServiceCheckSelector : public QWidget {
    Q_OBJECT

public:
    explicit ServiceCheckSelector(const QStringList &disabledIds, QWidget *parent = nullptr);

    // The unchecked ids plus the given ones the loaded definitions do not list; the given list until they load.
    [[nodiscard]] QStringList disabledIds() const;

protected:
    void changeEvent(QEvent *event) override;

private:
    struct Entry {
        QCheckBox *box = nullptr;
        QString id;
        QString name;
    };

    void populate(const Engine::ServiceChecks::Definitions &definitions);
    void showMessage(const QString &text);
    void refreshIcons();

    QStringList disabled_;
    QGridLayout *grid_ = nullptr;
    QLabel *message_ = nullptr;
    QList<Entry> entries_;
    bool loaded_ = false;
};

// Picks Service Check's services from a menu, one section per category; its size does not follow the choice.
class ServiceCheckPicker : public QPushButton {
    Q_OBJECT

public:
    explicit ServiceCheckPicker(const QStringList &chosenIds, QWidget *parent = nullptr);

    // The ticked ids, in the definitions' order; the given list until they load.
    [[nodiscard]] QStringList chosenIds() const;
    [[nodiscard]] QSize sizeHint() const override;

signals:
    void selectionChanged();

protected:
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct Entry {
        QAction *action = nullptr;
        QString id;
        QString name;
    };

    void populate(const Engine::ServiceChecks::Definitions &definitions);
    void showMessage(const QString &text);
    void syncText();
    void refreshIcons();

    QStringList chosen_;
    QString message_;
    QList<Entry> entries_;
    bool loaded_ = false;
};
