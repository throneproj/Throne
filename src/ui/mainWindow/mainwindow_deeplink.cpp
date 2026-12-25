#include "include/ui/mainwindow.h"

#include <algorithm>
#include <utility>

#include <QBuffer>
#include <QFileInfo>
#include <QImageReader>
#include <QInputDialog>
#include <QMessageBox>
#include <QStringConverter>
#include <QTimer>
#include <QUrl>

#include "3rdparty/QrDecoder.h"
#include "include/api/remote/Server.hpp"
#include "include/configs/sub/GroupUpdater.hpp"
#include "include/configs/sub/RouteUpdater.hpp"
#include "include/database/GroupsRepo.h"
#include "include/database/SettingsSchema.h"
#include "include/engine/EditLocks.h"
#include "include/engine/EngineEvents.h"
#include "include/engine/EngineHost.h"
#include "include/engine/ThreadCheck.h"
#include "include/engine/app/ExitController.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/services/ImportService.h"
#include "include/engine/services/RouteService.h"
#include "include/global/Logger.hpp"
#include "include/global/PeriodicRunner.hpp"
#include "include/sys/AutoRun.hpp"
#include "include/sys/KillSwitch.hpp"
#include "include/ui/mainWindow/MainWindowInternal.h"
#include "include/ui/setting/Icon.hpp"
#include "include/ui/setting/dialog_manage_routes.h"
#include "include/ui/utils/ProfilesTableModel.h"

namespace {

constexpr qint64 kMaxImportFileSize = 50 * 1024 * 1024;

// A BOM is dropped here: Qt's json parser rejects it.
bool decodeImportedText(const QByteArray &bytes, QString &out) {
    if (const auto encoding = QStringConverter::encodingForData(bytes)) {
        QStringDecoder decoder(*encoding);
        out = decoder(bytes);
        return !decoder.hasError();
    }

    const qsizetype sample = std::min<qsizetype>(bytes.size(), 8192);
    qsizetype control = 0;
    for (qsizetype i = 0; i < sample; i++) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c == 0) return false;
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\v' && c != '\f' && c != 0x1B) control++;
    }
    if (control * 20 > sample) return false;

    out = QString::fromUtf8(bytes);
    return true;
}

// Several lines are a document, unless they are one routing profile link that a mail program broke.
bool isOneLink(const QString &text) {
    return !text.contains('\n') || (text.startsWith("throne://route/", Qt::CaseInsensitive) && text.count("://") == 1);
}

bool importTargetAccepted(int gid, const QString &title = software_name) {
    const auto refusal = Engine::ImportService::CheckTarget(gid);
    if (refusal) MessageBoxWarning(title, ImportTargetRefusalText(*refusal));
    return !refusal;
}

// Main thread. Waits for an open editor to close: without its first download the added profile has no rules.
void commitRemoteRouteUpdate(const std::shared_ptr<Configs::RouteProfile> &original, const std::shared_ptr<Configs::RouteProfile> &fetched) {
    if (Engine::IsBeingEdited(Engine::EditTarget::Routes, fetched->id)) {
        QTimer::singleShot(1000, qApp, [original, fetched] { commitRemoteRouteUpdate(original, fetched); });
        return;
    }
    const QString error = RouteUpdate::CommitFetched(original, fetched);
    if (error.isEmpty()) Engine::EngineEvents::RoutesChanged();
    else MW_show_log(QObject::tr("Remote routing profile %1 failed: %2").arg(fetched->remoteURL, error));
}

} // namespace

