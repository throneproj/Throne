#pragma once

#include <QWidget>
#include <QDialog>
#include <QMenu>
#include <QTableWidgetItem>

#include "ui_dialog_manage_groups.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class DialogManageGroups;
}
QT_END_NAMESPACE

class DialogManageGroups : public QDialog {
    Q_OBJECT

public:
    explicit DialogManageGroups(QWidget *parent = nullptr);

    ~DialogManageGroups() override;

private:
    Ui::DialogManageGroups *ui;

    void addGroupItem(int groupId);

    // Drops the rows of groups that no longer exist and appends the groups added elsewhere.
    void refreshGroups();

private slots:

    void on_add_clicked();

    void on_update_all_clicked();
};
