#include "include/ui/mainwindow.h"
#include "NkrVersion.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>
#include <array>
#include <optional>

#include "include/api/RPC.h"
#include "include/api/remote/Server.hpp"
#include "include/configs/generate.h"
#include "include/engine/EditLocks.h"
#include "include/engine/EngineHost.h"
#include "include/engine/Lifecycle.h"
#include "include/engine/ThreadCheck.h"
#include "include/engine/app/Bootstrap.h"
#include "include/engine/app/ExitController.h"
#include "include/engine/connection/ConnectionManager.h"
#include "include/engine/services/Dashboard.h"
#include "include/engine/services/RouteService.h"
#include "include/engine/supervisor/CoreSupervisor.h"
#include "include/global/Configs.hpp"
#include "include/global/HTTPRequestHelper.hpp"
#include "include/global/LocalNetwork.hpp"
#include "include/global/Logger.hpp"
#include "include/scanner/ScanManager.h"
#include "include/sys/HostPresence.hpp"
#include "include/sys/KillSwitch.hpp"
#include "include/sys/SystemProxy.hpp"
#include "include/ui/mainWindow/MainWindowInternal.h"

#include "include/ui/app/dialog_update.h"
#include "include/ui/group/dialog_manage_groups.h"
#include "include/ui/setting/dialog_basic_settings.h"
#include "include/ui/setting/dialog_integration.h"
#include "include/ui/setting/dialog_manage_routes.h"
#include "include/ui/setting/dialog_otp_manager.h"
#include "include/ui/setting/dialog_preset_settings.h"
#include "include/ui/setting/dialog_vpn_settings.h"
#include "include/ui/setting/RawRouteItem.h"
#include "include/ui/setting/RouteItem.h"
#include "include/database/RoutesRepo.h"

#ifdef Q_OS_WIN
#include "3rdparty/WinCommander.hpp"
#include "include/sys/CoreElevation.hpp"
#include "include/sys/windows/guihelper.h"
#endif

void MainWindow::on_menu_basic_settings_triggered() {
    USE_DIALOG(DialogBasicSettings)
}

void MainWindow::on_menu_manage_groups_triggered() {
    USE_DIALOG(DialogManageGroups)
}

void MainWindow::on_menu_routing_settings_triggered() {
    if (dialog_is_using) return;
    setDialogInUse(true);
    auto dialog = new DialogManageRoutes(this);
    connect(dialog, &QDialog::finished, this, [=,this] {
        dialog->deleteLater();
        setDialogInUse(false);
    });
    dialog->show();
}

void MainWindow::openRouteProfileEditor(int routeId) {
    // Also keeps the routing dialog from saving its stale copy over this edit.
    if (dialog_is_using) return;
    const auto profile = Configs::dataManager->routesRepo->GetRouteProfile(routeId);
    if (profile == nullptr) return;
    setDialogInUse(true);

    const auto onSaved = [](const std::shared_ptr<Configs::RouteProfile>& chain) {
        if (const auto error = Engine::RouteService::Save(chain))
            MessageBoxWarning(software_name, SaveRefusalText(*error, QObject::tr("The routing profile no longer exists.")));
    };
    QDialog* editor;
    if (profile->isRaw) {
        auto* raw = new RawRouteItem(this, profile);
        connect(raw, &RawRouteItem::settingsChanged, this, onSaved);
        editor = raw;
    } else {
        auto* item = new RouteItem(this, profile);
        connect(item, &RouteItem::settingsChanged, this, onSaved);
        editor = item;
    }
    // The API must not edit what this editor saves back on OK.
    auto routeLock = std::make_shared<Engine::EditLock>(Engine::EditTarget::Routes, routeId);
    connect(editor, &QDialog::finished, this, [this, editor, routeLock]() mutable {
        routeLock.reset();
        editor->deleteLater();
        setDialogInUse(false);
    });
    editor->setWindowModality(Qt::ApplicationModal);
    editor->show();
}

void MainWindow::on_menu_vpn_settings_triggered() {
    USE_DIALOG(DialogVPNSettings)
}

void MainWindow::on_menu_preset_settings_triggered() {
    USE_DIALOG(DialogPresetSettings)
}

void MainWindow::on_menu_otp_manager_triggered() {
    USE_DIALOG(DialogOtpManager)
}

void MainWindow::on_menu_integration_settings_triggered() {
    if (dialog_is_using) return;
    setDialogInUse(true);
    auto dialog = new DialogIntegration(this, getActionsForShortcut());
    connect(dialog, &QDialog::finished, this, [=,this]
    {
        dialog->deleteLater();
        setDialogInUse(false);
    });
    dialog->show();
}

