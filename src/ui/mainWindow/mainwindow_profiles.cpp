#include "include/ui/mainwindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHostAddress>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QModelIndex>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QScrollBar>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <ranges>

#include "3rdparty/qrcodegen.hpp"

#include "include/ui/utils/ScreenQrScanner.h"

#include "include/api/RPC.h"
#include "include/configs/DnsAddress.h"
#include "include/configs/generate.h"
#include "include/configs/sub/GroupUpdater.hpp"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/RouteProfile.h"
#include "include/engine/EditLocks.h"
#include "include/engine/EngineHost.h"
#include "include/engine/Lifecycle.h"
#include "include/engine/services/ProfileService.h"
#include "include/global/OtpPlaceholder.hpp"
#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/ui/profile/dialog_edit_profile.h"
#include "include/ui/utils/NativeFileDialog.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ProfilesTableMotion.h"
#include "include/ui/widget/json/JsonCodeEdit.h"

namespace {
    constexpr int removeListPreviewLimit = 20;

    void reportProfileDeleteRefusal(const Engine::ServiceError &error) {
        if (error.code == QLatin1String("editing")) {
            MessageBoxWarning(software_name, MainWindow::tr("One of the profiles to delete is open in an editor. Close it first."));
        } else {
            MW_show_log(error.message);
        }
    }

    // question holds %1 for the count. Without stopRunning a running profile among ids is kept.
    // After a Yes findAgain looks once more: an update or a test can have changed the profiles meanwhile.
    void confirmAndDelete(QWidget *parent, QList<int> ids, const QString &question, bool stopRunning, const std::function<QList<int>()> &findAgain = {}) {
        const auto keepRunning = [&ids, stopRunning] {
            if (stopRunning) return;
            for (const int held : Engine::Lifecycle::HeldProfileIds()) ids.removeAll(held);
        };
        keepRunning();
        if (ids.isEmpty()) return;
        if (!Configs::dataManager->settingsRepo->skip_delete_confirmation) {
            QString text = question.arg(ids.size());
            for (const auto &profile : Configs::dataManager->profilesRepo->GetProfileBatch(ids.mid(0, removeListPreviewLimit))) {
                text += "\n" + profile->outbound->DisplayTypeAndName();
            }
            if (ids.size() > removeListPreviewLimit) text += "\n...";
            if (QMessageBox::question(parent, MainWindow::tr("Confirmation"), text + HopReferenceWarning(ids)) != QMessageBox::Yes) return;
            if (findAgain) {
                const auto found = findAgain();
                const QSet<int> still(found.cbegin(), found.cend());
                ids.removeIf([&still](int id) { return !still.contains(id); });
            }
            // Another one can have started while the question was open.
            keepRunning();
        }
        if (const auto refusal = Engine::ProfileService::Delete(ids, nullptr, {.stopRunning = stopRunning})) reportProfileDeleteRefusal(*refusal);
    }

    // The profile stores no DNS server, and a full tunnel without one often leaves the client unable to resolve:
    // the .conf gets those of Remote DNS that are IP addresses, the only kind it can hold, or Google's when none is.
    QStringList exportConfDns() {
        QStringList servers;
        for (const auto &address : Configs::SplitDnsAddresses(Configs::RouteDns::Current().remote_dns)) {
            Configs::DnsAddress dns;
            if (Configs::ParseDnsAddress(address, &dns) && !QHostAddress(dns.server).isNull()) servers << dns.server;
        }
        servers.removeDuplicates();
        return servers.isEmpty() ? QStringList{"8.8.8.8", "8.8.4.4"} : servers;
    }

    QString exportFileName(QString name, bool conf) {
        static const QRegularExpression unsafe(QStringLiteral(R"([\\/:*?"<>|\x00-\x1f]+)"));
        // The WireGuard apps name the tunnel after the file, in at most 15 of these characters.
        static const QRegularExpression notTunnel(QStringLiteral("[^A-Za-z0-9_=+.-]+"));
        static const QRegularExpression leading(QStringLiteral("^[-.\\s]+"));
        name = name.replace(conf ? notTunnel : unsafe, QStringLiteral("-")).remove(leading).left(conf ? 15 : 60);
        return (name.isEmpty() ? QStringLiteral("throne") : name) + QLatin1String(conf ? ".conf" : ".json");
    }
}

