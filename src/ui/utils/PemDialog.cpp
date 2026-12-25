#include "include/ui/utils/PemDialog.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

#include "include/ui/utils/NativeFileDialog.h"

namespace {
    QString pemDialogNothingFound(Configs::Pem::Kind kind) {
        switch (kind) {
            case Configs::Pem::Kind::Certificate: return QCoreApplication::translate("PemDialog", "This file holds no certificate.");
            case Configs::Pem::Kind::PrivateKey: return QCoreApplication::translate("PemDialog", "This file holds no private key.");
            case Configs::Pem::Kind::OpenVPNKey: return QCoreApplication::translate("PemDialog", "This file holds no OpenVPN key.");
        }
        return {};
    }
} // namespace

bool EditPemText(QWidget *parent, const QString &title, Configs::Pem::Kind kind, QStringList &lines) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    auto *text = new QPlainTextEdit(lines.join(u'\n'), &dialog);
    text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    auto *choose = new QPushButton(QCoreApplication::translate("PemDialog", "Choose file"), &dialog);
    choose->setAutoDefault(false);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(choose);
    bottom->addWidget(buttons, 1);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(text);
    layout->addLayout(bottom);
    // A PEM line is 64 characters.
    dialog.resize(text->fontMetrics().horizontalAdvance(QString(74, u'0')), text->fontMetrics().height() * 20);

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(choose, &QPushButton::clicked, &dialog, [&dialog, &title, text, kind] {
        const auto path = NativeFileDialog::getOpenFileName(&dialog, title, {},
                                                            QCoreApplication::translate("PemDialog", "Certificates and keys (*.pem *.crt *.cer *.der *.key);;All files (*)"));
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(&dialog, title, file.errorString());
            return;
        }
        const auto found = Configs::Pem::FromFile(file.read(Configs::Pem::kMaxFileSize + 1), kind);
        if (found.isEmpty()) QMessageBox::warning(&dialog, title, pemDialogNothingFound(kind));
        else text->setPlainText(found.join(u'\n'));
    });

    if (dialog.exec() != QDialog::Accepted) return false;
    lines = text->toPlainText().split(u'\n', Qt::SkipEmptyParts);
    return true;
}

void SetupPemButton(QPushButton *button, const QString &title, Configs::Pem::Kind kind, QStringList &lines, std::function<void()> changed) {
    QObject::connect(button, &QPushButton::clicked, button, [button, title, kind, &lines, changed = std::move(changed)] {
        if (EditPemText(button->window(), title, kind, lines)) changed();
    });
}
