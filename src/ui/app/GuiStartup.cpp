#include "include/ui/app/GuiStartup.h"

#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QLocale>
#include <QLocalSocket>
#include <QTranslator>
#include <QUrl>

#include "include/engine/app/InstanceServer.h"
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"
#include "include/global/Notice.hpp"
#include "include/sys/HostPresence.hpp"

#ifdef Q_OS_WIN
#include <3rdparty/WinCommander.hpp>
#include "include/sys/CoreElevation.hpp"
#include "include/sys/windows/eventHandler.h"
#include "include/sys/windows/guihelper.h"
#include "include/sys/windows/WinVersion.h"
#endif
#ifdef Q_OS_MACOS
#include <QFileOpenEvent>
#endif

namespace {
#ifdef Q_OS_MACOS
    // macOS reuses the running app and delivers throne:// URLs and opened files as a QFileOpenEvent, never via argv.
    class MacOpenEventFilter : public QObject {
    public:
        using QObject::QObject;

    protected:
        bool eventFilter(QObject *obj, QEvent *event) override {
            if (event->type() == QEvent::FileOpen) {
                const auto openEvent = static_cast<QFileOpenEvent *>(event);
                const QString url = openEvent->url().toString();
                if (url.startsWith("throne://")) {
                    Deeplink_Submit(url);
                    return true;
                }
                const QString file = openEvent->file().isEmpty() ? openEvent->url().toLocalFile() : openEvent->file();
                if (!file.isEmpty()) {
                    LaunchFiles_Submit({file});
                    return true;
                }
            }
            return QObject::eventFilter(obj, event);
        }
    };
#endif

    QTranslator *guiStartupTranslator = nullptr;

    void guiStartupLoadTranslate(const QString &locale) {
        // Throne ships no qtbase_*.qm, so Qt's own button and context menu texts are translated through these keys.
        QT_TRANSLATE_NOOP("QPlatformTheme", "OK");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Save");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Save All");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Open");
        QT_TRANSLATE_NOOP("QPlatformTheme", "&Yes");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Yes to &All");
        QT_TRANSLATE_NOOP("QPlatformTheme", "&No");
        QT_TRANSLATE_NOOP("QPlatformTheme", "N&o to All");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Abort");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Retry");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Ignore");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Close");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Cancel");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Discard");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Help");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Apply");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Reset");
        QT_TRANSLATE_NOOP("QPlatformTheme", "Restore Defaults");
        QT_TRANSLATE_NOOP("QGnomeTheme", "&OK");
        QT_TRANSLATE_NOOP("QGnomeTheme", "&Save");
        QT_TRANSLATE_NOOP("QGnomeTheme", "&Cancel");
        QT_TRANSLATE_NOOP("QGnomeTheme", "&Close");
        QT_TRANSLATE_NOOP("QGnomeTheme", "Close without Saving");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "&Undo");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "&Redo");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "Cu&t");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "&Copy");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "Copy &Link Location");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "&Paste");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "Delete");
        QT_TRANSLATE_NOOP("QWidgetTextControl", "Select All");
        QT_TRANSLATE_NOOP("QLineEdit", "&Undo");
        QT_TRANSLATE_NOOP("QLineEdit", "&Redo");
        QT_TRANSLATE_NOOP("QLineEdit", "Cu&t");
        QT_TRANSLATE_NOOP("QLineEdit", "&Copy");
        QT_TRANSLATE_NOOP("QLineEdit", "&Paste");
        QT_TRANSLATE_NOOP("QLineEdit", "Delete");
        QT_TRANSLATE_NOOP("QLineEdit", "Select All");
        QT_TRANSLATE_NOOP("QKeySequenceEdit", "Press shortcut");
        QT_TRANSLATE_NOOP("QKeySequenceEdit", "%1, ...");
        QT_TRANSLATE_NOOP("QAbstractSpinBox", "&Select All");
        QT_TRANSLATE_NOOP("QAbstractSpinBox", "&Step up");
        QT_TRANSLATE_NOOP("QAbstractSpinBox", "Step &down");
        QT_TRANSLATE_NOOP("QScrollBar", "Scroll here");
        QT_TRANSLATE_NOOP("QScrollBar", "Left edge");
        QT_TRANSLATE_NOOP("QScrollBar", "Top");
        QT_TRANSLATE_NOOP("QScrollBar", "Right edge");
        QT_TRANSLATE_NOOP("QScrollBar", "Bottom");
        QT_TRANSLATE_NOOP("QScrollBar", "Page left");
        QT_TRANSLATE_NOOP("QScrollBar", "Page up");
        QT_TRANSLATE_NOOP("QScrollBar", "Page right");
        QT_TRANSLATE_NOOP("QScrollBar", "Page down");
        QT_TRANSLATE_NOOP("QScrollBar", "Scroll left");
        QT_TRANSLATE_NOOP("QScrollBar", "Scroll up");
        QT_TRANSLATE_NOOP("QScrollBar", "Scroll right");
        QT_TRANSLATE_NOOP("QScrollBar", "Scroll down");
        if (guiStartupTranslator != nullptr) {
            guiStartupTranslator->deleteLater();
        }
        guiStartupTranslator = new QTranslator;
        const QString diskPath = QCoreApplication::applicationDirPath()+"/translations/" + locale + ".qm";
        const QString qrcPath = ":/translations/" + locale + ".qm";
        bool loadOK=false;
        if (QFileInfo::exists(diskPath)) {
            loadOK = guiStartupTranslator->load(diskPath);
        }
        if (!loadOK) {
            loadOK = guiStartupTranslator->load(qrcPath);
        }
        if (loadOK) {
            QCoreApplication::installTranslator(guiStartupTranslator);
        }
    }

