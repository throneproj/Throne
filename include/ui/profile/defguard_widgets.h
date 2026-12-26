#pragma once

#include "include/configs/DefguardDevice.h"

#include <QDialog>
#include <QCoreApplication>
#include <QTextEdit>
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QLineEdit;
class QRadioButton;

namespace DefguardUI {
    class LocationDetails final : public QTextEdit {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        explicit LocationDetails(QWidget *parent = nullptr);
        void setLocation(const QJsonObject &location);
    };

    class PasswordPage final : public QWidget {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        PasswordPage(const QString &account, bool rejected, QWidget *parent = nullptr);
        QString password() const;
        bool valid() const;
        std::function<void()> changed;

    private:
        QLineEdit *field;
        QLineEdit *confirmation;
    };

    class MethodPage final : public QWidget {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        MethodPage(bool emailAllowed, bool totpConfigured, QWidget *parent = nullptr);
        Defguard::EnrollmentFactor method() const;
        bool valid() const;
        std::function<void()> changed;

    private:
        QRadioButton *totp;
        QCheckBox *replace = nullptr;
    };

    class CodePage final : public QWidget {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        explicit CodePage(const QString &secret, QWidget *parent = nullptr);
        QString code() const;
        bool valid() const;
        void rejectCode();
        std::function<void()> changed;

    private:
        QLineEdit *field;
        QLabel *error;
    };

    class RecoveryPage final : public QWidget {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        explicit RecoveryPage(const QStringList &codes, QWidget *parent = nullptr);
    };

    class DeviceNameDialog final : public QDialog {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        DeviceNameDialog(const QString &requested, const QJsonArray &taken,
                         const std::function<bool(const QString &)> &canReuse, QWidget *parent = nullptr);
        QString deviceName() const;

    private:
        QLineEdit *field;
    };
} // namespace DefguardUI
