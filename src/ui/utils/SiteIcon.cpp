#include "include/ui/utils/SiteIcon.h"

#include "include/global/Configs.hpp"
#include "include/ui/utils/LucideIcon.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPixmap>
#include <QQueue>
#include <QSet>
#include <QUrl>

namespace {
    constexpr int kIconSize = 16;
    constexpr qint64 kMaxIconBytes = 256 * 1024;
    constexpr int kTimeoutMs = 6000;
    constexpr int kMaxParallel = 4;
    constexpr qint64 kRetryAfterSecs = 7 * 24 * 3600;

    // "a.b.example.com" -> "example.com": a second chance when the sub-domain has no icon of its own.
    QString parentDomain(const QString &host) {
        const QStringList labels = host.split(QLatin1Char('.'));
        return labels.size() > 2 ? labels.mid(labels.size() - 2).join(QLatin1Char('.')) : QString();
    }
}

struct SiteIcon::Impl {
    QNetworkAccessManager net;
    QHash<QString, QIcon> icons;
    QSet<QString> missing;   // asked and answered "none" in this run, or recently on disk
    QSet<QString> inFlight;
    QQueue<QString> waiting;
    int running = 0;
    QIcon fallback;

    QString dir() const { return Configs::GetBasePath() + QStringLiteral("/cache/site-icons"); }
    QString okPath(const QString &host) const { return dir() + QLatin1Char('/') + host + QStringLiteral(".png"); }
    QString nonePath(const QString &host) const { return dir() + QLatin1Char('/') + host + QStringLiteral(".none"); }
};

SiteIcon &SiteIcon::instance() {
    static auto *self = new SiteIcon; // never destroyed: icons must not outlive the application object
    return *self;
}

SiteIcon::SiteIcon() : d(new Impl) {
    d->net.setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
    d->net.setTransferTimeout(kTimeoutMs);
}

bool SiteIcon::isLookupable(const QString &host) {
    if (host.isEmpty() || !host.contains(QLatin1Char('.'))) return false;
    QHostAddress address;
    if (address.setAddress(host)) return false;
    static const QStringList localSuffixes{QStringLiteral(".local"), QStringLiteral(".lan"), QStringLiteral(".internal"),
                                           QStringLiteral(".localhost"), QStringLiteral(".arpa")};
    for (const QString &suffix : localSuffixes)
        if (host.endsWith(suffix)) return false;
    return true;
}

QIcon SiteIcon::forHost(const QString &rawHost) {
    const QString host = rawHost.trimmed().toLower();
    if (d->fallback.isNull()) d->fallback = Lucide::icon(QStringLiteral("globe"), QColor(0x8E, 0x8E, 0x93));
    if (!isLookupable(host)) return d->fallback;

    if (const auto it = d->icons.constFind(host); it != d->icons.constEnd()) return it.value();
    if (d->missing.contains(host) || d->inFlight.contains(host)) return d->fallback;

    // Disk first: a site is asked about once, and again only a week after it had nothing.
    if (QFileInfo::exists(d->okPath(host))) {
        const QPixmap pixmap(d->okPath(host));
        if (!pixmap.isNull()) return d->icons.insert(host, QIcon(pixmap)).value();
        d->missing.insert(host); // unreadable file: do not read it again on every paint
        return d->fallback;
    }
    if (const QFileInfo none(d->nonePath(host)); none.exists()) {
        if (none.lastModified().secsTo(QDateTime::currentDateTime()) < kRetryAfterSecs) {
            d->missing.insert(host);
            return d->fallback;
        }
    }

    d->inFlight.insert(host);
    d->waiting.enqueue(host);
    QMetaObject::invokeMethod(this, &SiteIcon::pump, Qt::QueuedConnection);
    return d->fallback;
}

void SiteIcon::finish(const QString &host) {
    d->inFlight.remove(host);
    --d->running;
    emit iconReady(host);
    pump();
}

void SiteIcon::fetch(const QString &host, const QStringList &candidates, int index) {
    if (index >= candidates.size()) {
        QDir().mkpath(d->dir());
        QFile marker(d->nonePath(host));
        if (marker.open(QIODevice::WriteOnly)) marker.close();
        d->missing.insert(host);
        finish(host);
        return;
    }
    QNetworkRequest request(QUrl(QStringLiteral("https://%1/favicon.ico").arg(candidates[index])));
    auto *reply = d->net.get(request);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > kMaxIconBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, host, candidates, index] {
        reply->deleteLater();
        QImage image;
        if (reply->error() == QNetworkReply::NoError) {
            const QByteArray body = reply->read(kMaxIconBytes + 1);
            if (body.size() <= kMaxIconBytes) image = QImage::fromData(body);
        }
        if (image.isNull()) {
            fetch(host, candidates, index + 1);
            return;
        }
        image = image.scaled(kIconSize * 2, kIconSize * 2, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QDir().mkpath(d->dir());
        image.save(d->okPath(host), "PNG");
        d->icons.insert(host, QIcon(QPixmap::fromImage(image)));
        finish(host);
    });
}

void SiteIcon::pump() {
    while (d->running < kMaxParallel && !d->waiting.isEmpty()) {
        const QString host = d->waiting.dequeue();
        ++d->running;
        QStringList candidates{host};
        if (const QString parent = parentDomain(host); !parent.isEmpty()) candidates << parent;
        fetch(host, candidates, 0);
    }
}