void MainWindow::on_profilesTableView_doubleClicked(const QModelIndex &index) {
    if (!index.isValid() || !profilesTableModel) return;
    int id = index.data(ProfilesTableModel::ProfileIdRole).toInt();
    if (select_mode) {
        finish_select_mode(id);
        return;
    }
    auto dialog = new DialogEditProfile("", id, this);
    connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
}

void MainWindow::on_menu_add_from_input_triggered() {
    auto dialog = new DialogEditProfile("autoselector", Configs::dataManager->settingsRepo->current_group, this);
    connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
}

void MainWindow::on_menu_add_from_clipboard_triggered() {
    auto clipboard = QApplication::clipboard()->text();
    import_or_handle_deeplink(clipboard, Configs::dataManager->settingsRepo->current_group);
}

void MainWindow::on_menu_clone_triggered() {
    auto entIDs = get_now_selected_list();
    if (entIDs.isEmpty()) return;
    const int gid = Configs::dataManager->settingsRepo->current_group;

    auto btn = QMessageBox::question(this, tr("Clone"), tr("Clone %1 item(s)").arg(entIDs.count()));
    if (btn != QMessageBox::Yes) return;

    Subscription::updater()->CloneProfiles(gid, entIDs);
}

void MainWindow::refresh_pin_action() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    const auto selected = get_now_selected_list();
    const bool unpin = group != nullptr && !selected.isEmpty()
                       && std::ranges::all_of(selected, [&group](int id) { return group->IsPinned(id); });
    ui->menu_pin->setText(unpin ? tr("Unpin") : tr("Pin to top"));
}

void MainWindow::on_menu_pin_triggered() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    const auto selected = get_now_selected_list();
    if (group == nullptr || selected.isEmpty()) return;

    QList<int> unpinned;
    if (std::ranges::all_of(selected, [&group](int id) { return group->IsPinned(id); })) {
        unpinned = group->UnpinProfiles(selected);
        if (unpinned.isEmpty()) return;
    } else if (!group->PinProfiles(selected)) {
        return;
    }
    Configs::dataManager->groupsRepo->Save(group);
    refresh_proxy_list({}, true);
    // Older versions kept pins at the head of a sorted list, outside the sort; a full sort places them.
    if (!unpinned.isEmpty() && group->KeepsSorted()) Configs::ResortLater(group->id);
}

void MainWindow::on_menu_delete_repeat_triggered() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;

    // In the order shown, so the topmost row of each set of duplicates stays.
    const auto duplicates = [shown = group->DisplayedProfiles()] {
        const auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(shown);
        QList<std::shared_ptr<Configs::Profile>> uniq;
        Configs::ProfileFilter::Uniq(profiles, uniq, false);
        QSet<int> kept;
        for (const auto &profile : uniq) kept.insert(profile->id);
        QList<int> repeated;
        for (const auto &profile : profiles) {
            if (!kept.contains(profile->id)) repeated << profile->id;
        }
        return repeated;
    };
    confirmAndDelete(this, duplicates(), tr("Remove %1 item(s) ?"), true, duplicates);
}

void MainWindow::on_menu_delete_triggered() {
    auto entIDs = get_now_selected_list();
    if (entIDs.count() == 0) return;
    if (Configs::dataManager->settingsRepo->skip_delete_confirmation || QMessageBox::question(this, tr("Confirmation"), QString(tr("Remove %1 item(s) ?")).arg(entIDs.count()) + HopReferenceWarning(entIDs))==QMessageBox::StandardButton::Yes) {
        if (const auto refusal = Engine::ProfileService::Delete(entIDs, nullptr, {.stopRunning = true})) reportProfileDeleteRefusal(*refusal);
    }
}

void MainWindow::on_menu_reset_traffic_triggered() {
    auto entIDs = get_now_selected_list();
    if (entIDs.count() == 0) return;
    auto ents = Configs::dataManager->profilesRepo->GetProfileBatch(entIDs);
    if (ents.empty()) return;
    for (const auto& ent: ents) ent->ResetTraffic();
    runOnNewThread([ents] { Configs::dataManager->profilesRepo->SaveTrafficBatch(ents); });
    if (auto group = Configs::dataManager->groupsRepo->GetGroup(ents.first()->gid); group &&
        group->calculated_column_width.size() > ProfilesTableModel::ColTraffic)
        group->calculated_column_width[ProfilesTableModel::ColTraffic] = 0;
    refresh_proxy_list(entIDs);
    Configs::RepositionLater(ents, Configs::SortInput::Traffic);
}

