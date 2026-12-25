#include "include/sys/macos/MacOS.h"

#include <QProcess>

int Mac_Run_Command(QString command) {
    command.replace("\\", "\\\\").replace("\"", "\\\"");
    return QProcess::execute("osascript", {"-e", "tell application \"Terminal\" to activate",
                                           "-e", "tell application \"Terminal\" to do script \"" + command + "\""});
}
