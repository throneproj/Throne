#pragma once
#include "include/configs/DefguardAuth.h"
#include "include/configs/outbounds/defguard.h"
#include "profile_editor.h"
#include <QComboBox>
#include <QPushButton>
#include <QWidget>

namespace DefguardUI {
    class LocationDetails;

    // Invoked only during an interactive profile start. The result contains
    // the authorized WireGuard endpoint and must not be persisted or shared.
    Configs::BuildResult authorize(const Configs::defguard &profile, QWidget *parent);
    Configs::BuildResult authorizeProfile(int profileId, QWidget *parent);
} // namespace DefguardUI

class EditDefguard : public QWidget, public ProfileEditor {
    Q_OBJECT
public:
    explicit EditDefguard(QWidget *parent = nullptr);
    void onStart(std::shared_ptr<Configs::Profile> profile) override;
    bool onEnd() override;

private:
    std::shared_ptr<Configs::Profile> ent;
    QComboBox *instances;
    QComboBox *locations;
    DefguardUI::LocationDetails *details;
    QPushButton *refreshButton;
    QPushButton *forgetButton;
    void reloadInstances(const QString &chosen, const QString &location = {});
    void reloadLocations(const QString &chosen = {});
    void showLocation();
    void enroll(const QString &resumeId = {});
    QString accountPassword(bool rejected);
    QString setupEnrollmentMfa(const QString &proxy, const QString &cookie, const QJsonObject &start, QStringList &codes);
    QString activateAccount(const QString &proxy, const QString &cookie, QJsonValue password);
    void refresh();
    void forget();
};