void MainWindow::on_menu_copy_links_triggered() {
    if (ui->masterLogBrowser->hasFocus()) {
        ui->masterLogBrowser->copy();
        return;
    }
    auto entIDs = get_now_selected_list();
    QStringList links;
    auto ents = Configs::dataManager->profilesRepo->GetProfileBatch(entIDs);
    for (const auto &ent: ents) {
        if (ent->outbound->invalid) continue;
        auto link = ent->outbound->ExportToLink();
        if (link.isEmpty()) link = ent->outbound->ExportJsonLink();
        links += link;
    }
    if (links.length() == 0) return;
    QApplication::clipboard()->setText(links.join("\n"));
    MW_show_log(tr("Copied %1 item(s)").arg(links.length()));
}

void MainWindow::on_menu_copy_links_nkr_triggered() {
    auto entIDs = get_now_selected_list();
    QStringList links;
    auto ents = Configs::dataManager->profilesRepo->GetProfileBatch(entIDs);
    for (const auto &ent: ents) {
        if (!ent->outbound->invalid) links += ent->outbound->ExportJsonLink();
    }
    if (links.length() == 0) return;
    QApplication::clipboard()->setText(links.join("\n"));
    MW_show_log(tr("Copied %1 item(s)").arg(links.length()));
}

void MainWindow::on_menu_export_config_triggered() {
    auto ents = get_now_selected_list();
    if (ents.count() != 1) return;
    auto ent = Configs::dataManager->profilesRepo->GetProfile(ents.first());
    if (ent == nullptr) return;

    // Display only, so no HOTP counter step; scoped tightly, as a real connect may run in the dialog's event loop.
    const auto result = [&ent] {
        const Configs::ScopedOtpSuppression otpSuppression;
        return Configs::BuildSingBoxConfig(ent);
    }();
    if (!result->error.isEmpty()) {
        MessageBoxWarning("Build config error", result->error);
        return;
    }
    // Taken from one build: the sing-box <-> Xray bridge ports and credentials are generated per build.
    QStringList xrayConfigs = result->xrayFullConfigs;
    if (!result->xrayConfig.isEmpty()) xrayConfigs.prepend(QJsonObject2QString(result->xrayConfig, false));

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Export Config"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *tabs = new QTabWidget(&dialog);
    const auto addConfigTab = [tabs](const QString &name, const QString &config) {
        auto *view = new JsonEdit::JsonCodeEdit(tabs);
        view->setReadOnly(true);
        view->setPlainText(config);
        tabs->addTab(view, name);
    };
    addConfigTab("sing-box", QJsonObject2QString(result->coreConfig, false));
    for (int i = 0; i < xrayConfigs.size(); i++) {
        addConfigTab(xrayConfigs.size() == 1 ? QString("Xray") : QString("Xray %1").arg(i + 1), xrayConfigs[i]);
    }
    int confTab = -1;
    if (const auto *wireguard = ent->Wireguard()) {
        auto *view = new QPlainTextEdit(wireguard->ExportToConf(exportConfDns()), tabs);
        view->setReadOnly(true);
        view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        confTab = tabs->addTab(view, wireguard->enable_amnezia ? "AmneziaWG" : "WireGuard");
    }
    layout->addWidget(tabs, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Close, &dialog);
    const QString copyText = tr("Copy");
    const QString copiedText = tr("Copied");
    auto *copy = buttons->addButton(copyText, QDialogButtonBox::ActionRole);
    buttons->button(QDialogButtonBox::Close)->setDefault(true);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(copy, &QPushButton::clicked, &dialog, [=] {
        QApplication::clipboard()->setText(static_cast<QPlainTextEdit *>(tabs->currentWidget())->toPlainText());
        copy->setText(copiedText);
        QTimer::singleShot(1500, copy, [=] { copy->setText(copyText); });
    });
    connect(buttons->button(QDialogButtonBox::Save), &QPushButton::clicked, &dialog, [&dialog, tabs, confTab, name = ent->outbound->name] {
        const bool conf = tabs->currentIndex() == confTab;
        const auto data = static_cast<QPlainTextEdit *>(tabs->currentWidget())->toPlainText().toUtf8();
        const auto path = NativeFileDialog::getSaveFileName(&dialog, dialog.windowTitle(), QDir::home().absoluteFilePath(exportFileName(name, conf)),
                                                            conf ? "WireGuard (*.conf)" : "JSON (*.json)");
        if (path.isEmpty()) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), tr("Cannot write to: %1").arg(QDir::toNativeSeparators(path)));
        }
    });

    dialog.resize(QSize(900, 600).boundedTo(dialog.screen()->availableGeometry().size()));
    dialog.exec();
}

