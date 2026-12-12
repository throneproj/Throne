#include "include/ui/utils/MotionPrefs.h"

#include "include/global/Configs.hpp"

#ifdef Q_OS_WIN
#include "include/sys/windows/guihelper.h"
#endif

#ifdef Q_OS_MACOS
#include "include/sys/macos/MacOS.h"
#endif

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusVariant>
#include <QSettings>
#include <QStandardPaths>

#include <optional>
#endif

namespace MotionPrefs {
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    namespace {
        std::optional<bool> kdeReduced;
        bool gnomeReduced = false;

        // Plasma's animation speed slider; "Instant" stores 0.
        bool kdeReducesMotion() {
            const QSettings kdeglobals(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/kdeglobals"),
                                       QSettings::IniFormat);
            bool ok = false;
            const double factor = kdeglobals.value(QStringLiteral("KDE/AnimationDurationFactor")).toDouble(&ok);
            return ok && qFuzzyIsNull(factor);
        }

        // Never waited for: the portal may first need D-Bus activation, and the GUI thread asks. Until it answers, GNOME animates.
        void askGnome(const QString &method) {
            auto message = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.portal.Desktop"),
                                                          QStringLiteral("/org/freedesktop/portal/desktop"),
                                                          QStringLiteral("org.freedesktop.portal.Settings"), method);
            message << QStringLiteral("org.gnome.desktop.interface") << QStringLiteral("enable-animations");
            auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 5000), qApp);
            QObject::connect(watcher, &QDBusPendingCallWatcher::finished, qApp, [method](QDBusPendingCallWatcher *call) {
                call->deleteLater();
                const QDBusMessage reply = call->reply();
                if (reply.type() != QDBusMessage::ReplyMessage) {
                    // Older portals have only Read.
                    if (method == QLatin1String("ReadOne") && reply.errorName() != QLatin1String("org.freedesktop.DBus.Error.NoReply"))
                        askGnome(QStringLiteral("Read"));
                    return;
                }
                if (reply.arguments().isEmpty()) return;
                // Read nests the value in a second variant.
                QVariant value = reply.arguments().constFirst();
                while (value.metaType() == QMetaType::fromType<QDBusVariant>()) value = value.value<QDBusVariant>().variant();
                gnomeReduced = value.metaType() == QMetaType::fromType<bool>() && !value.toBool();
            });
        }
    }
#endif

    bool enabled() {
        return Configs::dataManager->settingsRepo->ui_animations && !systemReducesMotion();
    }

    bool refinedTable() {
        return Configs::dataManager->settingsRepo->profile_table_style == 1;
    }

    bool systemReducesMotion() {
#ifdef Q_OS_WIN
        return !Windows_ClientAreaAnimation();
#elif defined(Q_OS_MACOS)
        return Mac_ReduceMotion();
#elif defined(Q_OS_UNIX)
        if (!kdeReduced) {
            kdeReduced = kdeReducesMotion();
            if (QDBusConnection::sessionBus().isConnected()) askGnome(QStringLiteral("ReadOne"));
        }
        return *kdeReduced || gnomeReduced;
#else
        return false;
#endif
    }

    void refreshSystem() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
        kdeReduced.reset();
#endif
    }
}
