#include "include/ui/profile/edit_masque_client.h"

#include <algorithm>
#include <iterator>

#include "include/configs/common/utils.h"
#include "include/configs/outbounds/http.h"
#include "include/configs/outbounds/masque.h"
#include "include/configs/outbounds/naive.h"
#include "include/ui/utils/Disclosure.hpp"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/ValidationForm.h"

namespace {
    // The http_version items: Auto, HTTP/3, HTTP/2, HTTP/1.1.
    constexpr int kEditMasqueClientVersions[] = {0, 3, 2, 1};
    constexpr int kEditMasqueClientPlain = 1;
}

EditMasqueClient::EditMasqueClient(QWidget *parent) : QWidget(parent), ui(new Ui::EditMasqueClient) {
    ui->setupUi(this);
    ui->mtu->setValidator(QRegExpValidator_Number);
    connect(ui->http_version, &QComboBox::currentIndexChanged, this, [this] {
        if (editor_state_changed) editor_state_changed();
    });
    Disclosure::Setup(ui->advanced_toggle, ui->advanced_box, [this] {
        if (editor_state_changed) editor_state_changed();
    });
}

EditMasqueClient::~EditMasqueClient() {
    delete ui;
}

int EditMasqueClient::version() const {
    const int index = ui->http_version->currentIndex();
    return index >= 0 && index < static_cast<int>(std::size(kEditMasqueClientVersions)) ? kEditMasqueClientVersions[index] : 0;
}

void EditMasqueClient::onStart(std::shared_ptr<Configs::Profile> _ent) {
    this->ent = _ent;
    auto outbound = this->ent->MasqueClient();

    ui->username->setText(outbound->username);
    ui->password->setText(outbound->password);
    ui->path->setText(outbound->path);
    const auto *found = std::ranges::find(kEditMasqueClientVersions, outbound->version);
    ui->http_version->setCurrentIndex(found == std::end(kEditMasqueClientVersions) ? 0 : static_cast<int>(found - std::begin(kEditMasqueClientVersions)));
    ui->disable_version_fallback->setChecked(outbound->disable_version_fallback);
    ui->connection_rotation_interval->setText(outbound->connection_rotation_interval);
    const bool plain = outbound->http2_connect_mode == "plain";
    ui->http2_connect_mode->setCurrentIndex(plain ? kEditMasqueClientPlain : 0);
    ui->capsule_include_context_id->setChecked(outbound->capsule_include_context_id);
    ui->protocol->setText(outbound->protocol);
    ui->address->setText(outbound->address.join(","));
    ui->mtu->setText(outbound->mtu > 0 ? QString::number(outbound->mtu) : QString());
    ui->headers->setText(Configs::getHeadersString(outbound->headers));

    ui->advanced_toggle->setChecked(outbound->disable_version_fallback || !outbound->connection_rotation_interval.isEmpty() || plain ||
                                    !outbound->capsule_include_context_id ||
                                    !outbound->protocol.isEmpty() || !outbound->address.isEmpty() || outbound->mtu > 0 ||
                                    !outbound->headers.isEmpty());
}

bool EditMasqueClient::onEnd() {
    auto outbound = this->ent->MasqueClient();

    outbound->username = ui->username->text().trimmed();
    outbound->password = ui->password->text();
    outbound->path = ui->path->text().trimmed();
    outbound->version = version();
    outbound->disable_version_fallback = ui->disable_version_fallback->isChecked();
    outbound->connection_rotation_interval = ui->connection_rotation_interval->text().trimmed();
    outbound->http2_connect_mode = ui->http2_connect_mode->currentIndex() == kEditMasqueClientPlain ? QStringLiteral("plain") : QString();
    outbound->capsule_include_context_id = ui->capsule_include_context_id->isChecked();
    outbound->protocol = ui->protocol->text().trimmed();
    outbound->address = Configs::masque::HostPrefixed(ui->address->text().remove(' ').split(",", Qt::SkipEmptyParts));
    outbound->mtu = ui->mtu->text().trimmed().toInt();
    outbound->headers = Configs::parseHeaderPairs(ui->headers->text().trimmed());
    return true;
}

bool EditMasqueClient::usesQuic() {
    const int selected = version();
    return selected == 0 || selected == 3;
}

void EditMasqueClient::bindValidation(Validation::Form &form) {
    using namespace Validation;
    const Rule protocol = Rules::HttpToken();
    // Same normalisation as the save path; bare addresses are saved with /32 or /128.
    const Rule address = [](const QString &text) {
        return EachItem(QString(text).remove(' '), Split::Comma, Rules::Cidr(Family::Any, true));
    };
    const Rule mtu = Configs::Checks::MasqueClientMtu;
    const Rule headers = [](const QString &text) {
        if (auto message = Configs::Checks::NaiveExtraHeaders(text); !message.isEmpty()) return message;
        return Configs::Checks::NaiveExtraHeaderNames(Configs::parseHeaderPairs(text));
    };
    form.bind(ui->path, Configs::Checks::MasqueClientPath, this);
    form.bind(ui->protocol, protocol, this);
    form.bind(ui->address, address, this);
    form.bind(ui->mtu, mtu, this);
    form.bind(ui->headers, headers, this);
    form.bind(ui->connection_rotation_interval, Rules::Duration(), this);
    const auto rotationIssue = [this] {
        return Configs::Checks::HttpRotationVersion(version(), ui->connection_rotation_interval->text().trimmed());
    };
    form.addRule({ui->connection_rotation_interval, ui->http_version}, rotationIssue, this);
    form.addRule({ui->password, ui->username}, [this] {
        return Configs::Checks::HttpAuth(ui->username->text().trimmed(), ui->password->text());
    }, this, Severity::Warning);
    Disclosure::CheckCollapsed(form, ui->advanced_toggle, ui->advanced_box,
                               {Disclosure::FieldCheck(ui->protocol, protocol), Disclosure::FieldCheck(ui->address, address),
                                Disclosure::FieldCheck(ui->mtu, mtu), Disclosure::FieldCheck(ui->headers, headers),
                                Disclosure::FieldCheck(ui->connection_rotation_interval, Rules::Duration()),
                                {ui->connection_rotation_interval, rotationIssue}}, this);
}
