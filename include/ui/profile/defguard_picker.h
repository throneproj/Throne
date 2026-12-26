#pragma once

#include "include/ui/profile/defguard_enrollment.h"

class QCheckBox;
class QPushButton;

namespace DefguardUI {
    class LocationDetails;

    class DevicePicker final : public QWidget {
        Q_OBJECT
    public:
        explicit DevicePicker(Transport transport, QWidget *parent = nullptr);
        void reload(const QString &chosen = {}, const QString &location = {});
        QString selectedId() const;
        bool save(Configs::defguard &outbound);
        bool canAdvance() const;
        QString actionText() const;
        void advance();
        bool canBack() const;
        void back();

    signals:
        void changed();
        void enroll(const QString &resumeId);

    private:
        enum class Step { Select, Refresh, Forget };
        Step step = Step::Select;
        Transport request;
        QWidget *selection;
        QComboBox *instances;
        QComboBox *locations;
        LocationDetails *details;
        QPushButton *refreshButton;
        QPushButton *forgetButton;
        QWidget *operation;
        QLabel *context;
        QLabel *description;
        QLabel *tokenLabel;
        QLineEdit *token;
        QCheckBox *confirmForget;
        QLabel *notice;
        QString deviceId;
        QString locationId;
        int affectedProfiles = 0;
        bool validSelection = false;

        void loadLocations(const QString &chosen = {});
        void showLocation();
        void begin(Step action);
        void showError(const QString &error);
        QString refreshDevice(QJsonObject device);
        int countProfiles() const;
    };
} // namespace DefguardUI