void MainWindow::saveWindowState() {
    auto* settings = Configs::dataManager->settingsRepo.get();

    settings->mainWindowGeometry = this->saveGeometry().toBase64(QByteArray::Base64Encoding);
    if (!isMaximized()) {
        auto news = QString("%1x%2").arg(size().width()).arg(size().height());
        if (settings->mw_size != news) settings->mw_size = news;
    }
    settings->splitter_state = ui->splitter->saveState().toBase64();
}

void MainWindow::saveColumnWidths() {
    const auto group = std::exchange(m_columnWidthGroup, nullptr);
    if (group == nullptr) return;
    m_columnWidthSave->stop();
    Configs::dataManager->groupsRepo->SaveView(group);
}

void MainWindow::on_commitDataRequest() {
    saveWindowState();
    saveColumnWidths();
    exitController()->persistSessionState();
}

void MainWindow::on_menu_exit_triggered() {
    // A teardown already running quits on its own; a second request would cut its nested waits short.
    if (Configs::dataManager->settingsRepo->prepare_exit || exitController()->exitInProgress()) return;
    exitController()->setExitInProgress(true);
    // A request made during the teardown below may overwrite exit_reason.
    const auto reason = exit_reason;
    const bool unattended = m_exitUnattended;
    const bool restart = reason == ExitReason::Restart || reason == ExitReason::RestartWithTun ||
                         reason == ExitReason::RestartElevated;
    const auto program = QApplication::applicationFilePath();
    QStringList arguments;
    if (restart) {
        arguments = LaunchArgs_WithoutPayload(Configs::dataManager->settingsRepo->argv);
        if (arguments.length() > 0) {
            arguments.removeFirst();
            arguments.removeAll("-tray");
            arguments.removeAll("-flag_restart_tun_on");
        }
        if (reason == ExitReason::RestartWithTun) arguments << "-flag_restart_tun_on";
        if (unattended && m_exitKeepTray) arguments << "-tray";
    }

    bool relaunched = false;
#ifdef Q_OS_WIN
    if (reason == ExitReason::RestartWithTun || reason == ExitReason::RestartElevated) {
        // Asked before the teardown so a declined UAC prompt leaves this instance running; the new one waits for this pid to exit.
        const auto elevatedArguments = arguments + QStringList{QString("-wait_pid=%1").arg(QCoreApplication::applicationPid())};
        const bool launched = WinCommander::runProcessElevated(program, elevatedArguments, QApplication::applicationDirPath(), 1, false) == 0;
        if (!launched) {
            exitController()->setExitInProgress(false);
            exit_reason = ExitReason::None;
            MW_show_log(tr("Restart as administrator was cancelled, Throne keeps running"));
            return;
        }
        Configs::dataManager->settingsRepo->windows_set_admin = true;
        Configs::dataManager->settingsRepo->Save();
        relaunched = true;
    }
    if (reason == ExitReason::RunUpdater && (Windows_IsInAdmin() ? Configs::dataManager->settingsRepo->flag_use_appdata
                                                                 : !Sys::CoreElevation::InstallDirWritable())) {
        // This Throne cannot replace its own files, or its archive is in AppData, where the updater does not look: the elevated
        // helper copies the archive over and starts the updater once this process has exited.
        const int code = Sys::CoreElevation::RunUpdater(Configs::GetBasePath() + "/Throne.zip", QCoreApplication::applicationPid());
        if (code != Sys::CoreElevation::HelperOk) {
            exitController()->setExitInProgress(false);
            exit_reason = ExitReason::None;
            if (code == -1) {
                MW_show_log(tr("The update was cancelled, Throne keeps running"));
            } else {
                MessageBoxWarning(QObject::tr("Update"), Sys::CoreElevation::ResultText(code));
            }
            return;
        }
        relaunched = true;
    }
#endif

    Engine::host()->shutdown(!unattended);
    if (reason == ExitReason::RunUpdater && !relaunched) {
        QDir::setCurrent(QApplication::applicationDirPath());
#ifdef Q_OS_WIN
        QFile::copy("./updater.exe", "./updater.old");
        QProcess::startDetached("./updater.old", QStringList{});
#else
        QProcess::startDetached("./updater", QStringList{});
#endif
    } else if (restart && !relaunched) {
        QDir::setCurrent(QApplication::applicationDirPath());
        // Until this process exits it holds the data dir lock and still answers on the instance socket.
        arguments << QString("-wait_pid=%1").arg(QCoreApplication::applicationPid());
        QProcess::startDetached(program, arguments);
    }
    QCoreApplication::quit();
}

