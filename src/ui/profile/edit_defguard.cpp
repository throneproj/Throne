#include "include/ui/profile/edit_defguard.h"
#include "include/ui/profile/defguard_enrollment.h"
#include "include/ui/profile/defguard_picker.h"
#include "include/database/DatabaseManager.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QProgressBar>
#include <QTimer>
#include <QVBoxLayout>

EditDefguard::EditDefguard(QWidget *parent) : QWidget(parent) {
    // Keep the full height of wrapped translations inside the profile group.
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto *layout = new QVBoxLayout(this);
    picker = new DefguardUI::DevicePicker(
        [this](const auto &op, const auto &proxy, const auto &data, const auto &cookie) {
            return request(op, proxy, data, cookie);
        }, this);
    layout->addWidget(picker);
    warning = new QLabel(this);
    warning->setTextFormat(Qt::PlainText);
    warning->setWordWrap(true);
    warning->hide();
    layout->addWidget(warning);
    progress = new QProgressBar(this);
    progress->setRange(0, 0);
    progress->setAccessibleName(QObject::tr("Contacting Defguard…"));
    progress->hide();
    layout->addWidget(progress);
    connect(picker, &DefguardUI::DevicePicker::enroll, this, [this](const QString &id) { enroll(id, true); });
    connect(picker, &DefguardUI::DevicePicker::changed, this, [this] {
        warning->hide();
        emit controlsChanged();
    });
}

QSize EditDefguard::sizeHint() const {
    // All steps share the same compact width. The outer group has a Maximum
    // vertical policy, so its hint must include all lines at that width.
    auto size = QWidget::sizeHint();
    size.setWidth(qMax(minimumSizeHint().width(), fontMetrics().averageCharWidth() * 61));
    if (hasHeightForWidth()) size.setHeight(heightForWidth(size.width()));
    return size;
}

void EditDefguard::onStart(std::shared_ptr<Configs::Profile> profile) {
    ent = std::move(profile);
    if (const auto *dg = dynamic_cast<Configs::defguard *>(ent->outbound.get())) {
        picker->reload(dg->credentialID, dg->locationID);
        if (dg->credentialID.isEmpty() && picker->selectedId().isEmpty()) enroll({}, false);
    }
}

void EditDefguard::bindButtons(QDialogButtonBox *buttons, QComboBox *profileType) {
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    auto *cancel = buttons->button(QDialogButtonBox::Cancel);
    auto *back = buttons->addButton(tr("Back"), QDialogButtonBox::ResetRole);
    back->setObjectName("dgBack");
    back->setAutoDefault(false);
    back->hide();
    const auto originalText = ok->text();
    connect(back, &QPushButton::clicked, this, [this] {
        if (busy) return;
        if (!enrollment) picker->back();
        else if (enrollment->canBack()) enrollment->back();
        else if (enrollment->atStart() && returnToPicker) leaveEnrollment();
    });
    connect(this, &EditDefguard::controlsChanged, this, [=, this] {
        const bool codes = enrollment && enrollment->showingCodes();
        const bool canBack = enrollment ? enrollment->canBack() || (returnToPicker && enrollment->atStart())
                                        : picker->canBack();
        back->setVisible(canBack);
        back->setEnabled(!busy);
        profileType->setEnabled(!busy && !codes);
        cancel->setVisible(!codes);
        const auto text = enrollment ? enrollment->actionText() : picker->actionText();
        ok->setText(text.isEmpty() ? originalText : text);
        ok->setEnabled(!busy && (enrollment ? enrollment->canAdvance() : picker->canAdvance()));
    });
    // The same button box is reused when the profile type changes.
    connect(this, &QObject::destroyed, buttons, [buttons, back, ok, cancel, originalText] {
        buttons->removeButton(back);
        delete back;
        ok->setText(originalText);
        ok->setEnabled(true);
        cancel->show();
    });
}

bool EditDefguard::requiresConfirmation() const {
    return enrollment && (enrollment->canBack() || enrollment->showingCodes());
}

void EditDefguard::showWarning(const QString &text) {
    warning->setText(text);
    warning->setVisible(!text.isEmpty());
    emit controlsChanged();
}

DefguardAuth::Reply EditDefguard::request(const QString &op, const QString &proxy, const QJsonObject &data,
                                         const QString &cookie) {
    // The helper pumps Qt events. Prevent a second action or a profile type
    // change from destroying the active page while its reply is outstanding.
    busy = true;
    interrupted = false;
    picker->setEnabled(false);
    if (enrollment) enrollment->setEnabled(false);
    emit controlsChanged();
    QTimer delay;
    delay.setSingleShot(true);
    connect(&delay, &QTimer::timeout, progress, &QWidget::show);
    delay.start(180);
    DefguardAuth::CallUi ui;
    ui.cancelSource = this;
    ui.wasCanceled = [this] { return interrupted; };
    const auto result = DefguardAuth::call(op, proxy, data, cookie, ui);
    delay.stop();
    progress->hide();
    picker->setEnabled(true);
    if (enrollment) enrollment->setEnabled(true);
    busy = false;
    emit controlsChanged();
    return result;
}

void EditDefguard::enroll(const QString &resumeId, bool fromPicker) {
    if (busy || enrollment) return;
    returnToPicker = fromPicker;
    picker->hide();
    warning->hide();
    enrollment = new DefguardUI::Enrollment(*Configs::dataManager->defguardDevicesRepo,
        [this](const auto &op, const auto &proxy, const auto &data, const auto &cookie) {
            return request(op, proxy, data, cookie);
        }, this);
    static_cast<QVBoxLayout *>(layout())->insertWidget(0, enrollment);
    connect(enrollment, &DefguardUI::Enrollment::changed, this, &EditDefguard::controlsChanged);
    connect(enrollment, &DefguardUI::Enrollment::finished, this, [this](const QString &id, const QString &error) {
        picker->reload(id);
        leaveEnrollment();
        showWarning(error);
    });
    enrollment->start(resumeId);
}

void EditDefguard::leaveEnrollment() {
    enrollment->hide();
    enrollment->deleteLater();
    enrollment = nullptr;
    picker->show();
    emit controlsChanged();
}

bool EditDefguard::handleAccept() {
    if (busy) return true;
    if (enrollment) enrollment->advance();
    else if (!picker->actionText().isEmpty()) picker->advance();
    else return false;
    return true;
}

bool EditDefguard::handleReject() {
    if (busy) {
        interrupted = true;
        emit canceled();
        return true;
    }
    // Once issued, codes cannot be retrieved from the device database.
    return enrollment && enrollment->showingCodes();
}

bool EditDefguard::onEnd() {
    if (!ent || busy || enrollment) return false;
    auto *dg = dynamic_cast<Configs::defguard *>(ent->outbound.get());
    return dg && picker->save(*dg);
}
