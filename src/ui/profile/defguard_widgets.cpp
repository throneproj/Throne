#include "include/ui/profile/defguard_widgets.h"
#include "include/configs/DefguardDevice.h"

#include <QAbstractTextDocumentLayout>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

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