void MainWindow::display_qr_link(bool nkrFormat) {
    auto ents = get_now_selected_list();
    if (ents.count() != 1) return;

    class W : public QDialog {
    public:
        QLabel *l = nullptr;
        QCheckBox *cb = nullptr;
        QPlainTextEdit *l2 = nullptr;
        QImage im;
        QString link;
        QString link_deep;

        void show_qr(const QSize &size) const {
            auto side = size.height() - 20 - l2->size().height() - cb->size().height();
            l->setPixmap(QPixmap::fromImage(im.scaled(side, side, Qt::KeepAspectRatio, Qt::FastTransformation),
                                            Qt::MonoOnly));
            l->resize(side, side);
        }

        void refresh(bool is_deep) {
            auto link_display = is_deep ? link_deep : link;
            l2->setPlainText(link_display);
            constexpr qint32 qr_padding = 2;
            try {
                qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(link_display.toUtf8().data(), qrcodegen::QrCode::Ecc::MEDIUM);
                qint32 sz = qr.getSize();
                im = QImage(sz + qr_padding * 2, sz + qr_padding * 2, QImage::Format_RGB32);
                QRgb black = qRgb(0, 0, 0);
                QRgb white = qRgb(255, 255, 255);
                im.fill(white);
                for (int y = 0; y < sz; y++)
                    for (int x = 0; x < sz; x++)
                        if (qr.getModule(x, y))
                            im.setPixel(x + qr_padding, y + qr_padding, black);
                show_qr(size());
            } catch (const std::exception &ex) {
                QMessageBox::warning(nullptr, "error", ex.what());
            }
        }

        W(const QString &link_, const QString &link_deep_, bool showDeep) {
            link = link_;
            link_deep = link_deep_;
            setLayout(new QVBoxLayout);
            setMinimumSize(256, 256);
            QSizePolicy sizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            sizePolicy.setHeightForWidth(true);
            setSizePolicy(sizePolicy);
            l = new QLabel();
            l->setMinimumSize(256, 256);
            l->setMargin(6);
            l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            l->setScaledContents(true);
            layout()->addWidget(l);
            cb = new QCheckBox;
            cb->setText(MainWindow::tr("Deep link"));
            // Set before wiring toggled, so refresh() below draws it just once.
            cb->setChecked(showDeep);
            layout()->addWidget(cb);
            l2 = new QPlainTextEdit();
            l2->setReadOnly(true);
            layout()->addWidget(l2);
            connect(cb, &QCheckBox::toggled, this, &W::refresh);
            refresh(showDeep);
        }

        void resizeEvent(QResizeEvent *resizeEvent) override {
            show_qr(resizeEvent->size());
        }
    };

    auto ent = Configs::dataManager->profilesRepo->GetProfile(ents.first());
    if (ent == nullptr) return;
    if (ent->outbound->invalid) {
        MessageBoxWarning(ent->outbound->DisplayTypeAndName(),
                          QCoreApplication::translate("Validation", "Unsupported profile type \"%1\".").arg(ent->type));
        return;
    }
    auto link = ent->outbound->ExportToLink();
    auto link_deep = ent->outbound->ExportJsonLink();
    auto w = new W(link, link_deep, nkrFormat || link.isEmpty());
    w->setWindowTitle(ent->outbound->DisplayTypeAndName());
    w->exec();
    w->deleteLater();
}

void MainWindow::on_menu_scan_qr_triggered() {
    const int gid = Configs::dataManager->settingsRepo->current_group;
    bool captured = false;
    const auto texts = ScreenQr::ScanScreens(this, captured);

    if (!captured) {
        MessageBoxInfo(software_name, tr("Unable to capture screen"));
        return;
    }
    if (texts.isEmpty()) {
        MessageBoxInfo(software_name, tr("QR Code not found"));
        return;
    }
    for (const QString &text : texts) {
        MW_show_log("QR Code Result:\n" + text);
        import_or_handle_deeplink(text, gid);
    }
}

