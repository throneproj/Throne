#pragma once

#include <QDialog>

#include "include/engine/tests/TestRunner.h"

class QCheckBox;
class QPushButton;
class ServiceCheckPicker;

// Picks the compound test's steps and services; accepting saves them for the next run.
class DialogCompoundTest : public QDialog {
    Q_OBJECT

public:
    explicit DialogCompoundTest(QWidget *parent = nullptr);

    [[nodiscard]] Engine::TestRunner::CompoundPlan plan() const;

    void accept() override;

private:
    void updateState();

    QCheckBox *url_ = nullptr;
    QCheckBox *removeUnavailable_ = nullptr;
    QCheckBox *services_ = nullptr;
    QCheckBox *speed_ = nullptr;
    ServiceCheckPicker *servicePicker_ = nullptr;
    QPushButton *start_ = nullptr;
};
