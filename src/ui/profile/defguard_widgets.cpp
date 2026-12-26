#include "include/ui/profile/defguard_widgets.h"

#include <QDialogButtonBox>
#include <QPushButton>
#include <QJsonArray>
#include <QVBoxLayout>
#include <QAbstractTextDocumentLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QSignalBlocker>

namespace DefguardUI {
    LocationDetails::LocationDetails(QWidget *parent) : QTextEdit(parent) {
        setReadOnly(true);
        setFrameShape(QFrame::NoFrame);
        viewport()->setAutoFillBackground(false);
        document()->setDocumentMargin(0);
        setFixedHeight(fontMetrics().lineSpacing());
        // A wrapped label can shrink back to one line after enrollment. Reserve the
        // actual wrapped height and keep very long route lists scrollable.
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this,
                [this](const QSizeF &size) {
                    setFixedHeight(qMin(qCeil(size.height()), 8 * fontMetrics().lineSpacing()));
                });
    }

    void LocationDetails::setLocation(const QJsonObject &location) {
        const auto mfa = Defguard::requiresMfa(location) ? tr("MFA is required when connecting.")
                                                       : tr("This location does not require MFA.");
        setPlainText(mfa + '\n' + tr("Allowed IPs: %1\nAdvertised DNS: %2\nConfigure private DNS in the routing profile as needed.")
                                      .arg(location.value("allowed_ips").toString(), location.value("dns").toString()));
    }

    namespace {
        QFormLayout *pageForm(QWidget *page) {
            auto *form = new QFormLayout(page);
            form->setContentsMargins(0, 0, 0, 0);
            form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            return form;
        }

        QLabel *wrappedText(const QString &message, QWidget *parent) {
            auto *label = new QLabel(parent);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setText(message);
            return label;
        }

        QLineEdit *maskedField(const QString &name, QWidget *parent) {
            auto *field = new QLineEdit(parent);
            field->setObjectName(name);
            field->setEchoMode(QLineEdit::Password);
            return field;
        }
    } // namespace

    PasswordPage::PasswordPage(const QString &account, bool rejected, QWidget *parent) : QWidget(parent) {
        auto *form = pageForm(this);
        form->addRow(wrappedText(tr("Account: %1").arg(account), this));
        if (rejected)
            form->addRow(wrappedText(tr("Defguard rejected this password. Choose a different one to continue."), this));

        field = maskedField("dgPassword", this);
        confirmation = maskedField("dgPasswordConfirmation", this);
        form->addRow(tr("New password"), field);
        form->addRow(tr("Confirm password"), confirmation);
        setFocusProxy(field);

        auto *hint = wrappedText({}, this);
        form->addRow(hint);
        const auto update = [this, hint] {
            const bool mismatch = !confirmation->text().isEmpty() && field->text() != confirmation->text();
            hint->setText(mismatch && Defguard::validEnrollmentPassword(field->text())
                              ? tr("Passwords do not match.")
                              : tr("Use 8–128 UTF-8 bytes with uppercase and lowercase Latin letters, a digit and a special character."));
            if (changed) changed();
        };
        connect(field, &QLineEdit::textChanged, this, update);
        connect(confirmation, &QLineEdit::textChanged, this, update);
        update();
    }

    QString PasswordPage::password() const {
        return field->text();
    }

    bool PasswordPage::valid() const {
        return Defguard::validEnrollmentPassword(field->text()) && field->text() == confirmation->text();
    }

    MethodPage::MethodPage(bool emailAllowed, bool totpConfigured, QWidget *parent) : QWidget(parent) {
        auto *form = pageForm(this);
        form->addRow(wrappedText(tr("Set up MFA"), this));
        // A lone radio button can be unchecked without an explicit exclusive group.
        auto *methods = new QButtonGroup(this);
        totp = new QRadioButton(tr("Authenticator app (TOTP)"), this);
        methods->addButton(totp);
        totp->setObjectName("dgTotp");
        totp->setChecked(true);
        form->addRow(totp);
        setFocusProxy(totp);
        if (emailAllowed) {
            auto *email = new QRadioButton(tr("Email"), this);
            methods->addButton(email);
            email->setObjectName("dgEmail");
            form->addRow(email);
        }

        QLabel *warning = nullptr;
        if (totpConfigured) {
            warning = wrappedText(tr("TOTP is already configured. Replacing the key will invalidate codes from your old authenticator."), this);
            form->addRow(warning);
            replace = new QCheckBox(tr("Replace the existing TOTP key"), this);
            replace->setObjectName("dgReplaceTotp");
            form->addRow(replace);
            connect(replace, &QCheckBox::toggled, this, [this] {
                if (changed) changed();
            });
        }
        connect(totp, &QRadioButton::toggled, this, [this, warning](bool selected) {
            if (replace) {
                const QSignalBlocker blocker(replace);
                replace->setChecked(false);
                warning->setVisible(selected);
                replace->setVisible(selected);
            }
            if (changed) changed();
        });
    }

    Defguard::EnrollmentFactor MethodPage::method() const {
        return totp->isChecked() ? Defguard::EnrollmentFactor::Totp : Defguard::EnrollmentFactor::Email;
    }

    bool MethodPage::valid() const {
        return !totp->isChecked() || !replace || replace->isChecked();
    }

    CodePage::CodePage(const QString &secret, QWidget *parent) : QWidget(parent) {
        auto *form = pageForm(this);
        if (secret.isEmpty()) {
            form->addRow(wrappedText(tr("Enter the verification code sent to your email."), this));
        } else {
            form->addRow(wrappedText(tr("Add this secret to your authenticator:"), this));
            auto *key = new QLineEdit(secret, this);
            key->setObjectName("dgSecret");
            key->setReadOnly(true);
            form->addRow(tr("TOTP key"), key);
        }
        field = maskedField("dgCode", this);
        form->addRow(secret.isEmpty() ? tr("Email code") : tr("TOTP code"), field);
        setFocusProxy(field);
        error = wrappedText(tr("Defguard rejected the code. Enter a new verification code."), this);
        error->hide();
        form->addRow(error);
        connect(field, &QLineEdit::textChanged, this, [this] {
            if (valid()) error->hide();
            if (changed) changed();
        });
    }

    QString CodePage::code() const {
        return field->text().trimmed();
    }

    bool CodePage::valid() const {
        return !code().isEmpty();
    }

    void CodePage::rejectCode() {
        error->show();
        field->clear();
        field->setFocus();
    }

    RecoveryPage::RecoveryPage(const QStringList &codes, QWidget *parent) : QWidget(parent) {
        auto *form = pageForm(this);
        form->addRow(wrappedText(tr("Recovery codes"), this));
        form->addRow(wrappedText(tr("Save these codes in a secure place. They will not be stored by Throne."), this));
        auto *list = new QPlainTextEdit(codes.join('\n'), this);
        list->setObjectName("dgRecoveryCodes");
        list->setReadOnly(true);
        list->setTabChangesFocus(true);
        list->setLineWrapMode(QPlainTextEdit::NoWrap);
        const int lines = qBound(2, list->blockCount(), 6);
        const int padding = list->frameWidth() + qCeil(list->document()->documentMargin());
        list->setFixedHeight(lines * list->fontMetrics().lineSpacing() + 2 * padding);
        form->addRow(list);
        setFocusProxy(list);
    }

    DeviceNameDialog::DeviceNameDialog(const QString &requested, const QJsonArray &taken,
                                       const std::function<bool(const QString &)> &canReuse, QWidget *parent) : QDialog(parent) {
        setWindowTitle(tr("Defguard enrollment"));
        auto *layout = new QVBoxLayout(this);
        auto *hint = new QLabel(this);
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        hint->setMinimumWidth(fontMetrics().averageCharWidth() * 38);
        const auto original = fontMetrics().elidedText(requested, Qt::ElideMiddle, hint->minimumWidth() / 2);
        hint->setText(tr("The name “%1” is taken. Confirm the suggested name or enter another one.").arg(original));
        layout->addWidget(hint);
        field = new QLineEdit(Defguard::availableDeviceName(requested, taken), this);
        field->selectAll();
        layout->addWidget(field);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        layout->addWidget(buttons);
        auto *next = buttons->button(QDialogButtonBox::Ok);
        const auto validate = [this, next, taken, canReuse] {
            const auto name = deviceName();
            next->setEnabled(!name.isEmpty() && (Defguard::availableDeviceName(name, taken) == name || canReuse(name)));
        };
        connect(field, &QLineEdit::textChanged, this, validate);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        validate();
    }

    QString DeviceNameDialog::deviceName() const {
        return field->text().trimmed();
    }
} // namespace DefguardUI