void MainWindow::importFromFiles(const QStringList &paths, int gid)
{
    QList<Subscription::ImportFile> payloads;
    QStringList problems;

    for (const QString &path : paths) {
        const QFileInfo info(path);
        const auto name = info.fileName();
        auto file = QFile(path);
        if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
            problems << tr("%1: cannot be opened").arg(name);
            continue;
        }
        if (file.size() > kMaxImportFileSize) {
            file.close();
            problems << tr("%1: larger than 50 MB, skipped").arg(name);
            continue;
        }
        const auto bytes = file.readAll();
        file.close();

        QBuffer buffer;
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        reader.setDecideFormatFromContent(true);
        if (reader.canRead()) {
            const auto image = reader.read();
            const QVector<QString> texts = image.isNull()
                                               ? QVector<QString>{}
                                               : QrDecoder().decode(image.convertToFormat(QImage::Format_Grayscale8));
            if (texts.isEmpty()) {
                problems << tr("%1: no QR code found").arg(name);
                continue;
            }
            // An image's file name is usually a camera or screenshot name, so QR payloads go unnamed.
            for (const QString &text : texts) {
                MW_show_log("QR Code Result:\n" + text);
                payloads << Subscription::ImportFile{text.trimmed(), {}};
            }
            continue;
        }

        QString text;
        if (!decodeImportedText(bytes, text) || text.trimmed().isEmpty()) {
            problems << tr("%1: not a readable config file").arg(name);
            continue;
        }
        payloads << Subscription::ImportFile{text.trimmed(), info.completeBaseName()};
    }

    for (const QString &problem : problems) MW_show_log(problem);

    QList<Subscription::ImportFile> batch;
    for (const auto &payload : payloads) {
        const auto &text = payload.text;
        const bool link = isOneLink(text) && (text.startsWith("http://") || text.startsWith("https://") || text.startsWith("throne://") ||
                                              !Subscription::UnwrapSubscriptionLink(text).none());
        if (link) import_or_handle_deeplink(text, gid);
        else batch << payload;
    }
    if (!batch.isEmpty() && importTargetAccepted(gid)) Subscription::updater()->ImportFiles(gid, batch);

    if (payloads.isEmpty() && !problems.isEmpty()) {
        MessageBoxWarning(software_name, tr("Nothing could be imported:") + "\n" + problems.join("\n"));
    }
}

void MainWindow::handle_deeplink_impl(const QString &url, int gid) {
    const QUrl u(url);
    // QUrl lowercases the host, so "throne://AddSub/" arrives with host "addsub".
    const QString cmd = u.host();

    if (cmd.compare("add", Qt::CaseInsensitive) == 0) {
        import_text(url, gid);
        return;
    }

    if (cmd.compare("remoteroute", Qt::CaseInsensitive) == 0) {
        handle_add_remote_routes(url);
        return;
    }

    // From the raw link: QUrl splits a plain subscription URL's own query off the path.
    if (cmd.compare("addsub", Qt::CaseInsensitive) == 0) {
        const auto wrapped = Subscription::UnwrapSubscriptionLink(url);
        if (!wrapped.refusal.isEmpty()) {
            MessageBoxWarning(tr("Add subscription"), wrapped.refusal);
            return;
        }
        handle_addsub(wrapped.url, wrapped.name);
        return;
    }

    QString base64 = u.path();
    if (base64.startsWith('/')) {
        base64 = base64.mid(1);
    }
    else {
        return;
    }

    if (cmd.compare("route", Qt::CaseInsensitive) == 0) {
        handle_import_route(base64, gid);
        return;
    }

    MW_show_log(tr("Ignored deep link with unknown command: %1").arg(cmd));
}

void MainWindow::handle_import_route(const QString &url, int gid) {
    QString fatal, warnings;
    bool wasOldArray = false;
    int newEndpoints = 0;
    auto profile = Configs::RouteProfile::FromShareInput(url, &fatal, &warnings, &wasOldArray, -1, &newEndpoints);
    if (!profile) {
        MessageBoxWarning(tr("Import routing profile"), tr("The link could not be parsed:\n") + fatal);
        return;
    }
    const auto name = profile->name.trimmed().isEmpty() ? tr("Imported profile") : profile->name;

    ActivateWindow(this);
    if (newEndpoints > 0 && !importTargetAccepted(gid, tr("Import routing profile"))) return;

    auto prompt = tr("Add this routing profile?\n\nName: %1").arg(name);
    if (const auto dns = profile->ActiveDns()) prompt += "\n\n" + DialogManageRoutes::DnsNote(*dns);
    if (newEndpoints > 0) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        prompt += "\n\n" + tr("Its endpoints will be added as %n new profile(s) to the group \"%1\".", nullptr, newEndpoints)
                               .arg(group != nullptr ? group->name : QString());
    }
    if (!warnings.isEmpty()) prompt += "\n\n" + tr("Note:") + "\n" + warnings.trimmed();
    QMessageBox box(QMessageBox::Question, tr("Import routing profile"), prompt, QMessageBox::Yes | QMessageBox::No, GetMessageBoxParent());
    // The name and the notes come from the link: AutoText would render a tag-like one as HTML.
    box.setTextFormat(Qt::PlainText);
    if (box.exec() != QMessageBox::Yes) return;

    if (newEndpoints > 0) {
        // The API can delete the group while the question is open.
        if (!importTargetAccepted(gid, tr("Import routing profile"))) return;
        profile = Configs::RouteProfile::FromShareInput(url, &fatal, &warnings, &wasOldArray, gid);
    }
    if (profile == nullptr) return;
    profile->name = name;
    if (const auto error = Engine::RouteService::Add(profile)) MessageBoxWarning(tr("Import routing profile"), SaveRefusalText(*error));
    // FromShareInput adds the endpoint profiles itself, so no ProfilesChanged refreshes the list.
    if (newEndpoints > 0) refresh_proxy_list({}, true);
}

