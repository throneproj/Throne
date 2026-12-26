#pragma once

#include <QWidget>
#include "profile_editor.h"
#include "ui_edit_outline.h"

namespace Ui {
    class EditOutline;
}

class QTimer;

class EditOutline : public QWidget, public ProfileEditor {
    Q_OBJECT

public:
    explicit EditOutline(QWidget *parent = nullptr);

    ~EditOutline() override;

    void onStart(std::shared_ptr<Configs::Profile> _ent) override;

    bool onEnd() override;

    // Transport mode dials through the SDK pipeline, so the outer Address/Port are locked/unused.
    bool locksServerAddress() override;

    QString lockedAddressText() override;

    bool serverAddressOptional() override;

    bool serverPortOptional() override;

    void bindValidation(Validation::Form &form) override;

private:
    bool isTransportMode() const;
    void updateMode();
    void notifySummaryIfChanged();

    Ui::EditOutline *ui;
    std::shared_ptr<Configs::Profile> ent;
    QString lastLockedAddress_;
    QTimer *summaryTimer_ = nullptr;
};
