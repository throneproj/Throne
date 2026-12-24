#pragma once

#include <QString>
#include <QStringList>

#include "include/configs/common/Pem.h"

class QWidget;

// The paste box of a certificate or key, which a file can fill too; false when cancelled.
bool EditPemText(QWidget *parent, const QString &title, Configs::Pem::Kind kind, QStringList &lines);
