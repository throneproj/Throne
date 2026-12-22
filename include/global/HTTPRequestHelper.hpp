#pragma once

#include <QObject>
#include <QSsl>
#include <functional>

class QNetworkProxy;

namespace Configs_network {
    struct HTTPResponse {
        QString error;
        QByteArray data;
        QList<QPair<QByteArray, QByteArray>> header;
        // HTTP status; 0 when no response arrived.
        int status = 0;
    };

    struct DownloadProgressReport
    {
        QString fileName;
        qint64 downloadedSize;
        qint64 totalSize;
    };

    struct HttpGetOptions {
        bool useProxy = false;
        // > 0 aborts the transfer once the body exceeds it and reports an error.
        qint64 maxBytes = 0;
        // Empty sends the global User-Agent.
        QString userAgent;
        QList<QPair<QByteArray, QByteArray>> headers;
        QSsl::SslProtocol tlsProtocol = QSsl::SecureProtocols;
        bool http2 = true;
        // Verifies the certificate even when net_insecure is on.
        bool strictTls = false;
    };

    // Whether an app request goes through the mixed inbound. With net_use_proxy, the system proxy mode, useProxy or an armed
    // kill switch it needs a running profile, and without the mixed inbound a running Tun Mode captures the request instead.
    // False with *error set when nothing can proxy it.
    bool RequestUsesMixedInbound(bool useProxy, QString *error);

    // The proxy to set when RequestUsesMixedInbound says yes.
    QNetworkProxy MixedInboundProxy();

    // The same proxy as "http://[user:pass@]host:port", for requests the core makes.
    QString MixedInboundProxyUrl();

    class NetworkRequestHelper : QObject {
        Q_OBJECT

        explicit NetworkRequestHelper(QObject *parent) : QObject(parent){};

        ~NetworkRequestHelper() override = default;
        ;

    public:
        // Both downloads go through Qt, and through the core when Qt's TLS cannot reach the server. Worker threads only.
        static HTTPResponse HttpGet(const QString &url, bool useProxy = false);

        static HTTPResponse HttpGet(const QString &url, const HttpGetOptions &options);

        static QString GetHeader(const QList<QPair<QByteArray, QByteArray>> &header, const QString &name);

        static QString DownloadAsset(const QString &url, const QString &fileName, bool useProxy = false, bool strictTls = false);

        // Receives DownloadAsset progress on the main thread: show false ends the report. Without a sink nothing is reported.
        using DownloadProgressSink = std::function<void(const DownloadProgressReport &report, bool show)>;

        static void SetDownloadProgressSink(DownloadProgressSink sink);
    };
} // namespace Configs_network

using namespace Configs_network;
