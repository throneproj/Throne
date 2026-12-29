#pragma once

#include <QListView>

#include <memory>

#include "include/ui/setting/route/RouteEditorCommon.h"

class RouteRuleListModel;

// The Rules tab's rows, one line each, painted by a delegate, with "Everything else" fixed last.
// Any rows but that one can be selected and dragged to a new place; the list only asks for changes, the page makes them.
class RouteRuleList : public QListView {
    Q_OBJECT

public:
    explicit RouteRuleList(std::shared_ptr<Configs::RouteProfile> profile, QWidget* parent = nullptr);
    ~RouteRuleList() override;

    // Rows from profile->Rules again, nothing selected; a row whose rules are unchanged keeps its look unless recompute.
    void rebuild(bool recompute = false);

    [[nodiscard]] const QList<RouteEditor::Row>& rows() const;

    // Recomputes the row's cached title, summary, pill and issue after its rules changed.
    // A selected row that stops matching the filter stays shown.
    void refreshRow(int row);

    // The route the "Everything else" row shows.
    void setDefaultOutbound(int outboundID);

    // Hides the rows whose title, summary and values all miss text, and deselects them; dragging is off while it is set.
    void setFilter(const QString& text);
    [[nodiscard]] bool isRowShown(int row) const;

    // In ascending order; never "Everything else" or a hidden row.
    [[nodiscard]] QList<int> selectedRows() const;
    // The only selected row, -1 for none or several.
    [[nodiscard]] int selectedRow() const;
    // In ascending order; a row the filter hides is shown again.
    void setSelectedRows(const QList<int>& picked);

signals:
    void selectedRowsChanged();
    // The selected rows go above row gap, or to the end when gap is the row count; sent after the event that caused it.
    void moveRequested(int gap);
    // A row's check box, or Space on the selected rows; sent after the event.
    void toggleRequested(const QList<int>& picked);
    // The Delete key while the list has focus; sent after the event.
    void deleteRequested();
    // Sent after the event, with the clicked row selected.
    void menuRequested(const QPoint& globalPos);
    // Sent after the event, for a menu asked for off the selectable rows.
    void emptyMenuRequested(const QPoint& globalPos);

protected:
    void selectionChanged(const QItemSelection& selected, const QItemSelection& deselected) override;
    QModelIndex moveCursor(CursorAction cursorAction, Qt::KeyboardModifiers modifiers) override;
    void focusInEvent(QFocusEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void startRowDrag(int row);
    [[nodiscard]] int dropGapAt(const QPoint& pos) const;
    [[nodiscard]] int dropIndicatorY(int gap) const;
    [[nodiscard]] QPixmap rowPixmap(int row) const;
    [[nodiscard]] bool onCheckBox(int row, const QPoint& pos) const;
    void applyFilter(int row);
    void requestMove(int gap);

    RouteRuleListModel* rowModel;
    QString filter;
    QPoint pressPos;
    int pressRow = -1;
    int dragRow = -1;
    int dropGap = -1;
    int droppedAt = -1;
    // The last press did not go to the base class, so its release must not either.
    bool ownPress = false;
};
