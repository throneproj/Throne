#pragma once

#include <QCoreApplication>
#include <QDialog>
#include <QTextEdit>
#include <functional>

class QLineEdit;

namespace DefguardUI {
    class LocationDetails final : public QTextEdit {
        Q_DECLARE_TR_FUNCTIONS(EditDefguard)
    public:
        explicit LocationDetails(QWidget *parent = nullptr);
        void setLocation(const QJsonObject &location);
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