void MainWindow::on_menu_clear_test_result_triggered() {
    clear_test_results(Configs::dataManager->groupsRepo->CurrentGroup()->Profiles());
}

int MainWindow::clear_test_results(const QList<int> &profileIds) {
    return Engine::host()->clearTestResults(profileIds);
}

void MainWindow::on_menu_select_all_triggered() {
    if (ui->masterLogBrowser->hasFocus()) {
        ui->masterLogBrowser->selectAll();
        return;
    }
    ui->profilesTableView->selectAll();
}

void MainWindow::on_menu_update_subscription_triggered() {
    auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr || group->url.isEmpty()) return;
    Subscription::updater()->RefreshGroup(group->id, Subscription::GroupUpdater::Surface::Diff);
}

void MainWindow::on_menu_remove_unavailable_triggered() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;
    const auto unavailable = [ids = group->Profiles()] { return Configs::dataManager->profilesRepo->UnavailableAmong(ids); };
    confirmAndDelete(this, unavailable(), tr("Remove %1 Unavailable item(s) ?"), false, unavailable);
}

void MainWindow::on_menu_remove_invalid_triggered() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;
    runOnNewThread([this, ids = group->Profiles()] {
        auto checks = Configs::CheckProfiles(ids, true);
        QList<int> invalid;
        for (const int id : ids) {
            if (checks.invalid.remove(id)) invalid << id;
        }
        runOnUiThread([this, invalid, answered = checks.unanswered.isEmpty()] {
            if (answered) confirmAndDelete(this, invalid, tr("Remove %1 Invalid item(s) ?"), true);
            else MessageBoxWarning(software_name, QObject::tr("Skipped removing invalid profiles: the core is unreachable."));
        });
    });
}

void MainWindow::on_menu_remove_insecure_triggered() {
    const auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;
    const auto findInsecure = [ids = group->Profiles()] {
        QList<int> insecure;
        for (const auto &profile : Configs::dataManager->profilesRepo->GetProfileBatch(ids)) {
            if (profile->outbound != nullptr && profile->outbound->EffectiveSecurity().isInsecure()) insecure << profile->id;
        }
        return insecure;
    };
    const auto insecure = findInsecure();
    if (insecure.isEmpty()) {
        QMessageBox::information(this, tr("Remove insecure profiles"), tr("No insecure profiles found."));
        return;
    }
    confirmAndDelete(this, insecure, tr("Remove %1 insecure profile(s)?"), true, findInsecure);
}

void MainWindow::resolve_profile_domains(const QList<std::shared_ptr<Configs::Profile>> &profiles, const std::function<void()> &onFinished) {
    QList<std::shared_ptr<Configs::Profile>> pending;
    QStringList domains;
    for (const auto &profile : profiles) {
        if (!Configs::EndpointOverrideBlocker(profile).isEmpty()) continue;
        const auto address = profile->outbound->GetAddress();
        if (address.isEmpty() || IsIpAddress(address)) continue;
        pending << profile;
        domains << address;
    }
    domains.removeDuplicates();
    if (pending.isEmpty()) {
        onFinished();
        return;
    }
    const auto probe = Configs::BuildTestConfig({});
    if (!probe->error.isEmpty()) {
        MW_show_log(tr("Failed to resolve domains: %1").arg(probe->error));
        onFinished();
        return;
    }
    const auto config = QJsonObject2QString(probe->coreConfig, false);

    QPointer<MainWindow> self(this);
    runOnNewThread([self, pending, domains, config, onFinished] {
        bool rpcOK = false;
        QString coreError;
        const auto reply = API::defaultClient->ResolveDomains(&rpcOK, domains, config, &coreError);
        runOnUiThread([self, pending, rpcOK, coreError, reply, onFinished] {
            if (self == nullptr) return;
            QHash<QString, QString> resolved;
            if (!rpcOK) {
                MW_show_log(tr("Failed to resolve domains: %1").arg(coreError.isEmpty() ? tr("the core did not answer") : coreError));
            }
            for (const auto &result : reply.results) {
                const auto domain = QString::fromStdString(result.domain.value_or(""));
                if (!result.addresses.empty()) {
                    resolved.insert(domain, QString::fromStdString(result.addresses.front()));
                } else {
                    MW_show_log(tr("Failed to resolve %1: %2").arg(domain, QString::fromStdString(result.error.value_or(""))));
                }
            }
            QList<std::shared_ptr<Configs::Profile>> changed;
            for (const auto &profile : pending) {
                const auto address = resolved.value(profile->outbound->GetAddress());
                if (address.isEmpty()) continue;
                // The editor would overwrite the change with its own copy on OK.
                if (Engine::IsBeingEdited(Engine::EditTarget::Profile, profile->id)) {
                    MW_show_log(tr("\"%1\" is open in an editor; close it and try again.").arg(profile->outbound->name));
                    continue;
                }
                Configs::ReplaceServer(*profile, address, 0);
                changed << profile;
            }
            if (!changed.isEmpty()) Engine::ProfileService::Save(changed);
            onFinished();
        });
    });
}