void MainWindow::request_unattended_exit(ExitReason reason) {
    if (Configs::dataManager->settingsRepo->prepare_exit || exitController()->exitInProgress()) return;
    m_exitUnattended = true;
    m_exitKeepTray = isHidden();
    exit_reason = reason;
    on_menu_exit_triggered();
}

void MainWindow::toggle_system_proxy() {
    auto currentState = Configs::dataManager->settingsRepo->spmode_system_proxy;
    if (currentState) {
        connection()->setSystemProxy(false);
    } else {
        connection()->setSystemProxy(true);
    }
}

void MainWindow::toggle_tun() {
    const auto state = connection()->connectionState();
    if (state == ConnectionState::Connecting || state == ConnectionState::Stopping) return;
    connection()->setTun(!Configs::dataManager->settingsRepo->spmode_vpn);
}

bool MainWindow::StopVPNProcess() {
    supervisor()->killForPrivilegeChange();
    return true;
}

void MainWindow::show_startstop_menu() {
    const bool running = runningSnapshot() != nullptr;
    const bool killSwitch = Configs::dataManager->settingsRepo->kill_switch;
    if (!running && !killSwitch) return;
    QMenu menu(this);
    if (running) menu.addAction(ui->actionGo_to_Running_Profile);
    if (running && killSwitch) menu.addSeparator();
    if (killSwitch) connect(menu.addAction(tr("Disable kill switch")), &QAction::triggered, this, [this] { confirm_disable_kill_switch(); });
    auto *button = ui->toolButton_startstop;
    menu.exec(button->mapToGlobal(QPoint(0, button->height())));
}

