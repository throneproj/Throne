#include "include/sys/AutoRun.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>
#include "include/global/Configs.hpp"
#include "include/sys/linux/DesktopEntry.h"

// Every copy of Throne shares this file, so it may start another one.
static QString autostartEntryPath() {
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/autostart/" + QCoreApplication::applicationName() + ".desktop";
}

bool AutoRun_SetEnabled(bool enable, QString *error) {
    const QString path = autostartEntryPath();
    if (enable) {
        return DesktopEntry_Write(path, {
            "Name=" + QCoreApplication::applicationName(),
            DesktopEntry_ExecLine(QStringList{"-tray"} + Configs::DataDirArguments()),
            "Terminal=false",
            "Categories=Network",
            "Type=Application",
            "StartupNotify=false",
            "X-GNOME-Autostart-enabled=true",
        }, error);
    }
    if (DesktopEntry_StartsAnotherCopy(DesktopEntry_Read(path).value("Exec"))) return true;
    QFile file(path);
    if (!file.exists() || file.remove()) return true;
    if (error) *error = file.errorString();
    return false;
}

bool AutoRun_IsEnabled() {
    const auto entry = DesktopEntry_Read(autostartEntryPath());
    const QString exec = entry.value("Exec");
    // The desktop's own settings switch an entry off through one of these two keys.
    return !exec.isEmpty() && !DesktopEntry_StartsAnotherCopy(exec) && entry.value("Hidden") != "true" && entry.value("X-GNOME-Autostart-enabled") != "false";
}

// Older versions wrote the program without quotes, so a space in its path split it. Everything else in the entry stays as it is.
void AutoRun_FixTaskIfNeeded() {
    const QString exec = DesktopEntry_Read(autostartEntryPath()).value("Exec");
    const QString bare = DesktopEntry_Program() + " -tray";
    if (!exec.startsWith(bare) || DesktopEntry_StartsThisCopy(exec)) return;
    QFile file(autostartEntryPath());
    if (!file.open(QIODevice::ReadOnly)) return;
    const QByteArray text = file.readAll().replace(("Exec=" + bare).toUtf8(), DesktopEntry_ExecLine({"-tray"}).toUtf8());
    file.close();
    if (file.open(QIODevice::WriteOnly)) file.write(text);
}

void AutoRun_MigrateIfNeeded() {}
