#include "include/ui/profile/edit_wireguard_amnezia.h"

#include <QGuiApplication>
#include <QInputDialog>
#include <QLayout>
#include <QPointer>
#include <QScreen>
#include <QScrollBar>

#include <limits>
#include <optional>

#include "include/api/RPC.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/global/Utils.hpp"
#include "include/ui/utils/ValidationForm.h"

namespace {
    QString lastSignatureDomain;

    // Text the field's own rule rejects yields nothing, so cross rules stay quiet about it.
    std::optional<qint64> amneziaEditorNumber(const QLineEdit *edit, qint64 max) {
        const QString text = edit->text().trimmed();
        if (text.isEmpty()) return 0;
        const auto value = Validation::ToInt(text);
        if (!value || *value < 0 || *value > max) return std::nullopt;
        return value;
    }
}

EditWireguardAmnezia::EditWireguardAmnezia(QWidget *parent, const std::shared_ptr<Configs::Profile> &_ent)
    : QDialog(parent)
    , ui(new Ui::EditWireguardAmnezia)
{
    ui->setupUi(this);
    // The I1-I5 signatures are long hex strings.
    ui->gridLayout->setColumnMinimumWidth(1, fontMetrics().averageCharWidth() * 40);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);
    bindValidation();
    ent = _ent;
    auto outbound = ent->Wireguard();

    for (const auto &option: Configs::AmneziaOptions()) {
        if (const auto *flag = option.field<bool>(*outbound)) findChild<QCheckBox *>(option.key)->setChecked(*flag);
        else if (const auto *number = option.field<int>(*outbound)) findChild<QLineEdit *>(option.key)->setText(Int2String(*number));
        else findChild<QLineEdit *>(option.key)->setText(*option.field<QString>(*outbound));
    }

    connect(ui->buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(ui->generate_signature, &QPushButton::clicked, this, [this] { generateSignature(); });

    MarkToolTips(this);
    form->markAll();

    // QScrollArea::sizeHint() caps at 36x24 font cells, so size the window off the content instead.
    for (auto *nested: ui->scroll_content->findChildren<QLayout *>()) nested->activate();
    const auto margins = layout()->contentsMargins();
    const auto frame = 2 * ui->scroll->frameWidth();
    const auto wanted = ui->scroll->widget()->sizeHint() +
                        QSize(frame + ui->scroll->verticalScrollBar()->sizeHint().width() +
                              margins.left() + margins.right(),
                              frame + margins.top() + margins.bottom() +
                              ui->buttonBox->sizeHint().height() + layout()->spacing());

    const auto *scr = screen() != nullptr ? screen() : QGuiApplication::primaryScreen();
    resize(scr != nullptr ? wanted.boundedTo(scr->availableGeometry().size()) : wanted);
}

EditWireguardAmnezia::~EditWireguardAmnezia()
{
    delete ui;
}

void EditWireguardAmnezia::generateSignature() {
    bool ok = false;
    const auto domain = QInputDialog::getText(this, tr("QUIC signature"), tr("Domain to imitate:"), QLineEdit::Normal,
                                              lastSignatureDomain, &ok).trimmed();
    if (!ok || domain.isEmpty()) return;
    lastSignatureDomain = domain;

    const auto originalText = ui->generate_signature->text();
    ui->generate_signature->setEnabled(false);
    ui->generate_signature->setText(tr("Generating..."));

    QPointer<EditWireguardAmnezia> self(this);
    runOnNewThread([self, domain, originalText] {
        bool rpcOK = false;
        const auto reply = API::defaultClient->GenQuicSignature(&rpcOK, domain);
        runOnUiThread([self, originalText, rpcOK, reply] {
            if (self == nullptr) return;
            self->ui->generate_signature->setText(originalText);
            self->ui->generate_signature->setEnabled(true);
            const auto error = rpcOK ? QString::fromStdString(reply.error.value_or("")) : tr("Failed to reach the core.");
            if (!error.isEmpty() || reply.packets.empty()) {
                MessageBoxWarning(tr("Failed to generate QUIC signature"), error);
                return;
            }
            const QList<QLineEdit *> fields = {self->ui->i1, self->ui->i2, self->ui->i3, self->ui->i4, self->ui->i5};
            for (qsizetype i = 0; i < fields.size(); ++i) {
                fields[i]->setText(i < static_cast<qsizetype>(reply.packets.size())
                                       ? QString::fromStdString(reply.packets[i])
                                       : QString());
            }
        });
    });
}

void EditWireguardAmnezia::bindValidation() {
    using namespace Validation;
    constexpr qint64 kIntMax = std::numeric_limits<int>::max();

    // The widgets carry the options' keys.
    for (const auto &option: Configs::AmneziaOptions()) {
        if (option.kind != Configs::AmneziaOption::Flag) form->bind(findChild<QLineEdit *>(option.key), [&option](const QString &text) { return option.check(text); });
    }
    const QList<QLineEdit *> paddingEdits = {ui->s1, ui->s2, ui->s3, ui->s4};

    form->addRule({ui->h1, ui->h2, ui->h3, ui->h4}, [this] {
        return Configs::Checks::AmneziaHeaders({ui->h1->text(), ui->h2->text(), ui->h3->text(), ui->h4->text()});
    });
    form->addRule({ui->header_protection_key, ui->s1, ui->s2, ui->s3, ui->s4}, [this, paddingEdits] {
        QList<qint64> paddings;
        for (qsizetype i = 0; i < paddingEdits.size(); ++i) {
            const auto value = amneziaEditorNumber(paddingEdits[i], Configs::Checks::kAmneziaPaddingMax[i]);
            if (!value) return QString();
            paddings << *value;
        }
        return Configs::Checks::AmneziaHeaderProtection(ui->header_protection_key->text(), paddings);
    });
    form->addRule({ui->jmin, ui->jmax}, [this, kIntMax] {
        const auto jmin = amneziaEditorNumber(ui->jmin, kIntMax), jmax = amneziaEditorNumber(ui->jmax, kIntMax);
        if (!jmin || !jmax) return QString();
        return Configs::Checks::AmneziaJunkSizes(*jmin, *jmax);
    }, nullptr, Severity::Warning);
}

void EditWireguardAmnezia::accept() {
    if (!form->validateAll()) return;
    auto outbound = ent->Wireguard();

    for (const auto &option: Configs::AmneziaOptions()) {
        if (auto *flag = option.field<bool>(*outbound)) *flag = findChild<QCheckBox *>(option.key)->isChecked();
        else if (auto *number = option.field<int>(*outbound)) *number = findChild<QLineEdit *>(option.key)->text().trimmed().toInt();
        else *option.field<QString>(*outbound) = findChild<QLineEdit *>(option.key)->text().trimmed();
    }

    QDialog::accept();
}
