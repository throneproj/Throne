#include "include/ui/utils/LucideIcon.h"

#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmapCache>
#include <QSvgRenderer>

namespace Lucide {
    QPixmap pixmap(const QString &name, const QColor &color, int size, qreal dpr) {
        if (dpr <= 0) dpr = qGuiApp != nullptr ? qGuiApp->devicePixelRatio() : 1.0;
        const QString key = QStringLiteral("lucide/%1/%2/%3/%4").arg(name).arg(size).arg(dpr).arg(color.rgba(), 0, 16);
        QPixmap cached;
        if (QPixmapCache::find(key, &cached)) return cached;

        QFile file(QStringLiteral(":/lucide/icon/lucide-svg/%1.svg").arg(name));
        if (!file.open(QIODevice::ReadOnly)) return {};
        QByteArray svg = file.readAll();
        svg.replace("currentColor", color.name(QColor::HexRgb).toUtf8());
        // A hair thinner than Lucide's default 2, which looks heavy at menu sizes.
        svg.replace("stroke-width=\"2\"", "stroke-width=\"1.75\"");

        QSvgRenderer renderer(svg);
        QPixmap pm(QSize(size, size) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        painter.setRenderHint(QPainter::Antialiasing);
        renderer.render(&painter, QRectF(0, 0, size, size));
        painter.end();
        QPixmapCache::insert(key, pm);
        return pm;
    }

    QIcon icon(const QString &name, const QColor &color, const QColor &active, int size) {
        QIcon result;
        for (const qreal dpr : {1.0, 2.0}) {
            const QPixmap normal = pixmap(name, color, size, dpr);
            const QPixmap highlighted = active.isValid() && active != color ? pixmap(name, active, size, dpr) : normal;
            result.addPixmap(normal, QIcon::Normal, QIcon::Off);
            result.addPixmap(highlighted, QIcon::Active, QIcon::Off);
            result.addPixmap(highlighted, QIcon::Normal, QIcon::On);
            result.addPixmap(highlighted, QIcon::Selected, QIcon::Off);
        }
        return result;
    }
}
