#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

// The program that the entries of this copy start.
QString DesktopEntry_Program();

// The Exec line of this copy. Options and field codes (%U) pass as they are, everything else is quoted.
QString DesktopEntry_ExecLine(const QStringList &arguments);

// Whether an Exec value starts this copy: quoted as above, bare as older versions wrote it, or inside a launcher's sh -c "...".
bool DesktopEntry_StartsThisCopy(const QString &exec);

// Whether it names the program of another copy. A command like throne or a script may start any copy, so neither counts.
bool DesktopEntry_StartsAnotherCopy(const QString &exec);

// The keys of the [Desktop Entry] group; empty when the file cannot be read.
QHash<QString, QString> DesktopEntry_Read(const QString &path);

bool DesktopEntry_Write(const QString &path, const QStringList &lines, QString *error = nullptr);
