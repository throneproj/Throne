#include "include/ui/profile/defguard_picker.h"
#include "include/ui/profile/defguard_widgets.h"

#include "include/configs/outbounds/defguard.h"
#include "include/database/DatabaseManager.h"
#include "include/database/ProfilesRepo.h"
#include "include/global/RunningProfiles.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <utility>

namespace DefguardUI {
    DevicePicker::DevicePicker(Transport transport, QWidget *parent) : QWidget(parent), request(std::move(transport)) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        selection = new QWidget(this);
        auto *form = new QFormLayout(selection);
        form->setContentsMargins(0, 0, 0, 0);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        instances = new QComboBox(selection);
        instances->setObjectName("dgInstances");
        instances->setPlaceholderText(tr("Select a device"));
        locations = new QComboBox(selection);
        locations->setObjectName("dgLocations");
        locations->setPlaceholderText(tr("Select a location"));
        for (auto *box : {instances, locations}) {
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            box->setMinimumContentsLength(16);
        }
        form->addRow(tr("Device"), instances);
        form->addRow(tr("VPN location"), locations);
        details = new LocationDetails(selection);
        form->addRow(details);
        refreshButton = new QPushButton(tr("Refresh locations"), selection);
        refreshButton->setObjectName("dgRefresh");
        forgetButton = new QPushButton(tr("Forget device…"), selection);
        forgetButton->setObjectName("dgForget");
        auto *actions = new QHBoxLayout;
        for (auto *button : {refreshButton, forgetButton}) {
            button->setAutoDefault(false);
            actions->addWidget(button);
        }
        form->addRow(actions);
        layout->addWidget(selection);

        operation = new QWidget(this);
        auto *fields = new QFormLayout(operation);
        fields->setContentsMargins(0, 0, 0, 0);
        context = new QLabel(operation);
        description = new QLabel(operation);
        notice = new QLabel(this);
        for (auto *label : {context, description, notice}) {
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
        }
        fields->addRow(context);
        fields->addRow(description);
        token = new QLineEdit(operation);
        token->setObjectName("dgRefreshToken");
        token->setEchoMode(QLineEdit::Password);
        tokenLabel = new QLabel(tr("One-time token"), operation);
        fields->addRow(tokenLabel, token);
        confirmForget = new QCheckBox(tr("Delete the local keys for this device"), operation);
        confirmForget->setObjectName("dgConfirmForget");
        fields->addRow(confirmForget);
        operation->hide();
        layout->addWidget(operation);
        notice->hide();
        layout->addWidget(notice);

