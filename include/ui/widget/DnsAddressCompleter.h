#pragma once

#include <QCompleter>
#include <QStringList>

class QStringListModel;

// Completes the last comma-separated DNS address of a line: its scheme, the DoH path, and servers already known.
class DnsAddressCompleter : public QCompleter {
public:
    explicit DnsAddressCompleter(QWidget *editor);

    void setKnown(const QStringList &servers);

    // Call before complete(); addresses in taken are not offered.
    void suggest(const QString &line, const QStringList &taken);

    [[nodiscard]] QStringList splitPath(const QString &path) const override;

    [[nodiscard]] QString pathFromIndex(const QModelIndex &index) const override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QStringListModel *suggestions = nullptr;
    QAbstractItemView *list = nullptr;
    QStringList known;
};