void MainWindow::handle_add_remote_routes(const QString &url) {
    bool wasRemoteRouteLink = false;
    QString error;
    auto profiles = Configs::RouteProfile::FromRemoteRoutesLink(url, &wasRemoteRouteLink, &error);
    if (profiles.isEmpty()) {
        MessageBoxWarning(tr("Add remote routing profiles"),
                          error.isEmpty() ? tr("The link did not contain any valid remote routing profiles.") : error);
        return;
    }

    ActivateWindow(this);

    QString prompt = tr("Add these remote routing profiles?") + "\n";
    for (int i = 0; i < profiles.size(); ++i) {
        prompt += QString("\n%1. %2")
                      .arg(i + 1)
                      .arg(profiles[i]->remoteURL);
    }
    bool autoUpdate = true;
    if (MessageBoxCheck(tr("Add remote routing profiles"), prompt, tr("Auto update"), autoUpdate) != QMessageBox::Ok) {
        return;
    }

    struct Download {
        std::shared_ptr<Configs::RouteProfile> added;
        std::shared_ptr<Configs::RouteProfile> copy;
    };
    QList<Download> downloads;
    for (auto &profile : profiles) {
        profile->autoUpdate = autoUpdate;
        if (const auto error = Engine::RouteService::Add(profile)) {
            MW_show_log(QObject::tr("Remote routing profile %1 failed: %2").arg(profile->remoteURL, error->message));
            continue;
        }
        // The added profile is live, so the worker fetches into a copy.
        downloads << Download{profile, std::make_shared<Configs::RouteProfile>(*profile)};
    }
    if (downloads.isEmpty()) return;

    runOnNewThread([downloads] {
        int ok = 0;
        for (const auto &download : downloads) {
            const auto &p = download.copy;
            QString warnings;
            const QString err = RouteUpdate::UpdateProfile(p, &warnings);
            if (err.isEmpty()) {
                ok++;
                if (!warnings.isEmpty()) MW_show_log(p->name + ": " + warnings);
                runOnUiThread([download] { commitRemoteRouteUpdate(download.added, download.copy); });
            } else {
                MW_show_log(QObject::tr("Remote routing profile %1 failed: %2").arg(p->remoteURL, err));
            }
        }
        MW_show_log(QObject::tr("Added remote routing profiles: %1 of %2 fetched").arg(ok).arg(downloads.size()));
    });
}

void MainWindow::handle_addsub(const QString &url, const QString &name) {
    if (url.isEmpty()) {
        MessageBoxWarning(tr("Add subscription"), tr("The link did not contain a subscription URL."));
        return;
    }

    ActivateWindow(this);

    const QString groupName = FIRST_OR_SECOND(name, QUrl(url).host());
    const auto prompt = tr("Add this subscription?\n\nName: %1\nURL: %2")
                            .arg(groupName, url);
    bool autoUpdate = true;
    if (MessageBoxCheck(tr("Add subscription"), prompt, tr("Auto update"), autoUpdate) != QMessageBox::Ok) {
        return;
    }

    Subscription::updater()->SubscribeUrl(url, groupName, autoUpdate);
}