        connect(instances, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (index >= 0 && !instances->itemData(index).isValid()) {
                // "New device" is a command. Keep the current selection if registration is cancelled.
                const QSignalBlocker blocker(instances);
                instances->setCurrentIndex(instances->findData(deviceId));
                emit enroll({});
                return;
            }
            loadLocations();
        });
        connect(locations, &QComboBox::currentIndexChanged, this, [this] {
            locationId = locations->currentData().toString();
            showLocation();
        });
        connect(refreshButton, &QPushButton::clicked, this, [this] { begin(Step::Refresh); });
        connect(forgetButton, &QPushButton::clicked, this, [this] { begin(Step::Forget); });
        connect(token, &QLineEdit::textChanged, this, &DevicePicker::changed);
        connect(confirmForget, &QCheckBox::toggled, this, &DevicePicker::changed);
    }

    QString DevicePicker::selectedId() const {
        return deviceId;
    }

    void DevicePicker::reload(const QString &chosen, const QString &location) {
        step = Step::Select;
        token->clear();
        confirmForget->setChecked(false);
        operation->hide();
        selection->show();
        const QSignalBlocker blocker(instances);
        instances->clear();
        const auto &store = *Configs::dataManager->defguardDevicesRepo;
        for (const auto &id : store.Ids()) {
            const auto device = store.Load(id);
            if (device.isEmpty()) continue;
            const auto instance = device.value("instance").toObject();
            const auto name = device.value("device").toObject().value("name").toString();
            auto label = QStringList{instance.value("name").toString(), instance.value("username").toString(), name}.join(" / ");
            if (Defguard::activationPending(device)) label += tr(" (activation pending)");
            instances->addItem(label, id);
        }
        // A dangling profile reference must not silently pick another device.
        const int index = chosen.isEmpty() && instances->count() ? 0 : instances->findData(chosen);
        instances->addItem(tr("New device…"));
        instances->setCurrentIndex(index);
        loadLocations(location);
    }

    void DevicePicker::loadLocations(const QString &chosen) {
        const QSignalBlocker blocker(locations);
        locations->clear();
        deviceId = instances->currentData().toString();
        const auto device = Configs::dataManager->defguardDevicesRepo->Load(deviceId);
        instances->setToolTip(instances->currentText().toHtmlEscaped());
        refreshButton->setText(Defguard::activationPending(device) ? tr("Continue enrollment…") : tr("Refresh locations"));
        refreshButton->setEnabled(!device.isEmpty());
        forgetButton->setEnabled(!device.isEmpty());
        for (const auto &value : device.value("configs").toArray()) {
            const auto loc = value.toObject();
            if (loc.isEmpty() || !Defguard::policyError(device, loc).isEmpty()) continue;
            locations->addItem(loc.value("network_name").toString(), Defguard::networkID(loc));
        }
        locations->setCurrentIndex(chosen.isEmpty() ? 0 : locations->findData(chosen));
        locations->setEnabled(locations->count() > 0);
        // Remember a missing selection across refreshes without falling back to the first location.
        locationId = chosen.isEmpty() ? locations->currentData().toString() : chosen;
        showLocation();
    }

    void DevicePicker::showLocation() {
        notice->hide();
        locations->setToolTip(locations->currentText().toHtmlEscaped());
        const auto device = Configs::dataManager->defguardDevicesRepo->Load(deviceId);
        const auto loc = Defguard::selectedLocation(device, locations->currentData().toString());
        validSelection = false;
        if (device.isEmpty()) {
            details->setPlainText(tr("Select a local device or enroll a new one."));
        } else if (const auto error = Defguard::policyError(device, loc); !error.isEmpty()) {
            details->setPlainText(error);
        } else if (loc.isEmpty()) {
            details->setPlainText(locations->count() ? tr("The saved location is unavailable. Select another location.")
                                                     : tr("No supported locations are available for this device."));
        } else {
            details->setLocation(loc);
            validSelection = true;
        }
        emit changed();
    }

    bool DevicePicker::save(Configs::defguard &outbound) {
        if (step != Step::Select || !validSelection) return false;
        const auto device = Configs::dataManager->defguardDevicesRepo->Load(deviceId);
        const auto loc = Defguard::selectedLocation(device, locationId);
        if (loc.isEmpty() || !Defguard::policyError(device, loc).isEmpty()) {
            reload(deviceId, locationId);
            return false;
        }
        outbound.credentialID = deviceId;
        outbound.locationID = locationId;
        outbound.locationName = loc.value("network_name").toString();
        return true;
    }

    bool DevicePicker::canAdvance() const {
        if (step == Step::Refresh) return !token->text().trimmed().isEmpty();
        if (step == Step::Forget) return confirmForget->isChecked();
        return validSelection;
    }

    QString DevicePicker::actionText() const {
        if (step == Step::Refresh) return tr("Refresh locations");
        if (step == Step::Forget) return tr("Delete local keys");
        return {};
    }

    bool DevicePicker::canBack() const {
        return step != Step::Select;
    }

    void DevicePicker::back() {
        if (canBack()) reload(deviceId, locationId);
    }

    void DevicePicker::showError(const QString &error) {
        notice->setText(error);
        notice->show();
        emit changed();
    }

    int DevicePicker::countProfiles() const {
        const auto &profiles = Configs::dataManager->profilesRepo;
        int count = 0;
        for (const auto pid : profiles->GetProfileIdsByType("defguard")) {
            const auto profile = profiles->GetProfile(pid);
            const auto *dg = profile ? dynamic_cast<const Configs::defguard *>(profile->outbound.get()) : nullptr;
            if (!dg || dg->credentialID != deviceId) continue;
            if (Configs::RunningUsesProfile(pid)) return -1;
            ++count;
        }
        return count;
    }

    void DevicePicker::begin(Step action) {
        auto device = Configs::dataManager->defguardDevicesRepo->Load(deviceId);
        if (device.isEmpty()) return reload(deviceId, locationId);
        const bool refresh = action == Step::Refresh;
        if (refresh) {
            if (Defguard::activationPending(device)) {
                emit enroll(deviceId);
                return;
            }
            if (device.value("instance").toObject().value("enterprise_enabled").toBool()) {
                const auto error = refreshDevice(device);
                if (!error.isEmpty()) return showError(error);
                return reload(deviceId, locationId);
            }
            description->setText(tr("Enter a new configuration token to refresh VPN locations."));
        } else {
            affectedProfiles = countProfiles();
            if (affectedProfiles < 0) return showError(tr("Disconnect this device before removing its credentials."));
            description->setText(tr("Profiles using this device: %1. They will need a new device selection.\n"
                                    "The device stays registered on the server. Existing backups retain its keys.").arg(affectedProfiles));
        }
        step = action;
        context->setText(tr("Server: %1\nDevice: %2").arg(QUrl(device.value("proxy_url").toString()).host(), instances->currentText()));
        tokenLabel->setVisible(refresh);
        token->setVisible(refresh);
        confirmForget->setVisible(!refresh);
        notice->hide();
        selection->hide();
        operation->show();
        if (refresh) token->setFocus();
        else confirmForget->setFocus();
        emit changed();
    }

    void DevicePicker::advance() {
        if (step == Step::Select || !canAdvance()) return;
        if (step == Step::Refresh) {
            const auto device = Configs::dataManager->defguardDevicesRepo->Load(deviceId);
            if (device.isEmpty()) return reload(deviceId, locationId);
            const auto error = refreshDevice(device);
            token->clear();
            if (!error.isEmpty()) return showError(error);
        } else {
            // Another window may have changed profile usage after the user opened this page.
            if (countProfiles() != affectedProfiles) {
                confirmForget->setChecked(false);
                back();
                return begin(Step::Forget);
            }
            if (!Configs::dataManager->defguardDevicesRepo->Forget(deviceId))
                return showError(tr("Could not delete local device credentials."));
        }
        reload(deviceId, locationId);
    }

    QString DevicePicker::refreshDevice(QJsonObject device) {
        if (Defguard::activationPending(device)) return Defguard::policyError(device, {});
        const auto proxy = device.value("proxy_url").toString();
        const auto pubkey = device.value("device").toObject().value("pubkey").toString();
        if (!Defguard::validKey(pubkey)) return tr("Invalid WireGuard credentials");
        QJsonObject configuration;
        auto update = Configs::DefguardDevicesRepo::Update::Refresh;
        if (device.value("instance").toObject().value("enterprise_enabled").toBool()) {
            const auto polling = device.value("token").toString();
            if (polling.isEmpty()) return tr("Defguard polling token is missing");
            const auto reply = request("poll", proxy, {{"token", polling}}, {});
            if (!reply.error.isEmpty()) return reply.error;
            configuration = reply.body.value("device_config").toObject();
        } else {
            const auto start = request("enrollment_start", proxy, {{"token", token->text().trimmed()}}, {});
            if (!start.error.isEmpty()) return start.error;
            if (!Defguard::sameAccount(device, start.body)) return tr("Defguard returned a different account or device.");
            if (Defguard::enrollmentAction(start.body.value("user").toObject(), false) != Defguard::EnrollmentAction::DeviceOnly)
                return tr("Defguard did not confirm an active account.");
            update = clientDeviceUpdate(start.body);
            const auto reply = request("enrollment_network_info", proxy, {{"pubkey", pubkey}}, start.cookie);
            if (!reply.error.isEmpty()) return reply.error;
            configuration = reply.body;
        }
        return Configs::dataManager->defguardDevicesRepo->Apply(deviceId, device, configuration, update);
    }
} // namespace DefguardUI
