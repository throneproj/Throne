#include "include/ui/setting/dialog_compound_test.h"

#include "include/global/Configs.hpp"
#include "include/ui/setting/ServiceCheckSelector.h"
#include "include/ui/utils/GuiUtils.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

DialogCompoundTest::DialogCompoundTest(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Compound test"));
    const auto &settings = Configs::dataManager->settingsRepo;

    auto *layout = new QVBoxLayout(this);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    auto *intro = new QLabel(tr("Each step tests only the profiles that passed the one before."), this);
    intro->setTextFormat(Qt::PlainText);
    layout->addWidget(intro);

    url_ = new QCheckBox(tr("URL test"), this);
    url_->setChecked(settings->compound_test_url);
    layout->addWidget(url_);
    const int indent = style()->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, url_)
                       + style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing, nullptr, url_);

    removeUnavailable_ = new QCheckBox(tr("Remove unavailable"), this);
    removeUnavailable_->setToolTip(tr("Deletes the profiles that fail the URL test."));
    removeUnavailable_->setChecked(settings->compound_test_remove_unavailable);
    auto *urlBox = new QVBoxLayout;
    urlBox->setContentsMargins(indent, 0, 0, 0);
    urlBox->addWidget(removeUnavailable_);
    layout->addLayout(urlBox);

    services_ = new QCheckBox(tr("Service check"), this);
    services_->setToolTip(tr("A profile passes only if it reaches every chosen service."));
    services_->setChecked(settings->compound_test_services);
    layout->addWidget(services_);

    servicePicker_ = new ServiceCheckPicker(settings->compound_test_service_ids, this);
    auto *servicesBox = new QVBoxLayout;
    servicesBox->setContentsMargins(indent, 0, 0, 0);
    servicesBox->addWidget(servicePicker_);
    layout->addLayout(servicesBox);

    speed_ = new QCheckBox(tr("Speed test"), this);
    speed_->setChecked(settings->compound_test_speed);
    layout->addWidget(speed_);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    start_ = buttons->button(QDialogButtonBox::Ok);
    start_->setText(tr("Start"));
    layout->addWidget(buttons);

    MarkToolTips(this);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    for (auto *step : {url_, services_, speed_}) connect(step, &QCheckBox::toggled, this, &DialogCompoundTest::updateState);
    connect(servicePicker_, &ServiceCheckPicker::selectionChanged, this, &DialogCompoundTest::updateState);
    updateState();
}

Engine::CompoundPlan DialogCompoundTest::plan() const {
    Engine::CompoundPlan plan;
    plan.url = url_->isChecked();
    plan.removeUnavailable = plan.url && removeUnavailable_->isChecked();
    plan.services = services_->isChecked();
    plan.speed = speed_->isChecked();
    plan.serviceIds = servicePicker_->chosenIds();
    return plan;
}

void DialogCompoundTest::accept() {
    const auto &settings = Configs::dataManager->settingsRepo;
    settings->compound_test_url = url_->isChecked();
    settings->compound_test_remove_unavailable = removeUnavailable_->isChecked();
    settings->compound_test_services = services_->isChecked();
    settings->compound_test_speed = speed_->isChecked();
    settings->compound_test_service_ids = servicePicker_->chosenIds();
    settings->Save();
    QDialog::accept();
}

void DialogCompoundTest::updateState() {
    removeUnavailable_->setEnabled(url_->isChecked());
    const bool services = services_->isChecked();
    servicePicker_->setEnabled(services);
    const bool anyStep = url_->isChecked() || services || speed_->isChecked();
    start_->setEnabled(anyStep && (!services || !servicePicker_->chosenIds().isEmpty()));
}
