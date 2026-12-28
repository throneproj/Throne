#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_sudoku.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class EditSudoku;
}
QT_END_NAMESPACE

class EditSudoku : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditSudoku(QWidget *parent = nullptr);

    ~EditSudoku() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    void bindValidation(Validation::Form &form) override;

    bool usesQuic() override;

    bool usesTls() override;

private:
    QString udpMode() const;

    Ui::EditSudoku *ui;
    std::shared_ptr<Configs::Profile> ent;
};
