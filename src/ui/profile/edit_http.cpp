#include "include/ui/profile/edit_http.h"

#include <QComboBox>

#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/ValidationForm.h"

EditHttp::EditHttp(QWidget *parent) : QWidget(parent),
      ui(new Ui::EditHttp) {
    ui->setupUi(this);
    connect(ui->http_version, &QComboBox::currentIndexChanged, this, [this] {
        if (editor_state_changed) editor_state_changed();
    });
    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, [this] {
        if (editor_state_changed) editor_state_changed();
    });
}

EditHttp::~EditHttp() {
    delete ui;
}

void EditHttp::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->Http();

    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
    // The items run Auto, HTTP/1.1, HTTP/2, HTTP/3: the index is the version.
    ui->http_version->setCurrentIndex(outbound->version >= 0 && outbound->version <= 3 ? outbound->version : 0);
    ui->disable_version_fallback->setChecked(outbound->disable_version_fallback);
    ui->connection_rotation_interval->setText(outbound->connection_rotation_interval);
    ui->advanced_toggle->setChecked(outbound->version != 0 || outbound->disable_version_fallback || !outbound->connection_rotation_interval.isEmpty());
}

bool EditHttp::onEnd() {
    auto outbound = this->ent->Http();
    outbound->username = ui->username->text().trimmed();
    outbound->password = ui->password->text();
    outbound->version = version();
    outbound->disable_version_fallback = ui->disable_version_fallback->isChecked();
    outbound->connection_rotation_interval = ui->connection_rotation_interval->text().trimmed();
    return true;
}

int EditHttp::version() const {
    return qMax(0, ui->http_version->currentIndex());
}

bool EditHttp::usesQuic() {
    return version() == 3;
}

// Path and headers come from imports; TLS is the outer dialog's, saved only after this editor.
QString EditHttp::versionIssue() const {
    const auto outbound = ent->Http();
    bool tls = outbound->tls->enabled;
    if (auto *dialog = get_edit_dialog ? get_edit_dialog() : nullptr) {
        if (const auto *security = dialog->findChild<QComboBox *>("security")) tls = security->currentText() == "tls";
    }
    return Configs::Checks::HttpVersion(version(), ui->disable_version_fallback->isChecked(), tls,
                                        !outbound->path.isEmpty() || outbound->HasHostHeader());
}

void EditHttp::bindValidation(Validation::Form &form) {
    form.addRule({ui->password, ui->username}, [this] {
        return Configs::Checks::HttpAuth(ui->username->text().trimmed(), ui->password->text());
    }, this, Validation::Severity::Warning);
    QList<QWidget *> participants = {ui->http_version, ui->disable_version_fallback};
    if (auto *dialog = get_edit_dialog ? get_edit_dialog() : nullptr) {
        if (auto *security = dialog->findChild<QComboBox *>("security")) participants << security;
    }
    form.addRule(participants, [this] { return versionIssue(); }, this);
    form.bind(ui->connection_rotation_interval, Validation::Rules::Duration(), this);
    const auto rotationIssue = [this] {
        return Configs::Checks::HttpRotationVersion(version(), ui->connection_rotation_interval->text().trimmed());
    };
    form.addRule({ui->connection_rotation_interval, ui->http_version}, rotationIssue, this);
    Disclosure::CheckCollapsed(form, ui->advanced_toggle, ui->advanced_box,
                               {{ui->http_version, [this] { return versionIssue(); }},
                                Disclosure::FieldCheck(ui->connection_rotation_interval, Validation::Rules::Duration()),
                                {ui->connection_rotation_interval, rotationIssue}}, this);
}