// The two resolve commands share one run at a time.
static bool resolvingDomains = false;

static bool mayResolveDomains() {
    if (resolvingDomains) MW_show_log(MainWindow::tr("Domains are already being resolved; try again when that finishes."));
    return !resolvingDomains;
}

void MainWindow::on_menu_resolve_selected_triggered() {
    auto profiles = get_now_selected_list();
    if (profiles.isEmpty() || !mayResolveDomains()) return;
    resolvingDomains = true;

    auto ents = Configs::dataManager->profilesRepo->GetProfileBatch(profiles);
    resolve_profile_domains(ents, [] { resolvingDomains = false; });
}

void MainWindow::on_menu_resolve_domain_triggered() {
    auto currGroup = Configs::dataManager->groupsRepo->GetGroup(Configs::dataManager->settingsRepo->current_group);
    if (currGroup == nullptr) return;

    auto profiles = currGroup->Profiles();
    if (profiles.isEmpty() || !mayResolveDomains()) return;

    if (QMessageBox::question(this,
                              tr("Confirmation"),
                              tr("Replace domain server addresses with their resolved IPs?")) != QMessageBox::StandardButton::Yes) {
        return;
    }
    resolvingDomains = true;

    resolve_profile_domains(Configs::dataManager->profilesRepo->GetProfileBatch(profiles), [] { resolvingDomains = false; });
}

void MainWindow::on_profilesTableView_customContextMenuRequested(const QPoint &pos) {
    showProfilesContextMenu(pos);
}

QList<int> MainWindow::get_now_selected_list() {
    QList<int> list;
    if (!profilesTableModel) return list;
    QModelIndexList indices = ui->profilesTableView->selectionModel()->selectedRows(0);
    for (const QModelIndex &idx : indices) {
        list << idx.data(ProfilesTableModel::ProfileIdRole).toInt();
    }
    return list;
}

void MainWindow::saveProfileFocusState() {
    auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr) return;

    if (!profilesTableModel) return;

    // hasFocus() is false while the header's filter fields hold the caret.
    m_profilesTableHadFocus = ui->profilesTableView->hasFocus();
    m_profilesScrollValue = ui->profilesTableView->verticalScrollBar()->value();

    QModelIndexList indices = ui->profilesTableView->selectionModel()->selectedRows(0);
    group->selectedProfilesIdIdxPairs.clear();

    for (const QModelIndex &idx : indices) {
        group->selectedProfilesIdIdxPairs << std::make_pair(idx.data(ProfilesTableModel::ProfileIdRole).toInt(), idx.row());
    }
}