void MainWindow::confirm_disable_kill_switch() {
    auto *box = new QMessageBox(QMessageBox::Warning, tr("Disable kill switch"),
                                tr("Turn off the kill switch? Traffic that does not go through Throne will no longer be blocked."),
                                QMessageBox::NoButton, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    auto *disable = box->addButton(tr("Disable kill switch"), QMessageBox::DestructiveRole);
    auto *cancel = box->addButton(QMessageBox::Cancel);
    // Cancel is the default, so a stray Enter cannot complete the two-step disable.
    box->setDefaultButton(cancel);
    box->setEscapeButton(cancel);
    connect(box, &QMessageBox::finished, this, [this, box, disable] {
        if (box->clickedButton() == disable) connection()->disableKillSwitch();
    });
    box->open();
}

namespace {

// [major, minor, patch, stage, number]; alpha, beta and rc are stages 1-3, so they rank below the release itself.
using Version = std::array<int, 5>;
constexpr int kReleaseStage = 4;

std::optional<Version> parseVersion(const QString &text) {
    static const QRegularExpression pattern(QStringLiteral(R"(^v?(\d+)\.(\d+)\.(\d+)(?:-(alpha|beta|rc)\.?(\d*))?$)"));
    const auto match = pattern.match(text.trimmed());
    if (!match.hasMatch()) return std::nullopt;
    const auto stage = match.captured(4);
    const int stageRank = stage.isEmpty() ? kReleaseStage
                        : stage == QLatin1String("alpha") ? 1
                        : stage == QLatin1String("beta") ? 2 : 3;
    return Version{match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt(), stageRank,
                   match.captured(5).toInt()};
}

bool isNewer(const QString &version) {
    if (QString(NKR_VERSION).isEmpty()) return false;
    const auto current = parseVersion(NKR_VERSION);
    const auto offered = parseVersion(version);
    if (!current || !offered) {
        MW_show_log("Version strings seem to be invalid " + QString(NKR_VERSION) + " and " + version);
        return false;
    }
    return *offered > *current;
}

// Sections after the running version up to the offered one; a stable release's own section covers its pre-releases.
QString releaseNotes(const QString &changelog, const QString &target) {
    const auto current = parseVersion(NKR_VERSION);
    const auto offered = parseVersion(target);
    if (!current || !offered) return {};
    const bool withPreReleases = offered->at(3) != kReleaseStage;

    QStringList sections;
    QString heading;
    QStringList body;
    const auto flush = [&] {
        const auto version = parseVersion(heading);
        const auto text = body.join('\n').trimmed();
        if (!version || text.isEmpty() || *version <= *current || *version > *offered) return;
        if (version->at(3) != kReleaseStage && !withPreReleases) return;
        sections << QStringLiteral("#### ") + heading + QStringLiteral("\n\n") + text;
    };
    for (auto line : changelog.split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        if (line.startsWith(QLatin1String("#### "))) {
            flush();
            heading = line.mid(5).trimmed();
            body.clear();
        } else {
            body << line;
        }
    }
    flush();
    return sections.join(QStringLiteral("\n\n"));
}

struct UpdateOffer {
    QString tag, pageUrl, archiveUrl, digest;
    bool preRelease = false;
};

// The newest release with an archive for this platform, when it is newer than the running version.
std::optional<UpdateOffer> newerRelease(const QJsonArray &releases, const QString &platform) {
    for (const QJsonValue release : releases) {
        const bool preRelease = release["prerelease"].toBool();
        if (preRelease && !Configs::dataManager->settingsRepo->allow_beta_update) continue;
        for (const QJsonValue asset : release["assets"].toArray()) {
            const auto name = asset["name"].toString();
            if (!name.contains(platform) || !name.endsWith(QLatin1String(".zip"))) continue;
            UpdateOffer offer{release["tag_name"].toString(), release["html_url"].toString(), asset["browser_download_url"].toString(),
                              asset["digest"].toString(), preRelease};
            if (!isNewer(offer.tag)) return std::nullopt;
            return offer;
        }
    }
    return std::nullopt;
}

// A GitHub asset digest is "sha256:<hex>"; an asset without one is not checked.
bool archiveMatches(const QString &path, const QString &digest) {
    if (!digest.startsWith(QLatin1String("sha256:"))) return true;
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && hash.addData(&file) &&
           digest.mid(7).compare(QLatin1String(hash.result().toHex()), Qt::CaseInsensitive) == 0;
}

constexpr auto dashboardDownloadURL = "https://github.com/SagerNet/sing-box-dashboard/archive/refs/heads/gh-pages.zip";

} // namespace

void MainWindow::OpenDashboard() {
    const auto &settings = *Configs::dataManager->settingsRepo;
    const auto port = settings.core_box_api_port;
    if (port <= 0) {
        MessageBoxWarning(software_name, tr("The sing-box API is disabled. Set a listen port in Settings > Integration Settings > Core APIs."));
        return;
    }
    if (Engine::Lifecycle::RunningProfileId() < 0) {
        MessageBoxWarning(software_name, tr("Start a profile first; the dashboard is served by the running core."));
        return;
    }

    const auto show = [this, port] {
        Engine::Dashboard::SeedApi();
        // Fragment, not query: browsers never send it to the server.
        QUrl url(QString("http://127.0.0.1:%1/dashboard/throne.html").arg(port));
        url.setFragment(QString("secret=%1&url=127.0.0.1:%2")
                            .arg(QString::fromUtf8(QUrl::toPercentEncoding(Configs::dataManager->settingsRepo->core_box_api_secret)))
                            .arg(port),
                        QUrl::StrictMode);
        QDesktopServices::openUrl(url);
    };

    Engine::Dashboard::SeedApi();
    if (QFile::exists(QDir(Configs::apiDashboardDir).filePath("index.html"))) {
        show();
        return;
    }

    if (QMessageBox::question(this, tr("Web dashboard"),
                              tr("The dashboard is not installed yet. Download it now?"))
        != QMessageBox::StandardButton::Yes) {
        return;
    }

    runOnNewThread([=, this] {
        if (!mu_download_dashboard.tryLock()) {
            runOnUiThread([=, this] {
                MessageBoxWarning(tr("Cannot start"), tr("A dashboard download is already running"));
            });
            return;
        }
        const auto archive = QString("throne-dashboard.zip");
        auto error = NetworkRequestHelper::DownloadAsset(dashboardDownloadURL, archive, true);
        if (error.isEmpty()) {
            bool ok = false;
            error = API::defaultClient->InstallDashboard(&ok, Configs::GetBasePath() + "/" + archive,
                                                         QDir(Configs::apiDashboardDir).absolutePath());
            if (!ok) error = tr("The core did not answer.");
        }
        QFile::remove(Configs::GetBasePath() + "/" + archive);
        mu_download_dashboard.unlock();

        runOnUiThread([=, this] {
            if (!error.isEmpty()) {
                MessageBoxWarning(tr("Failed to install the dashboard"), error);
                return;
            }
            show();
        });
    });
}

void MainWindow::CheckUpdate() {
    QString search;
#ifdef Q_OS_WIN
#  ifdef Q_PROCESSOR_ARM_64
    search = "windows-arm64";
#  elif defined(Q_OS_WIN64)
    search = "windows64";
#  else
    search = "windows32";
#  endif
#endif
#ifdef Q_OS_LINUX
#  ifdef Q_PROCESSOR_X86_64
    search = "linux-amd64";
#  else
    search = "linux-arm64";
#  endif
#endif
#ifdef Q_OS_MACOS
#  ifdef Q_PROCESSOR_X86_64
	search = "macos-amd64";
#  else
	search = "macos-arm64";
#  endif
#endif
    if (search.isEmpty()) {
        runOnUiThread([=,this] {
            MessageBoxWarning(QObject::tr("Update"), QObject::tr("Not official support platform"));
        });
        return;
    }

    // The archive's checksum comes with its download URL, so TLS is all that vouches for either.
    HttpGetOptions options;
    options.strictTls = true;
    // The site's copy of the API's answer comes first: the API allows an IP 60 requests an hour, which a shared exit uses up.
    const auto site = NetworkRequestHelper::HttpGet("https://throneproj.github.io/updates.json", options);
    const auto feed = site.error.isEmpty() ? QString2QJsonObject(site.data) : QJsonObject();
    auto changelog = feed["changelog"].toString();
    auto found = newerRelease(feed["releases"].toArray(), search);
    if (!found) {
        // The site can trail a release by hours, so the API has the last word when it answers.
        const auto resp = NetworkRequestHelper::HttpGet("https://api.github.com/repos/throneproj/Throne/releases", options);
        if (!resp.error.isEmpty() && !feed.contains("releases")) {
            runOnUiThread([=,this] {
                MessageBoxWarning(QObject::tr("Update"), QObject::tr("Requesting update error: %1").arg(resp.error + "\n" + resp.data));
            });
            return;
        }
        if (resp.error.isEmpty()) found = newerRelease(QString2QJsonArray(resp.data), search);
        if (!found) {
            runOnUiThread([=,this] {
                MessageBoxInfo(QObject::tr("Update"), QObject::tr("No update"));
            });
            return;
        }
        options.headers = {{"Accept", "application/vnd.github.raw+json"}};
        const auto file = NetworkRequestHelper::HttpGet(
            QStringLiteral("https://api.github.com/repos/throneproj/Throne/contents/CHANGELOG.md?ref=") +
                QString::fromLatin1(QUrl::toPercentEncoding(found->tag)), options);
        changelog = file.error.isEmpty() ? QString::fromUtf8(file.data) : QString();
    }
    const auto offer = *found;
    const auto notes = releaseNotes(changelog, offer.tag);

    runOnUiThread([=,this] {
        const auto headless = Sys::HostPresence::OtherHeadless();
        const bool headlessSameInstall = headless && Sys::HostPresence::SameInstall(*headless, QCoreApplication::applicationDirPath());
        bool allow_updater = !Configs::dataManager->settingsRepo->flag_use_appdata;
#ifdef Q_OS_WIN
        // The elevated helper installs into a folder this Throne cannot write. An elevated Throne can write it, but the updater
        // restarts Throne without arguments, which loses a data dir that only -appdata names.
        if (Sys::CoreElevation::InstallDirWritable() ? Windows_IsInAdmin() && Engine::Bootstrap::PinnedToUserDataDir()
                                                     : Sys::CoreElevation::CanGrant()) {
            allow_updater = true;
        }
#endif
        allow_updater = allow_updater && !headlessSameInstall;
        const auto notice = headlessSameInstall
            ? tr("Update is unavailable while a background Throne (PID %1) runs from this installation; stop it first.").arg(headless->pid)
            : QString();
        auto *dialog = new DialogUpdate(offer.tag, offer.preRelease, notes, QUrl(offer.pageUrl), allow_updater, notice, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &DialogUpdate::updateRequested, this, [=,this] {
            runOnNewThread([=,this] {
                if (!mu_download_update.tryLock()) {
                    runOnUiThread([=,this](){
                        MessageBoxWarning(tr("Cannot start"), tr("Last download request has not finished yet"));
                    });
                    return;
                }
                const auto archive = Configs::GetBasePath() + "/Throne.zip";
                auto errors = NetworkRequestHelper::DownloadAsset(offer.archiveUrl, "Throne.zip", false, true);
                if (errors.isEmpty() && !archiveMatches(archive, offer.digest)) {
                    QFile::remove(archive);
                    errors = QObject::tr("Download failed: the file does not match the checksum published with the release.");
                }
                mu_download_update.unlock();
                runOnUiThread([=,this] {
                    if (errors.isEmpty()) {
                        auto q = QMessageBox::question(nullptr, QObject::tr("Update"),
                                                       QObject::tr("Update is ready, restart to install?"));
                        if (q == QMessageBox::StandardButton::Yes) {
                            this->exit_reason = ExitReason::RunUpdater;
                            on_menu_exit_triggered();
                        }
                    } else {
                        MessageBoxWarning(tr("Failed to download update assets"), errors);
                    }
                });
            });
        });
        dialog->open();
    });
}
