#include "include/ui/profile/edit_defguard.h"
#include "include/database/DatabaseManager.h"
#include "include/database/OtpProfilesRepo.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QProgressDialog>
#include <QTimer>

namespace {
    // Login is requested at VPN connection time, outside the profile editor.
    DefguardAuth::Reply call(QWidget *parent, const QString &operation, const QString &proxy,
                             const QJsonObject &body, const QString &cookie) {
        QProgressDialog progress(QObject::tr("Contacting Defguard…"), QObject::tr("Cancel"), 0, 0, parent);
        progress.setWindowModality(Qt::ApplicationModal);
        DefguardAuth::CallUi ui;
        ui.cancelSource = &progress;
        ui.wasCanceled = [&progress] { return progress.wasCanceled(); };
        ui.show = [&progress] { progress.show(); };
        ui.hide = [&progress] { progress.hide(); };
        return DefguardAuth::call(operation, proxy, body, cookie, ui);
    }

    // Choosing an OTP entry is explicit for each TOTP step. No reference to it is saved.
    QString promptCode(QWidget *parent, const QString &method, const QString &location, const QString &proxy) {
        QDialog dialog(parent);
        dialog.setWindowTitle(QObject::tr("Defguard MFA"));
        auto *form = new QFormLayout(&dialog);
        auto *label = new QLabel(QObject::tr("Enter the %1 code for %2 on %3")
                                     .arg(DefguardAuth::methodLabel(method), location, QUrl(proxy).host()));
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        form->addRow(label);
        auto *source = new QComboBox(&dialog);
        source->addItem(QObject::tr("Enter manually"), -1);
        if (method == "TOTP" && Configs::dataManager && Configs::dataManager->otpProfilesRepo) {
            for (const auto &entry : Configs::dataManager->otpProfilesRepo->GetAllOtpProfiles()) {
                if (entry->type == OTP::Type::TOTP && entry->Validate().isEmpty())
                    source->addItem(entry->DisplayName(), entry->id);
            }
        }
        if (source->count() > 1) form->addRow(QObject::tr("OTP Manager"), source);
        else source->hide();
        auto *code = new QLineEdit(&dialog);
        code->setEchoMode(QLineEdit::Password);
        form->addRow(QObject::tr("Code"), code);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        const auto update = [=] {
            const bool manual = source->currentData().toInt() < 0;
            code->setEnabled(manual);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(!manual || !code->text().trimmed().isEmpty());
        };
        QObject::connect(source, &QComboBox::currentIndexChanged, &dialog, update);
        QObject::connect(code, &QLineEdit::textChanged, &dialog, update);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        update();
        code->setFocus();
        if (dialog.exec() != QDialog::Accepted) return {};
        const int id = source->currentData().toInt();
        if (id < 0) return code->text().trimmed();
        const auto entry = Configs::dataManager->otpProfilesRepo->GetOtpProfile(id);
        if (!entry || entry->type != OTP::Type::TOTP || !entry->Validate().isEmpty()) return {};
        return entry->CurrentCode();
    }

    DefguardAuth::Options interactiveOptions(QWidget *parent) {
        DefguardAuth::Options options;
        options.interactive = true;
        options.transport = [parent](const QString &operation, const QString &proxy, const QJsonObject &body,
                                     const QString &cookie) {
            return call(parent, operation, proxy, body, cookie);
        };
        options.chooseMethod = [parent](const QStringList &choices) {
            bool ok = false;
            QStringList labels;
            for (const auto &method : choices) labels << DefguardAuth::methodLabel(method);
            const auto selected = QInputDialog::getItem(parent, QObject::tr("Defguard MFA"),
                                                        QObject::tr("Choose authentication method"), labels, 0, false, &ok);
            return ok ? choices.value(labels.indexOf(selected)) : QString();
        };
        options.promptCode = [parent](const QString &method, const QString &location, const QString &proxy) {
            return promptCode(parent, method, location, proxy);
        };
        options.openUrl = [](const QUrl &url) { return QDesktopServices::openUrl(url); };
        const auto cancelled = std::make_shared<bool>(false);
        options.wait = [parent, cancelled](int milliseconds) {
            QProgressDialog wait(QObject::tr("Waiting for Defguard SSO approval…"), QObject::tr("Cancel"), 0, 0, parent);
            wait.setWindowModality(Qt::ApplicationModal);
            QEventLoop pause;
            QObject::connect(&wait, &QProgressDialog::canceled, &pause, &QEventLoop::quit);
            QObject::connect(&wait, &QProgressDialog::canceled, [cancelled] { *cancelled = true; });
            QTimer::singleShot(milliseconds, &pause, &QEventLoop::quit);
            wait.show();
            pause.exec();
            wait.close();
        };
        options.cancelled = [cancelled] { return *cancelled; };
        return options;
    }
} // namespace

namespace DefguardUI {
    Configs::BuildResult authorize(const Configs::defguard &profile, QWidget *parent) {
        const auto result = DefguardAuth::authorize(profile, interactiveOptions(parent));
        return {result.endpoint, result.error};
    }

    Configs::BuildResult authorizeProfile(int profileId, QWidget *parent) {
        const auto result = DefguardAuth::authorizeProfile(profileId, interactiveOptions(parent));
        return {result.endpoint, result.error};
    }
} // namespace DefguardUI