void MainWindow::restoreProfileFocusState(RefreshAnchor anchor) {
    auto group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr || !profilesTableModel) return;

    auto *view = ui->profilesTableView;
    // show_group() skips the save and restores scroll itself from scroll_last_profile.
    const bool restoreViewport = !Configs::dataManager->settingsRepo->refreshing_group;

    if (restoreViewport && m_profilesTableHadFocus) view->setFocus();

    QList<int> newIndexes;
    for (auto &id: group->selectedProfilesIdIdxPairs | std::views::keys) {
        if (auto sourceRow = profilesTableModel->indexOfProfile(id); sourceRow != -1) {
            if (auto newIdx = profilesFilterModel->toProxyRow(sourceRow); newIdx != -1) newIndexes << newIdx;
        }
    }

    if (!newIndexes.isEmpty()) {
        selectProfileRows(newIndexes);
    } else if (anchor == RefreshAnchor::Removal && !group->selectedProfilesIdIdxPairs.isEmpty()) {
        // Rows arrive in selection order, so the topmost one is the smallest, not the first.
        int desiredIndex = std::ranges::min(group->selectedProfilesIdIdxPairs | std::views::values);
        desiredIndex = std::min(desiredIndex, profilesFilterModel->rowCount() - 1);
        if (desiredIndex >= 0) selectProfileRows({desiredIndex});
    }

    if (restoreViewport) view->verticalScrollBar()->setValue(m_profilesScrollValue);
}

void MainWindow::selectProfileRows(const QList<int> &rows) {
    if (rows.isEmpty() || !profilesFilterModel) return;

    auto *view = ui->profilesTableView;
    // setCurrentIndex() scrolls the current row into sight unless autoScroll is off.
    const bool autoScroll = view->hasAutoScroll();
    view->setAutoScroll(false);

    // One range per run of adjacent rows: selectedRows() is quadratic in the number of ranges.
    auto sorted = rows;
    std::ranges::sort(sorted);
    const int lastColumn = profilesFilterModel->columnCount() - 1;
    QItemSelection selection;
    for (qsizetype first = 0; first < sorted.size();) {
        qsizetype last = first;
        while (last + 1 < sorted.size() && sorted[last + 1] <= sorted[last] + 1) ++last;
        selection.select(profilesFilterModel->index(sorted[first], 0), profilesFilterModel->index(sorted[last], lastColumn));
        first = last + 1;
    }
    view->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    view->selectionModel()->setCurrentIndex(profilesFilterModel->index(rows.first(), 0), QItemSelectionModel::NoUpdate);

    view->setAutoScroll(autoScroll);
}

void MainWindow::focusProfilesTable(bool selectFirst) {
    auto *view = ui->profilesTableView;
    view->setFocus();
    if (!selectFirst || !profilesFilterModel || profilesFilterModel->rowCount() == 0) return;
    selectProfileRows({0});
    view->scrollToTop();
}

void MainWindow::selectProfileToStart() {
    auto *view = ui->profilesTableView;
    if (!profilesFilterModel || profilesFilterModel->rowCount() == 0 || view->selectionModel()->hasSelection()) return;
    const int row = profilesFilterModel->toProxyRow(profilesTableModel->indexOfProfile(get_profile_to_start()));
    selectProfileRows({std::max(row, 0)});
    view->scrollTo(view->currentIndex());
}

void MainWindow::show_running_profile() {
    const auto running = runningSnapshot();
    if (running == nullptr) return;
    show_profile(running->id);
}

void MainWindow::show_profile(int profileId) {
    const auto stored = Configs::dataManager->profilesRepo->GetProfile(profileId);
    if (stored == nullptr) return;
    const int gid = stored->gid;
    if (!Configs::dataManager->groupsRepo->GetGroupsTabOrder().contains(gid)) return;
    if (gid != Configs::dataManager->settingsRepo->current_group) ui->tabWidget->setCurrentIndex(groupId2TabIndex(gid));
    // show_group() queues its scroll restore; this has to land after it.
    QTimer::singleShot(0, this, [this, id = profileId] {
        if (!profilesTableModel || !profilesFilterModel) return;
        const int source = profilesTableModel->indexOfProfile(id);
        if (source < 0) return;
        if (profilesFilterModel->toProxyRow(source) < 0 && profileFilterButton != nullptr && profileFilterButton->isChecked()) {
            profileFilterButton->setChecked(false);
            m_filterRefreshDebounce->stop();
            applyProfileFilters();
        }
        const int row = profilesFilterModel->toProxyRow(source);
        if (row < 0) return;
        auto *view = ui->profilesTableView;
        selectProfileRows({row});
        const int top = view->rowViewportPosition(row);
        if (top < 0 || top + view->rowHeight(row) > view->viewport()->height()) {
            view->scrollTo(profilesFilterModel->index(row, 0), QAbstractItemView::PositionAtCenter);
        }
        view->setFocus();
        view->motion()->locate(id);
    });
}
