#pragma once

#include <QListWidget>
#include <QTimer>

class ReorderListWidget : public QListWidget {
    Q_OBJECT

public:
    explicit ReorderListWidget(QWidget *parent = nullptr);

    // The row under the cursor, -1 when none; follows scrolling, row rebuilds and drags.
    [[nodiscard]] int HoveredRow() const { return hoveredRow; }

    // Recompute after rows were rebuilt or a row's widget changed size.
    void RefreshHover();

signals:
    void reorderRequested(int from, int to);

    void hoveredRowChanged(int row);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    [[nodiscard]] int dropRow(const QPoint &pos) const;

    void setHoveredRow(int row);

    void setIndicatorRow(int row);

    void trackDrag(const QPoint &pos);

    void stopTrackingDrag();

    // -1 or 1 while the drag is held at the top or bottom edge, 0 elsewhere.
    [[nodiscard]] int edgeScrollDirection() const;

    void scrollAtEdge();

    QPoint pressPos;
    QPoint dragPos;
    QTimer edgeScrollTimer;
    int edgeScrollTicks = 0;
    int pressRow = -1;
    int indicatorRow = -1;
    int hoveredRow = -1;
    bool dragging = false;
};
