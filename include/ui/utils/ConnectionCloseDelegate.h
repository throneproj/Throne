#pragma once

#include <QElapsedTimer>
#include <QStringList>
#include <QStyledItemDelegate>

// The ✕ at the end of every live row of the connections tab.
class ConnectionCloseDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    static constexpr int kColumnWidth = 26;

    using QStyledItemDelegate::QStyledItemDelegate;

    static bool hasButton(const QModelIndex &index);

    // True while the pointer is on its way to a ✕: moving the rows then would put another one under the click.
    // The first call after a close is always false, so the closed row shows at once.
    bool holdsList();

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

signals:
    void closeRequested(const QStringList &ids);

protected:
    bool editorEvent(QEvent *event, QAbstractItemModel *model,
                     const QStyleOptionViewItem &option, const QModelIndex &index) override;

private:
    QElapsedTimer m_lastMove;
    bool m_pressed = false;
    bool m_closeSent = false;
};
