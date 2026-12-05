#include "include/ui/utils/ProcessIcon.h"

#include <QFileIconProvider>
#include <QFileInfo>
#include <QHash>

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include <QGuiApplication>
#include <QIconEngine>
#include <QPainter>

#include <array>
#include <utility>
#endif

#ifdef Q_OS_WIN
#include "include/sys/windows/guihelper.h"
#endif

namespace {
    // Never destroyed: icons must not outlive the application object at exit.
    QFileIconProvider &processIconProvider() {
        static auto *provider = new QFileIconProvider;
        return *provider;
    }

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    class CachedFileIconEngine;

    // Never destroyed, like the cached icons that own the engines.
    QList<CachedFileIconEngine *> &cachedFileIconEngines() {
        static auto *engines = new QList<CachedFileIconEngine *>;
        return *engines;
    }

    // Qt's Windows file icons, and its macOS ones before 6.11, ask the system for the image on every paint.
    class CachedFileIconEngine final : public QIconEngine {
    public:
        explicit CachedFileIconEngine(QIcon icon) : inner(std::move(icon)) { cachedFileIconEngines() << this; }

        ~CachedFileIconEngine() override { cachedFileIconEngines().removeOne(this); }

        void paint(QPainter *painter, const QRect &rect, QIcon::Mode, QIcon::State) override {
            const qreal scale = painter->device() != nullptr ? painter->device()->devicePixelRatio() : qApp->devicePixelRatio();
            painter->drawPixmap(rect, devicePixmap((QSizeF(rect.size()) * scale).toSize()));
        }

        QPixmap pixmap(const QSize &size, QIcon::Mode, QIcon::State) override { return devicePixmap(size); }

        QPixmap scaledPixmap(const QSize &size, QIcon::Mode, QIcon::State, qreal scale) override {
            // Logical pixels since Qt 6.8, device pixels before.
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
            return devicePixmap((QSizeF(size) * scale).toSize());
#else
            Q_UNUSED(scale)
            return devicePixmap(size);
#endif
        }

        // Forwarded without a lookup: completers size every row through these.
        QSize actualSize(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
            return inner.actualSize(size, mode, state);
        }

        QList<QSize> availableSizes(QIcon::Mode mode, QIcon::State state) override { return inner.availableSizes(mode, state); }

        bool isNull() override { return inner.isNull(); }

        QString key() const override { return QStringLiteral("CachedFileIconEngine"); }

        QIconEngine *clone() const override { return new CachedFileIconEngine(inner); }

        void dropPixmaps() { recent = {}; }

    private:
        QPixmap devicePixmap(const QSize &size) {
            for (const auto &[recentSize, recentPixmap] : recent) {
                if (recentSize == size && !recentPixmap.isNull()) return recentPixmap;
            }
            QPixmap fresh = inner.pixmap(size, 1.0);
            // Null when the system gave up on the lookup; the next paint asks again.
            if (!fresh.isNull()) {
                recent[1] = std::move(recent[0]);
                recent[0] = {size, fresh};
            }
            return fresh;
        }

        QIcon inner;
        std::array<std::pair<QSize, QPixmap>, 2> recent;
    };

    QIcon withCachedPixmaps(QIcon icon) {
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 11, 0)
        return icon;
#else
        if (icon.isNull()) return icon;
        return QIcon(new CachedFileIconEngine(std::move(icon)));
#endif
    }
#endif

    QIcon genericProgramIcon() {
#ifdef Q_OS_WIN
        if (QIcon icon = Windows_DefaultProgramIcon(); !icon.isNull()) return icon;
#elif !defined(Q_OS_MACOS)
        const QString executable = QStringLiteral("application-x-executable");
        if (QIcon::hasThemeIcon(executable)) return QIcon::fromTheme(executable);
#endif
        return processIconProvider().icon(QAbstractFileIconProvider::File);
    }

    QIcon lookupProgramIcon(const QString &path) {
        if (path.isEmpty()) return {};
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // A missing file would give an icon that paints nothing.
        if (!QFileInfo::exists(path)) return {};
#ifdef Q_OS_MACOS
        // Only a bundle carries the app's icon, and a helper app nested inside another one shows the outer one.
        if (const qsizetype bundle = path.indexOf(QStringLiteral(".app/"), 0, Qt::CaseInsensitive); bundle > 0)
            return withCachedPixmaps(processIconProvider().icon(QFileInfo(path.left(bundle + 4))));
#endif
        return withCachedPixmaps(processIconProvider().icon(QFileInfo(path)));
#else
        // Binaries carry no icon here, and icon themes usually name an app's icon after its binary.
        const QString name = QFileInfo(path).fileName();
        for (const QString &candidate : {name, name.toLower()}) {
            if (QIcon::hasThemeIcon(candidate)) return QIcon::fromTheme(candidate);
        }
        return {};
#endif
    }
} // namespace

QIcon ProcessIcon::ForPath(const QString &path) {
    static auto *cache = new QHash<QString, QIcon>;
    if (const auto cached = cache->constFind(path); cached != cache->cend()) return *cached;
    QIcon icon = lookupProgramIcon(path);
    if (icon.isNull()) {
        static const auto *generic = new QIcon(genericProgramIcon());
        icon = *generic;
    }
    cache->insert(path, icon);
    return icon;
}

void ProcessIcon::DropCachedPixmaps() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    for (auto *engine : std::as_const(cachedFileIconEngines())) engine->dropPixmaps();
#endif
}
