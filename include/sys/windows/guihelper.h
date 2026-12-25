#pragma once

#include <QStringList>

class QPixmap;
class QWidget;

void Windows_QWidget_SetForegroundWindow(QWidget* w);

bool Windows_IsInAdmin();

// The path with links resolved and every name in its on-disk case, as the OS reports a running image; empty on failure.
QString Windows_FinalPath(const QString& path);

// One string for a task or a registry command: options as they are, paths in quotes.
QString Windows_JoinArguments(const QStringList& arguments);

// The program's icon in device pixels, or what Task Manager shows for one without an icon; null on failure.
QPixmap Windows_ProgramPixmap(const QString& path, int size);

// The "Animation effects" accessibility setting; true when it cannot be read.
bool Windows_ClientAreaAnimation();
