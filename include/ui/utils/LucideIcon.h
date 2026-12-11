#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

// Lucide line icons (ISC licence), the set shadcn/ui uses, rendered from the bundled SVGs.
namespace Lucide {
    // `size` is in device-independent pixels; the pixmap carries the screen's pixel ratio.
    QPixmap pixmap(const QString &name, const QColor &color, int size, qreal dpr = 0);

    // Normal and active colours; a menu or button picks the one it needs.
    QIcon icon(const QString &name, const QColor &color, const QColor &active = {}, int size = 16);
}
