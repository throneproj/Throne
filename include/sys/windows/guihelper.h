#pragma once

class QIcon;
class QString;
class QWidget;

void Windows_QWidget_SetForegroundWindow(QWidget* w);

bool Windows_IsInAdmin();

// The path with links resolved and every name in its on-disk case, as the OS reports a running image; empty on failure.
QString Windows_FinalPath(const QString& path);

// What Task Manager shows for a program without an icon of its own; null on failure.
QIcon Windows_DefaultProgramIcon();

// The "Animation effects" accessibility setting; true when it cannot be read.
bool Windows_ClientAreaAnimation();
