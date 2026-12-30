#include "include/ui/group/dialog_edit_group.h"

#include <QClipboard>
#include <QHash>
#include <QHostAddress>
#include <QMutexLocker>
#include <QCompleter>
#include <QTimer>
#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QUrl>

#include <algorithm>

#include "include/configs/DnsAddress.h"
#include "include/configs/HopPath.h"
#include "include/configs/common/utils.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Common.h"
#include "include/global/RunningProfiles.hpp"
#include "include/global/Validation.hpp"
#include "include/ui/group/dialog_edit_group_advanced.h"
#include "include/ui/utils/ValidationForm.h"


#define ADJUST_SIZE runOnThread([=,this] { adjustSize(); adjustPosition(mainwindow); }, this);

DialogEditGroup::DialogEditGroup(const std::shared_ptr<Configs::Group> &ent, QWidget *parent) : QDialog(parent), ui(new Ui::DialogEditGroup) {
    ui->setupUi(this);
    this->ent = ent;
    if (ent->id >= 0) editLock.emplace(Engine::EditTarget::Group, ent->id);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);

    connect(ui->type, &QComboBox::currentIndexChanged, this, [=,this](int index) {
        ui->cat_sub->setHidden(index == 0);
        ui->advanced->setHidden(index == 0);
        ADJUST_SIZE
    });
    form->bind(ui->url, [](const QString &text) {
        // The fetcher's QNetworkAccessManager reads file:// URLs too, and those carry no host.
        if (QUrl(text.trimmed()).isLocalFile()) return QString();
        return Validation::Url(text, {QStringLiteral("http"), QStringLiteral("https"), QStringLiteral("file")}, Validation::Empty::Required);
    }).when([this] { return ui->type->currentIndex() == 1; });

    ui->name->setText(ent->name);
    ui->auto_clear_unavailable->setChecked(ent->auto_clear_unavailable);
    ui->skip_auto_update->setChecked(ent->skip_auto_update);
    ui->import_sub_route->setChecked(ent->import_sub_route);
    ui->hide_card->setChecked(ent->sub_options.hide_card);

    const auto &routesRepo = Configs::dataManager->routesRepo;
    const auto globalRoute = routesRepo->GetRouteProfile(Configs::dataManager->settingsRepo->current_route_id);
    ui->route->addItem(globalRoute != nullptr ? tr("Global (%1)").arg(globalRoute->name) : tr("Global"), QVariant(-1));
    for (const auto &route : routesRepo->GetAllRouteProfiles()) {
        const bool owned = ent->id >= 0 && route->source_gid == ent->id;
        ui->route->addItem(owned ? tr("%1 (from this subscription)").arg(route->name) : route->name, QVariant(route->id));
    }
    // A dangling id builds with the global routing profile, so it shows as Global.
    ui->route->setCurrentIndex(std::max(0, ui->route->findData(QVariant(ent->route_id))));
    loadedRoute = ui->route->currentData().toInt();
    ui->server_dns->setText(ent->server_dns);
    ui->server_dns_suffix->setText(ent->server_dns_suffix);
    const auto syncSuffix = [this] {
        const bool enabled = !ui->server_dns->text().trimmed().isEmpty();
        ui->server_dns_suffix->setEnabled(enabled);
        ui->server_dns_suffix_l->setEnabled(enabled);
    };
    connect(ui->server_dns, &QLineEdit::textChanged, this, syncSuffix);
    syncSuffix();
    form->bind(ui->server_dns, [](const QString &text) {
        QString why;
        if (!text.trimmed().isEmpty()) Configs::ParseDnsAddress(text, nullptr, &why);
        return why;
    }).label(ui->server_dns_l->text());
    form->bind(ui->server_dns_suffix, [](const QString &text) {
        const auto suffix = text.trimmed();
        if (suffix.startsWith(u'[') || !QHostAddress(suffix).isNull())
            return tr("Enter a domain name, not an IP address.");
        return Validation::Host(suffix, Validation::Empty::Allowed);
    }).label(ui->server_dns_suffix_l->text());
    subOptions = ent->sub_options;
    connect(ui->advanced, &QPushButton::clicked, this, [this] {
        auto dialog = new DialogEditGroupAdvanced(subOptions, this->ent->sub_info.server_interval,
                                                  static_cast<int>(this->ent->Profiles().size()), this);
        connect(dialog, &QDialog::accepted, this, [this, dialog] { subOptions = dialog->Options(); });
        connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
        dialog->open();
    });
    ui->url->setText(ent->url);
    ui->type->setCurrentIndex(ent->url.isEmpty() ? 0 : 1);
    ui->type->currentIndexChanged(ui->type->currentIndex());
    ui->cat_share->setVisible(false);

    if (ent->id >= 0) { // already a group
        ui->type->setDisabled(true);
        if (!ent->Profiles().isEmpty()) {
            ui->cat_share->setVisible(true);
        }
    }

    auto storedNames = Configs::dataManager->profilesRepo->GetAllProfileIDNameMapped();
    QHash<int, QString> profileNames;
    for (const auto &[id, name] : FixProfileDisplayName(storedNames)) profileNames.insert(id, name);
    const auto unusableFronts = Configs::UnusableGroupProxies(Configs::HopRole::Front);
    const auto unusableLandings = Configs::UnusableGroupProxies(Configs::HopRole::Landing);
    for (const int groupID : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(groupID);
        if (!group) continue;
        const QString prefix = "[" + group->name + "] ";
        for (const int profileID : group->DisplayedProfiles()) {
            const auto it = profileNames.constFind(profileID);
            if (it == profileNames.constEnd()) continue;
            const std::pair<int, QString> choice(profileID, prefix + it.value());
            if (!unusableFronts.contains(profileID)) frontProxy.offered << choice;
            if (!unusableLandings.contains(profileID)) landingProxy.offered << choice;
        }
    }
    frontProxy.combo = ui->front_proxy;
    frontProxy.loaded = ent->front_proxy_id;
    setupProxyBox(frontProxy);
    landingProxy.combo = ui->landing_proxy;
    landingProxy.loaded = ent->landing_proxy_id;
    setupProxyBox(landingProxy);

    connect(ui->copy_links, &QPushButton::clicked, this, [=] {
        QStringList links;
        auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(ent->Profiles());
        for (const auto &profile: profiles) {
            if (profile->outbound->invalid) continue;
            auto link = profile->outbound->ExportToLink();
            if (link.isEmpty()) link = profile->outbound->ExportJsonLink();
            links += link;
        }
        QApplication::clipboard()->setText(links.join("\n"));
        MessageBoxInfo(software_name, tr("Copied"));
    });
    connect(ui->copy_links_nkr, &QPushButton::clicked, this, [=] {
        QStringList links;
        auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(ent->Profiles());
        for (const auto &profile: profiles) {
            if (!profile->outbound->invalid) links += profile->outbound->ExportJsonLink();
        }
        QApplication::clipboard()->setText(links.join("\n"));
        MessageBoxInfo(software_name, tr("Copied"));
    });

    ui->name->setFocus();
    form->markAll();

    ADJUST_SIZE
}

