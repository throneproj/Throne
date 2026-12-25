#pragma once
#include "include/configs/outbounds/defguard.h"
#include "profile_editor.h"
#include <QComboBox>
#include <QPushButton>
#include <QWidget>

namespace DefguardUI {
    // Invoked only during an interactive profile start. The result contains
    // the authorized WireGuard endpoint and must not be persisted or shared.
    Configs::BuildResult authorize(Configs::defguard &profile, QWidget *parent);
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
    QPushButton *enrollButton;
    void reloadInstances(const QString &chosen = {});
    void reloadLocations(const QString &chosen = {});
    void enroll();
};
