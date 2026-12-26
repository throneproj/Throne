#pragma once
#include "include/configs/DefguardAuth.h"
#include "include/configs/outbounds/defguard.h"
#include "profile_editor.h"
#include <QWidget>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QProgressBar;

namespace DefguardUI {
    class Enrollment;
    class DevicePicker;

    // Invoked only during an interactive profile start. The result contains
    // the authorized WireGuard endpoint and must not be persisted or shared.
    Configs::BuildResult authorize(const Configs::defguard &profile, QWidget *parent);
    Configs::BuildResult authorizeProfile(int profileId, QWidget *parent);
} // namespace DefguardUI

class EditDefguard : public QWidget, public ProfileEditor {
    Q_OBJECT
public:
    explicit EditDefguard(QWidget *parent = nullptr);
    QSize sizeHint() const override;
    void onStart(std::shared_ptr<Configs::Profile> profile) override;
    bool onEnd() override;
    void bindButtons(QDialogButtonBox *buttons, QComboBox *profileType);
    bool handleAccept();
    bool handleReject();
    bool requiresConfirmation() const;
    void showWarning(const QString &text);

signals:
    void canceled();
    void controlsChanged();

private:
    std::shared_ptr<Configs::Profile> ent;
    DefguardUI::DevicePicker *picker;
    DefguardUI::Enrollment *enrollment = nullptr;
    QProgressBar *progress;
    QLabel *warning;
    bool busy = false;
    bool interrupted = false;
    bool returnToPicker = false;
    void enroll(const QString &resumeId, bool fromPicker);
    void leaveEnrollment();
    DefguardAuth::Reply request(const QString &op, const QString &proxy, const QJsonObject &data, const QString &cookie);
};