DialogEditGroup::~DialogEditGroup() {
    delete ui;
}

void DialogEditGroup::StartAsSubscription() {
    ui->type->setCurrentIndex(1);
    ui->url->setFocus();
}

void DialogEditGroup::setupProxyBox(ProxyBox &box) {
    auto *combo = box.combo;
    combo->addItem(tr("None"), -1);
    for (const auto &[id, name] : box.offered) {
        if (combo->count() >= 200) break;
        combo->addItem(name, id);
    }
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setCompleter(nullptr);
    const auto select = [combo](int id, const QString &name) {
        if (combo->findData(id) < 0) combo->insertItem(1, name, id);
        combo->setCurrentIndex(combo->findData(id));
    };
    select(box.loaded, get_proxy_name(box.loaded));

    QStringList names;
    names.reserve(box.offered.size());
    for (const auto &choice : std::as_const(box.offered)) names << choice.second;
    auto *lineEdit = combo->lineEdit();
    auto *completer = new QCompleter(names, this);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    completer->setWidget(lineEdit);
    auto *debounce = new QTimer(this);
    debounce->setSingleShot(true);
    debounce->setInterval(300);
    connect(debounce, &QTimer::timeout, completer, [completer, lineEdit] {
        const QString text = lineEdit->text();
        if (text.isEmpty()) return;
        completer->setCompletionPrefix(text);
        completer->complete();
    });
    connect(lineEdit, &QLineEdit::textEdited, debounce, [debounce, completer](const QString &text) {
        if (text.isEmpty()) {
            debounce->stop();
            completer->popup()->hide();
            return;
        }
        debounce->start();
    });
    connect(completer, qOverload<const QModelIndex &>(&QCompleter::activated), combo, [&box, completer, select](const QModelIndex &index) {
        if (!index.isValid()) return;
        const auto *matches = static_cast<QAbstractProxyModel *>(completer->completionModel());
        const auto &[id, name] = box.offered.at(matches->mapToSource(index).row());
        select(id, name);
    });

    form->bind(combo, [this, &box](const QString &text) {
        return pickedProxy(box) ? QString() : tr("No profile named \"%1\". Pick one from the list.").arg(text.trimmed());
    }).raw();
}

