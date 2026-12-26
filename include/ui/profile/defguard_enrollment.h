#pragma once

#include "include/configs/DefguardAuth.h"
#include "include/configs/DefguardDevice.h"
#include "include/database/DefguardDevicesRepo.h"
#include <QHash>
#include <QJsonArray>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QVBoxLayout;

namespace DefguardUI {
    using Transport = std::function<DefguardAuth::Reply(const QString &, const QString &, const QJsonObject &, const QString &)>;
    Configs::DefguardDevicesRepo::Update clientDeviceUpdate(const QJsonObject &start);

    // Only the current page owns input fields. Credentials never enter the profile.
    class Enrollment final : public QWidget {
        Q_OBJECT
    public:
        explicit Enrollment(Configs::DefguardDevicesRepo &store, Transport transport, QWidget *parent = nullptr);
        void start(const QString &resumeId = {});
        bool canAdvance() const;
        bool canBack() const;
        bool atStart() const { return step == Step::Access; }
        bool showingCodes() const;
        QString actionText() const;
        void advance();
        void back();

    signals:
        void changed();
        void finished(const QString &id, const QString &warning);

    private:
        enum class Step { Access, Confirm, Password, Method, Code, RetryPassword, Recovery, Done };
        Step step = Step::Done;
        Configs::DefguardDevicesRepo &store;
        Transport request;
        QVBoxLayout *layout;
        QWidget *page = nullptr;
        QLabel *notice;
        QComboBox *purpose = nullptr;
        QLineEdit *edge = nullptr;
        QLineEdit *token = nullptr;
        QLineEdit *name = nullptr;
        QString proxy, deviceName, resume, id, cookie;
        bool invitation = false;
        bool activate = false;
        bool needsPassword = false;
        bool refreshFailed = false;
        bool retryPassword = false;
        QJsonObject session, device;
        QJsonArray taken;
        QHash<QString, QString> savedIds;
        QJsonValue password;
        Defguard::EnrollmentFactor factor = Defguard::EnrollmentFactor::Totp;
        QStringList codes;
        QString warning;

        void setPage(Step next, QWidget *widget);
        void showError(const QString &error);
        void clearSession();
        void showAccess();
        void checkToken();
        void showConfirmation();
        void resolveName();
        void showPassword(bool retry);
        void registerDevice();
        DefguardAuth::Reply networkInfo();
        void beginMfa();
        void verifyCode();
        void activateAccount();
        void complete(const QString &error = {});
        void finish();
    };
} // namespace DefguardUI
