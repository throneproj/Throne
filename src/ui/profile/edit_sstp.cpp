#include "include/ui/profile/edit_sstp.h"

EditSstp::EditSstp(QWidget *parent) : QWidget(parent),
      ui(new Ui::EditSstp) {
    ui->setupUi(this);
}

EditSstp::~EditSstp() {
    delete ui;
}

void EditSstp::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->Sstp();

    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
}

bool EditSstp::onEnd() {
    auto outbound = this->ent->Sstp();
    outbound->username = ui->username->text().trimmed();
    outbound->password = ui->password->text();
    return true;
}
