#pragma once

#include <QComboBox>

#include <memory>

class QCheckBox;
class QFormLayout;

namespace Configs {
    class Profile;
}

namespace Validation {
    class Form;
}

// The tick and the list of profiles that carry a profile's handshakes, a row of the WireGuard and MASQUE editors.
class HandshakePicker : public QComboBox {
    Q_OBJECT

public:
    explicit HandshakePicker(QWidget* parent = nullptr);
    ~HandshakePicker() override;

    // At the end of the form, or ahead of a row.
    void addTo(QFormLayout* form, int row = -1);
    void load(const std::shared_ptr<Configs::Profile>& profile);
    void store() const;
    void bindValidation(Validation::Form& form);

    // Off with the reason as the tooltip, on when there is none.
    void setBlocked(const QString& reason);

    void showPopup() override;

private:
    void setProfile(int id);
    void refresh();

    std::shared_ptr<Configs::Profile> ent;
    QCheckBox* enable;
    int carrier = -1;
    QString blocked;
};