#ifdef Q_OS_WIN
    // Flags carry over; the deeplink and files go last as absolute paths, since the working directory has moved since launch.
    QStringList ElevatedRelaunchArguments(const QStringList &arguments, const QString &deeplink, const QStringList &files) {
        QStringList out = LaunchArgs_WithoutPayload(arguments).mid(1);
        out << QString("-wait_pid=%1").arg(QCoreApplication::applicationPid());
        if (!deeplink.isEmpty()) out << deeplink;
        return out + files;
    }
#endif
} // namespace

namespace GuiStartup {
    void InstallMacOpenEventFilter([[maybe_unused]] QApplication &app) {
#ifdef Q_OS_MACOS
        // Install before the event loop so launch-by-deeplink FileOpen events are caught.
        app.installEventFilter(new MacOpenEventFilter(&app));
#endif
    }

    void LoadEmojiFont() {
#if !defined(Q_OS_MACOS) && (QT_VERSION >= QT_VERSION_CHECK(6,9,0))
#ifdef Q_OS_WIN
        // Windows 7/8: DirectWrite has no colour fonts before 8.1, and Twemoji's plain glyphs are empty.
        if (!WinVersion::IsBuildNumGreaterOrEqual(BuildNumber::Windows_8_1)) return;
        int fontId = QFontDatabase::addApplicationFont(WinVersion::IsBuildNumGreaterOrEqual(BuildNumber::Windows_11_22H2) ? ":/font/notoEmoji" : ":/font/Twemoji");
#else
        int fontId = QFontDatabase::addApplicationFont(":/font/notoEmoji");
#endif
        if (fontId >= 0)
        {
            QStringList fontFamilies = QFontDatabase::applicationFontFamilies(fontId);
            QFontDatabase::setApplicationEmojiFontFamilies(fontFamilies);
        } else
        {
            qDebug() << "could not load emoji font!";
        }
#endif
    }

    void HandleLaunchLine([[maybe_unused]] QLocalSocket *socket, const QString &line) {
        if (line.startsWith("throne://")) {
            Deeplink_Submit(line);
        } else if (line.startsWith("file://")) {
            LaunchFiles_Submit({QUrl(line).toLocalFile()});
        }
    }

