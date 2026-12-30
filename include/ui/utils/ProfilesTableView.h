#pragma once

#include <QTableView>
#include <functional>

class ProfilesTableMotion;

class ProfilesTableView : public QTableView {
    Q_OBJECT
public:
    explicit ProfilesTableView(QWidget *parent = nullptr);
    ~ProfilesTableView() override;

    // Drops in source-model rows; target == row count means the unpinned end.
    std::function<void(int from, int target, bool below)> rowDropped;

    void updatePinnedIndicator();

    void setModel(QAbstractItemModel *model) override;

    int firstVisibleRow();

    ProfilesTableMotion *motion() const { return m_motion; }

    // Rereads the theme and the Animations setting.
    void applyLook();

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void currentChanged(const QModelIndex &current, const QModelIndex &previous) override;
    void selectionChanged(const QItemSelection &selected, const QItemSelection &deselected) override;
    void startDrag(Qt::DropActions supportedActions) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void ensureCurrentRowSelected();
    QPoint contextMenuViewportPos();
    void openMenuFromKeyboard();
    ProfilesTableMotion *m_motion = nullptr;
    class ProfilesTableVerticalHeader *m_verticalHeader = nullptr;
    class ProfilesTableFilterHeader *m_filterHeader = nullptr;
    class ProfilesFilterProxyModel *m_filterProxy = nullptr;
};
