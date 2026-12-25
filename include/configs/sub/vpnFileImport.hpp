#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <memory>

namespace Configs {
    class openvpn;
    class openconnect;

    bool ParseOvpnConfig(const QString &body, openvpn &out);

    bool ParseOpenConnectProfile(const QString &text, openconnect &out);

    struct OpenConnectPart {
        QString text;
        bool command = false;
    };

    // The openconnect commands of a text, each in one line that starts with "openconnect ", and the lines between them.
    // Empty without a command.
    QList<OpenConnectPart> SplitOpenConnectCommands(const QString &text);

    // A fatal problem appends its reason too, then returns false.
    // ownText: the user opened or pasted the text, so the full paths in it may be looked up on this computer.
    bool ParseOvpnConfig(const QString &body, openvpn &out, QStringList *problems, bool ownText = false);

    bool ParseOpenConnectProfile(const QString &text, openconnect &out, QStringList *problems, bool ownText = false);

    // An AnyConnect / Cisco Secure Client XML profile lists one host per entry.
    bool ParseAnyConnectXml(const QString &xml, QList<std::shared_ptr<openconnect>> &out, QStringList *problems = nullptr);
}