    void SetupIconTheme() {
        QIcon::setFallbackSearchPaths(QStringList{
            ":/icon",
        });

        if (QIcon::themeName().isEmpty()) {
            QIcon::setThemeName("breeze");
        }
    }

#ifdef Q_OS_WIN
    bool RelaunchElevatedIfNeeded(Engine::InstanceServer &server, const QStringList &arguments, const QString &launchDeeplink,
                                  const QStringList &launchFiles) {
        const auto &settings = Configs::dataManager->settingsRepo;
        // Cached here on the main thread for the callers on other threads.
        const auto elevationStatus = Sys::CoreElevation::CurrentStatus();
        if (settings->windows_set_admin && !Windows_IsInAdmin() && !settings->disable_run_admin)
        {
            settings->windows_set_admin = false; // so that if permission denied, we will run as user on the next run
            settings->Save();
            // The grant's one UAC prompt replaces the elevated relaunch; declined, Throne carries on unelevated. With a grant
            // already in place, the elevated session was chosen over it (it did not take effect), so the relaunch stays.
            if (Sys::CoreElevation::CanGrant() && elevationStatus != Sys::CoreElevation::Status::Granted) {
                const int code = Sys::CoreElevation::Grant();
                const QString outcome = "core elevation grant: " + Sys::CoreElevation::ResultText(code);
                if (code == Sys::CoreElevation::HelperOk || code == -1) LOG_INFO(outcome);
                else LOG_WARN(outcome);
                return false;
            }
            // Hand-offs already accepted are read into the pending buffers first; closing the server would drop them.
            const QDeadlineTimer pump(200);
            while (!pump.hasExpired()) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            // Not listening during the UAC prompt, so a new launch waits for the elevated child; a declined prompt carries on as user.
            server.close();
            const QString pendingDeeplink = Deeplink_TakePending();
            const QStringList pendingFiles = LaunchFiles_TakePending();
            if (!launchDeeplink.isEmpty() && !pendingDeeplink.isEmpty()) LOG_WARN("dropped the handed-off deeplink: " + pendingDeeplink);
            const auto elevatedArguments = ElevatedRelaunchArguments(arguments, launchDeeplink.isEmpty() ? pendingDeeplink : launchDeeplink,
                                                                     launchFiles + pendingFiles);
            if (WinCommander::runProcessElevated(QApplication::applicationFilePath(), elevatedArguments, "", 1, false) == 0) {
                settings->windows_set_admin = true;
                settings->Save();
                return true;
            }
            if (!server.listen()) LOG_WARN("could not restart the instance server: " + server.errorString());
            Deeplink_Submit(pendingDeeplink);
            LaunchFiles_Submit(pendingFiles);
        }
        // An elevated session is remembered, so the next start elevates again (or grants the core in its place). One the user ran
        // as administrator beside a working grant is not: only Throne's own elevated restarts set the flag then.
        const bool remember = Windows_IsInAdmin() && (settings->windows_set_admin || elevationStatus != Sys::CoreElevation::Status::Granted);
        if (settings->windows_set_admin != remember) {
            settings->windows_set_admin = remember;
            settings->Save();
        }
        return false;
    }
#endif

    QString TranslationLocale() {
        switch (Configs::dataManager->settingsRepo->language) {
            case 1:
                return {};
            case 2:
                return "zh_CN";
            case 3:
                return "fa_IR";
            case 4:
                return "ru_RU";
            case 5:
                return "ar_SA";
            case 6:
                return "pt_BR";
            default:
                break;
        }
        // One variant per language is shipped, so zh_SG, ru_KZ or fa_AF match by language, not by name (#2212).
        // Windows reports no script, so Chinese takes the one its territory implies; Traditional stays English.
        const QLocale system = QLocale::system();
        switch (system.language()) {
            case QLocale::Chinese:
                return QLocale(system.language(), system.script(), system.territory()).script() == QLocale::SimplifiedHanScript
                           ? "zh_CN" : QString();
            case QLocale::Persian:
                return "fa_IR";
            case QLocale::Russian:
                return "ru_RU";
            case QLocale::Arabic:
                return "ar_SA";
            case QLocale::Portuguese:
                return "pt_BR";
            default:
                return {};
        }
    }

    void LoadTranslator() {
        const QString translation = TranslationLocale();
        // Following the system keeps its regional formats even when the shipped translation is another variant.
        QLocale::setDefault(Configs::dataManager->settingsRepo->language == 0 ? QLocale(QLocale::system().name()) : QLocale(translation));
        QGuiApplication::tr("QT_LAYOUT_DIRECTION");
        guiStartupLoadTranslate(translation);
    }

    void InstallSessionEndHooks([[maybe_unused]] QApplication &app, [[maybe_unused]] void (*onSessionEnd)(int)) {
#ifdef Q_OS_WIN
        auto eventFilter = new PowerOffTaskkillFilter(onSessionEnd);
        app.installNativeEventFilter(eventFilter);
#endif

#ifdef Q_OS_MACOS
        QObject::connect(qApp, &QGuiApplication::commitDataRequest, [onSessionEnd](QSessionManager &manager)
        {
            Q_UNUSED(manager);
            onSessionEnd(0);
        });
#endif
    }

    void WarnAboutHeadless() {
        const auto holder = Sys::HostPresence::OtherHeadless();
        if (!holder) return;
        const QString text = QCoreApplication::translate("GuiStartup", "A background Throne (PID %1) is running on this computer (data directory: %2). "
                                                                       "Tun mode is unavailable here while it runs; stop it or use thronectl.")
                                 .arg(QString::number(holder->pid), QDir::toNativeSeparators(holder->dataDir));
        MW_show_log("[Warn] " + text);
        // An autostart must not leave a parentless box behind; setTun's own notice covers an actual Tun attempt.
        if (!Configs::dataManager->settingsRepo->flag_tray)
            PostNotice({NoticeLevel::Warning, QCoreApplication::translate("GuiStartup", "Throne is running in the background"), text});
    }
} // namespace GuiStartup
