#pragma once

#include <QIcon>
#include <QObject>
#include <QString>
#include <QStringList>

// The little picture a browser shows on a tab, for the sites the connections go to.
// It is fetched from the site itself (https://<host>/favicon.ico, never a third-party lookup service),
// only for names, never for bare IP addresses, and kept on disk so a site is asked once.
class SiteIcon : public QObject {
    Q_OBJECT
public:
    static SiteIcon &instance();

    // The cached icon, or a generic globe while it loads or when the site has none. UI thread only.
    [[nodiscard]] QIcon forHost(const QString &host);

    // Whether the host is a name worth asking about (not an IP address, not a local name).
    [[nodiscard]] static bool isLookupable(const QString &host);

signals:
    void iconReady(const QString &host);

private:
    SiteIcon();
    void pump();
    void fetch(const QString &host, const QStringList &candidates, int index);
    void finish(const QString &host);
    struct Impl;
    Impl *d;
};
