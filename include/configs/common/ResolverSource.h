#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

#include <memory>

namespace Configs {
    // The IP list is read when a config is built, never stored in it.
    struct ResolverSource {
        QStringList lines;
        int ipListId = -1;

        // Only blank and # lines, and no IP list.
        [[nodiscard]] bool IsEmpty() const;

        bool operator==(const ResolverSource &other) const = default;
    };

    enum class ResolverFlavor {
        Dnstt,
        // Dnstt resolvers for both VayDNS modes, under a lower limit.
        VayDns,
        MasterDns,
        // Lines and list entries become xdns mask addresses: no scheme means udp://, no udp or tcp port means 53.
        Xdns,
    };

    struct ResolverBuild {
        QJsonArray resolvers;
        QString error;
        // Addresses past ResolverLimit(), left out by the build or, for MasterDNS, by the core.
        qint64 skipped = 0;
    };

    // An empty source builds as system, except for Xdns, which builds as empty.
    ResolverBuild BuildResolvers(const ResolverSource &source, ResolverFlavor flavor, const QString &owner, int domains = 1);

    // The most resolvers used, in order: typed lines first, then the IP list; MasterDNS shares its pair limit among the domains.
    int ResolverLimit(ResolverFlavor flavor, int domains = 1);

    QString DnsttResolverObjectLine(const QJsonObject &object, bool *tcpFallback, QString *why);

    QStringList ImportResolverLines(const QStringList &lines, ResolverFlavor flavor, const QString &field);

    // The address BuildResolvers gives an Xdns line; "" when the line adds none.
    QString XdnsResolverAddress(const QString &line);

    struct ResolverSourceCache;

    // Nested scopes on one thread share the outermost; without one every build reads its lists afresh and logs nothing.
    class ResolverSourceScope {
    public:
        ResolverSourceScope();
        ~ResolverSourceScope();
        ResolverSourceScope(const ResolverSourceScope &) = delete;
        ResolverSourceScope &operator=(const ResolverSourceScope &) = delete;

    private:
        std::unique_ptr<ResolverSourceCache> cache_;
        ResolverSourceCache *previous_;
    };

    namespace Checks {
        // A tls:// or https:// line takes ?sni=, insecure=, fp= and alpn= options, which become its own tls object.
        QString DnsttResolverLine(const QString &line);
        QString MasterDnsResolverLine(const QString &line);
        QString XdnsResolverLine(const QString &line);
    }
}