void MainWindow::import_or_handle_deeplink(const QString &text, int gid) {
    if (const QString trimmed = text.trimmed(); trimmed.startsWith("throne://") && isOneLink(trimmed)) {
        handle_deeplink_impl(trimmed, gid);
        return;
    }
    import_text(text, gid);
}

void MainWindow::import_text(const QString &text, int gid) {
    const auto content = text.trimmed();
    // Another app's subscription link (happ://add/..., *://install-config?url=...) is added like throne://addsub.
    if (const auto wrapped = Subscription::UnwrapSubscriptionLink(content); !wrapped.none()) {
        if (!wrapped.refusal.isEmpty()) {
            MessageBoxWarning(tr("Add subscription"), wrapped.refusal);
            return;
        }
        handle_addsub(wrapped.url, wrapped.name);
        return;
    }
    if ((content.startsWith("http://") || content.startsWith("https://")) && isOneLink(content)) {
        const QStringList items{
            QObject::tr("Add profiles to this group"),
            QObject::tr("Create new subscription group"),
            QObject::tr("Import HTTP proxy profile"),
        };
        bool ok = false;
        const auto choice = QInputDialog::getItem(nullptr, QObject::tr("URL detected"),
                                                  QObject::tr("%1\nHow to update?").arg(content), items, 0, false, &ok);
        if (!ok) return;
        switch (items.indexOf(choice)) {
            case 0:
                if (importTargetAccepted(gid)) Subscription::updater()->ImportUrl(gid, content);
                return;
            case 1:
                Subscription::updater()->SubscribeUrl(content);
                return;
            default:
                break;
        }
    }
    if (importTargetAccepted(gid)) Subscription::updater()->ImportText(gid, content);
}

void MainWindow::applySettingsUi(quint32 effects) {
    namespace Schema = Configs::SettingsSchema;
    const auto has = [effects](quint32 bit) { return (effects & bit) != 0; };
    const auto &settings = Configs::dataManager->settingsRepo;
    if (has(Schema::UiLogFilter)) updateLogFilterFields();
    if (has(Schema::UiTrafficStats)) {
        ui->actionTraffic_Stats->setVisible(!settings->disable_traffic_aggregation);
        refresh_traffic_graph_settings();
    }
    if (has(Schema::UiDashboard)) ui->menu_open_dashboard->setVisible(settings->core_box_api_port > 0);
    if (has(Schema::UiTrayIcon)) {
        Icon::InvalidateTrayIconCache();
        icon_status.reset();
    }
    if (has(Schema::UiLogLines)) {
        trimLogLines();
        rebuildLogView();
    }
    if (has(Schema::UiLogFont)) applyLogBrowserFont();
    if (has(Schema::UiTray)) tray->setVisible(!settings->disable_tray);
    if (has(Schema::UiProfileList)) {
        if (auto group = Configs::dataManager->groupsRepo->CurrentGroup();
            group && group->calculated_column_width.size() > ProfilesTableModel::ColType)
            group->calculated_column_width[ProfilesTableModel::ColType] = 0;
        // Both settings feed the security a Type sort reads.
        for (const int gid : Configs::dataManager->groupsRepo->GetAllGroupIds()) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            if (group != nullptr && ProfilesTableModel::columnOfSort(*group) == ProfilesTableModel::ColType) {
                Configs::ResortLater(gid);
            }
        }
        refresh_proxy_list({}, true);
    }
    if (has(Schema::UiShortcuts)) loadShortcuts();
    if (has(Schema::UiProfileLook)) ui->profilesTableView->applyLook();
}

void MainWindow::refreshTrayIcon() {
    Icon::InvalidateTrayIconCache();
    icon_status.reset();
    refresh_status();
}

void MainWindow::dialog_message_impl(MwMessage cmd, const QStringList &) {
    ENGINE_CHECK_MAIN_THREAD();
    switch (cmd) {
    case MwMessage::RestartProgram:
        exitController()->requestExit(ExitReason::Restart, false);
        break;
    case MwMessage::Raise:
        ActivateWindow(this);
        break;
    }
}