std::optional<int> DialogEditGroup::pickedProxy(const ProxyBox &box) const {
    const QString text = box.combo->currentText();
    // Only the current entry tells two profiles with the same name apart.
    if (text == box.combo->itemText(box.combo->currentIndex())) return box.combo->currentData().toInt();
    for (const auto &name : {text, text.trimmed()}) {
        if (name.isEmpty() || name == "None") return -1;
        if (const int index = box.combo->findText(name); index >= 0) return box.combo->itemData(index).toInt();
        for (const auto &[id, offered] : box.offered) {
            if (offered == name) return id;
        }
    }
    return std::nullopt;
}

void DialogEditGroup::accept() {
    if (!form->validateAll()) return;
    // A box left alone follows the stored id: an update may have linked the subscription's own routing profile meanwhile.
    if (ui->route->currentData().toInt() == loadedRoute) ui->route->setItemData(ui->route->currentIndex(), ent->route_id);
    // A basic group keeps no URL, even one typed before switching the type back.
    const QString newUrl = ui->type->currentIndex() == 1 ? ui->url->text().trimmed() : QString();
    if (ent->url != newUrl) {
        ent->sub_info = Configs::SubUserInfo{};
        ent->sub_last_update = 0;
        ent->info.clear();
    }
    ent->name = ui->name->text().trimmed();
    ent->auto_clear_unavailable = ui->auto_clear_unavailable->isChecked();
    ent->url = newUrl;
    ent->skip_auto_update = ui->skip_auto_update->isChecked();
    refreshNeeded = ent->id >= 0 && !newUrl.isEmpty() && !ent->archive && !ent->sub_options.SameFilters(subOptions);
    subOptions.hide_card = ui->hide_card->isChecked();
    ent->sub_options = subOptions;
    const int routeId = ui->route->currentData().toInt();
    const auto held = Engine::Lifecycle::HeldProfileIds();
    if (const auto started = Configs::dataManager->profilesRepo->GetProfile(held.value(0, -1));
        ent->id >= 0 && started != nullptr && started->gid == ent->id && Configs::RunningRouteId() >= 0 &&
        Configs::ResolveRouteId(routeId) != Configs::RunningRouteId()) {
        restartNeeded = true;
    }
    ent->route_id = routeId;
    ent->import_sub_route = !newUrl.isEmpty() && ui->import_sub_route->isChecked();
    const auto profiles = ent->Profiles();
    const bool inUse = std::any_of(profiles.cbegin(), profiles.cend(), [&held](int id) { return held.contains(id) || Configs::RunningUsesProfile(id); });
    const auto resolver = ui->server_dns->text().trimmed();
    auto suffix = resolver.isEmpty() ? QString() : Configs::toAceHost(ui->server_dns_suffix->text()).toLower();
    if (suffix.endsWith(u'.')) suffix.chop(1);
    {
        QMutexLocker lock(&ent->mutex);
        if (ent->server_dns != resolver || ent->server_dns_suffix != suffix) {
            ent->server_dns = resolver;
            ent->server_dns_suffix = suffix;
            restartNeeded |= inUse;
        }
    }
    // Written only when changed from the loaded value: deleting the profile meanwhile cleared the live pointer, and OK must not restore it.
    const auto write = [&](const ProxyBox &box, int &stored) {
        const int picked = pickedProxy(box).value_or(box.loaded);
        if (picked == box.loaded) return;
        stored = picked;
        restartNeeded |= inUse;
    };
    write(frontProxy, ent->front_proxy_id);
    write(landingProxy, ent->landing_proxy_id);
    QDialog::accept();
}

QString DialogEditGroup::get_proxy_name(int id) {
    if (id == -1) return tr("None");
    if (auto profile = Configs::dataManager->profilesRepo->GetProfile(id)) {
        auto group = Configs::dataManager->groupsRepo->GetGroup(profile->gid);
        if (group == nullptr) return tr("INVALID");
        const auto name = profile->name.trimmed().isEmpty() ? profile->outbound->DisplayTypeAndName() : profile->name;
        return "[" + group->name + "] " + name;
    }
    return tr("Missing profile (#%1)").arg(id);
}
