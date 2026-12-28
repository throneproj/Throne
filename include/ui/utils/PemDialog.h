#pragma once

#include <QString>
#include <QStringList>

#include <functional>

#include "include/configs/common/Pem.h"

class QPushButton;
class QWidget;

// The paste box of a certificate or key, which a file can fill too; false when cancelled.
bool EditPemText(QWidget *parent, const QString &title, Configs::Pem::Kind kind, QStringList &lines);

// A click on the button opens the box; changed() runs once it is accepted.
void SetupPemButton(QPushButton *button, const QString &title, Configs::Pem::Kind kind, QStringList &lines, std::function<void()> changed);
