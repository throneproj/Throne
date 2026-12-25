#include "include/global/HTTPRequestHelper.hpp"

#include <QNetworkProxy>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslSocket>
#include <QElapsedTimer>
#include <QFile>
#include <QEventLoop>
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>
#include <QUrl>

#include "include/api/DataStream.h"
#include "include/api/RPC.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Configs.hpp"
#include "include/global/LocalNetwork.hpp"
#include "include/sys/KillSwitch.hpp"

namespace Configs_network {
    namespace {
        constexpr int kHttpGetIdleTimeoutMs = 10000;
        constexpr int kDownloadAssetIdleTimeoutMs = 30000;
        constexpr int kDownloadAssetBatchBytes = 1024 * 1024;
        constexpr int kDownloadAssetProgressIntervalMs = 100;
        // Outlasts dialling the data stream plus headerTimeout in the core's internal/fetch.
        constexpr int kCoreFetchHeadersTimeoutMs = 45000;
        constexpr int kCoreFetchStreamGraceMs = 10000;

        QMutex downloadProgressSinkMutex;
        NetworkRequestHelper::DownloadProgressSink downloadProgressSink;

        NetworkRequestHelper::DownloadProgressSink loadDownloadProgressSink() {
            QMutexLocker locker(&downloadProgressSinkMutex);
            return downloadProgressSink;
        }

        // The sink is looked up again on the main thread, so one cleared meanwhile is never called.
        void reportDownloadProgress(const DownloadProgressReport &report, bool show) {
            if (!loadDownloadProgressSink()) return;
            runOnUiThread([report, show] {
                if (const auto sink = loadDownloadProgressSink()) sink(report, show);
            });
        }

        // Follows whether the current hop's TLS handshake came as far as the certificate, which rules out qtTlsIncapable.
        void watchTls(QNetworkReply *reply, bool insecure, bool *sawCertificate) {
            QObject::connect(reply, &QNetworkReply::encrypted, reply, [sawCertificate] { *sawCertificate = true; });
            QObject::connect(reply, &QNetworkReply::redirected, reply, [sawCertificate] { *sawCertificate = false; });
            QObject::connect(reply, &QNetworkReply::sslErrors, reply, [sawCertificate, insecure](const QList<QSslError> &errors) {
                *sawCertificate = true;
                QStringList error_str;
                for (const auto &err: errors) {
                    error_str << err.errorString();
                }
                MW_show_log(QString("SSL Errors: %1 %2").arg(error_str.join(","), insecure ? "(Ignored)" : ""));
            });
        }

        // Whether the request failed because Qt's TLS cannot talk to the server, and not over the certificate or the network.
        bool qtTlsIncapable(const QNetworkReply *reply, bool sawCertificate) {
            if (reply->error() == QNetworkReply::NoError || sawCertificate || reply->url().scheme() != QLatin1String("https")) return false;
            if (reply->error() == QNetworkReply::SslHandshakeFailedError) return true;
            // Without a backend none is supported.
            if (!QSslSocket::isProtocolSupported(reply->request().sslConfiguration().protocol())) return true;
            // Qt on macOS stops at TLS 1.2, and some servers hang up on that without an alert.
            return reply->error() == QNetworkReply::RemoteHostClosedError && !QSslSocket::isProtocolSupported(QSsl::TlsV1_3);
        }

        // Repeats a Qt request through the core, starting at url. Fills in all of *response but data: onData takes the body in
        // pieces with its full size (-1 = unknown), and stops the transfer by returning false.
        // False when the core could not be asked, which leaves *response alone.
        bool fetchThroughCore(const QUrl &url, const QNetworkRequest &request, bool viaMixedInbound, int idleTimeoutMs, HTTPResponse *response,
                              const std::function<bool(const QByteArray &data, qint64 total)> &onData) {
            // The kill switch lets the core out, so only the running profile may carry this.
            if (!viaMixedInbound && Sys::KillSwitch::BlocksAppTraffic()) return false;
            if (API::defaultClient == nullptr || !API::defaultClient->IsConnected()) return false;
            API::DataStream stream;
            if (!stream.listen()) return false;

            const auto addHeader = [](libcore::HttpFetchRequest &fetch, const QByteArray &name, const QByteArray &value) {
                libcore::HttpHeader header;
                header.name = name.toStdString();
                const auto *bytes = reinterpret_cast<const std::byte *>(value.constData());
                header.value = std::vector<std::byte>(bytes, bytes + value.size());
                fetch.headers.push_back(std::move(header));
            };
            const auto ssl = request.sslConfiguration();
            libcore::HttpFetchRequest fetch;
            fetch.url = url.toEncoded(QUrl::RemoveFragment).toStdString();
            if (viaMixedInbound) fetch.proxy = MixedInboundProxyUrl().toStdString();
            for (const auto &name : request.rawHeaderList()) addHeader(fetch, name, request.rawHeader(name));
            // Qt's own default.
            if (!request.hasRawHeader("User-Agent")) addHeader(fetch, "User-Agent", "Mozilla/5.0");
            fetch.insecure = ssl.peerVerifyMode() == QSslSocket::VerifyNone;
            fetch.http1_only = !request.attribute(QNetworkRequest::Http2AllowedAttribute, true).toBool();
            if (ssl.protocol() == QSsl::TlsV1_2) fetch.tls_version = "1.2";
            else if (ssl.protocol() == QSsl::TlsV1_3) fetch.tls_version = "1.3";
            fetch.idle_timeout_ms = idleTimeoutMs;
            fetch.body = stream.request();

            bool rpcOK = false;
            const auto reply = API::defaultClient->HttpFetch(&rpcOK, fetch, kCoreFetchHeadersTimeoutMs);
            if (!rpcOK) return false;
            response->error = QString::fromStdString(reply.error.value_or(""));
            response->status = reply.status.value_or(0);
            response->header.clear();
            for (const auto &header : reply.headers) {
                const auto value = header.value.value_or(std::vector<std::byte>());
                response->header.append({QByteArray::fromStdString(header.name.value_or("")),
                                         QByteArray(reinterpret_cast<const char *>(value.data()), static_cast<qsizetype>(value.size()))});
            }
            if (!response->error.isEmpty()) return true;

            const qint64 total = reply.content_length.value_or(-1);
            QByteArray data;
            while (true) {
                switch (stream.read(&data, idleTimeoutMs + kCoreFetchStreamGraceMs)) {
                    case API::DataStream::Status::Data:
                        if (!onData(data, total)) return true;
                        break;
                    case API::DataStream::Status::End:
                        return true;
                    case API::DataStream::Status::Failed:
                        response->error = stream.error().isEmpty() ? QObject::tr("Failed to reach the core.") : stream.error();
                        return true;
                }
            }
        }

        void httpGetThroughCore(const QUrl &url, const QNetworkRequest &request, bool viaMixedInbound, qint64 maxBytes, HTTPResponse *result) {
            QByteArray body;
            bool tooLarge = false;
            const bool asked = fetchThroughCore(url, request, viaMixedInbound, kHttpGetIdleTimeoutMs, result, [&](const QByteArray &data, qint64) {
                body += data;
                tooLarge = maxBytes > 0 && body.size() > maxBytes;
                return !tooLarge;
            });
            if (!asked) return;
            result->data.clear();
            if (tooLarge) {
                result->error = QObject::tr("Response larger than %1 MB").arg(maxBytes / (1024 * 1024));
                return;
            }
            if (result->error.isEmpty() && result->status >= 400) {
                result->error = QObject::tr("Download failed: server returned HTTP status %1.").arg(result->status);
            }
            result->data = std::move(body);
        }

        // Collects a download next to its final name and moves it there once complete.
        class AssetFile {
        public:
            explicit AssetFile(const QString &path) : path_(path), tmp_(path + ".tmp") {}

            // False once a write failed.
            bool write(const char *data, qint64 size) {
                if (openFailed_ || writeFailed_) return false;
                if (!tmp_.isOpen() && !tmp_.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Unbuffered)) {
                    openFailed_ = true;
                    return false;
                }
                if (tmp_.write(data, size) != size) {
                    writeFailed_ = true;
                    return false;
                }
                written_ += size;
                return true;
            }

            [[nodiscard]] bool failed() const { return openFailed_ || writeFailed_; }

            [[nodiscard]] qint64 written() const { return written_; }

            // Keeps the file, or removes it and says why. A failure to write ends the transfer too, so it comes first.
            QString finish(const QString &transferError, int httpStatus) {
                QString error;
                if (openFailed_) error = QObject::tr("Could not open file.");
                else if (writeFailed_) error = QObject::tr("Could not write file.");
                else if (!transferError.isEmpty()) error = transferError;
                else if (httpStatus != 0 && (httpStatus < 200 || httpStatus >= 300)) {
                    error = QObject::tr("Download failed: server returned HTTP status %1.").arg(httpStatus);
                } else if (written_ == 0) error = QObject::tr("Download failed: the server returned an empty response.");
                if (!error.isEmpty()) {
                    tmp_.remove();
                    return error;
                }
                tmp_.close();
                QFile::remove(path_);
                if (!tmp_.rename(path_)) {
                    tmp_.remove();
                    return QObject::tr("Could not save downloaded file.");
                }
                return {};
            }

        private:
            QString path_;
            QFile tmp_;
            qint64 written_ = 0;
            bool openFailed_ = false;
            bool writeFailed_ = false;
        };
    } // namespace

    QNetworkProxy MixedInboundProxy() {
        const auto &settings = Configs::dataManager->settingsRepo;
        QNetworkProxy p;
        p.setType(QNetworkProxy::HttpProxy);
        p.setHostName(LocalNetwork::InboundConnectHost());
        p.setPort(settings->inbound_socks_port);
        if (settings->inbound_auth) {
            p.setUser(settings->inbound_user);
            p.setPassword(settings->inbound_pass);
        }
        return p;
    }

    QString MixedInboundProxyUrl() {
        const auto &settings = Configs::dataManager->settingsRepo;
        QString host = LocalNetwork::InboundConnectHost();
        if (host.contains(':')) host = "[" + host + "]";
        QString credentials;
        if (settings->inbound_auth) {
            credentials = QString::fromLatin1(QUrl::toPercentEncoding(settings->inbound_user)) + ":" +
                          QString::fromLatin1(QUrl::toPercentEncoding(settings->inbound_pass)) + "@";
        }
        return "http://" + credentials + host + ":" + QString::number(settings->inbound_socks_port);
    }

    bool RequestUsesMixedInbound(bool useProxy, QString *error) {
        const auto &settings = Configs::dataManager->settingsRepo;
        const bool guarded = Sys::KillSwitch::BlocksAppTraffic();
        if (!settings->net_use_proxy && !settings->spmode_system_proxy && !useProxy && !guarded) return false;
        if (Engine::Lifecycle::RunningProfileId() < 0) {
            *error = guarded ? QObject::tr("The kill switch blocks this request while no profile is running.")
                             : QObject::tr("Request with proxy but no profile started.");
            return false;
        }
        if (!settings->disable_mixed_inbound) return true;
        if (!settings->spmode_vpn) *error = QObject::tr("Request with proxy but the mixed inbound is disabled and Tun mode is off.");
        return false;
    }

    void NetworkRequestHelper::SetDownloadProgressSink(DownloadProgressSink sink) {
        QMutexLocker locker(&downloadProgressSinkMutex);
        downloadProgressSink = std::move(sink);
    }

    HTTPResponse NetworkRequestHelper::HttpGet(const QString &url, bool useProxy) {
        HttpGetOptions options;
        options.useProxy = useProxy;
        return HttpGet(url, options);
    }

    HTTPResponse NetworkRequestHelper::HttpGet(const QString &url, const HttpGetOptions &options) {
        const qint64 maxBytes = options.maxBytes;
        QNetworkRequest request;
        QNetworkAccessManager accessManager;
        accessManager.setTransferTimeout(kHttpGetIdleTimeoutMs);
        request.setUrl(url);
        QString proxyError;
        const bool viaMixedInbound = RequestUsesMixedInbound(options.useProxy, &proxyError);
        if (viaMixedInbound) accessManager.setProxy(MixedInboundProxy());
        else if (!proxyError.isEmpty()) return HTTPResponse{proxyError};
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, options.http2);
        request.setHeader(QNetworkRequest::KnownHeaders::UserAgentHeader,
                          options.userAgent.isEmpty() ? Configs::dataManager->settingsRepo->GetUserAgent() : options.userAgent);
        const bool insecure = Configs::dataManager->settingsRepo->net_insecure && !options.strictTls;
        auto ssl = request.sslConfiguration();
        ssl.setProtocol(options.tlsProtocol);
        if (insecure) ssl.setPeerVerifyMode(QSslSocket::PeerVerifyMode::VerifyNone);
        request.setSslConfiguration(ssl);
        for (const auto &[name, value] : options.headers) request.setRawHeader(name, value);
        if (request.url().scheme() == QLatin1String("https") && !QSslSocket::isProtocolSupported(options.tlsProtocol)) {
            HTTPResponse result{QObject::tr("The selected TLS version is not supported on this system.")};
            httpGetThroughCore(request.url(), request, viaMixedInbound, maxBytes, &result);
            return result;
        }
        auto _reply = accessManager.get(request);
        bool sawCertificate = false;
        watchTls(_reply, insecure, &sawCertificate);
        QByteArray body;
        bool tooLarge = false;
        connect(_reply, &QNetworkReply::readyRead, _reply, [&] {
            if (body.isEmpty()) {
                const auto expected = _reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
                const qint64 reserveCap = maxBytes > 0 ? maxBytes : 256LL * 1024 * 1024;
                if (expected > 0 && expected <= reserveCap) body.reserve(static_cast<qsizetype>(expected));
            }
            body += _reply->readAll();
            if (maxBytes > 0 && body.size() > maxBytes) {
                tooLarge = true;
                _reply->abort();
            }
        });
        QEventLoop loop;
        connect(_reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        body += _reply->readAll();

        HTTPResponse result;
        result.header = _reply->rawHeaderPairs();
        result.status = _reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (tooLarge) {
            result.error = QObject::tr("Response larger than %1 MB").arg(maxBytes / (1024 * 1024));
        } else {
            result.error = _reply->error() == QNetworkReply::NetworkError::NoError ? "" : _reply->errorString();
            result.data = std::move(body);
        }
        if (qtTlsIncapable(_reply, sawCertificate)) {
            MW_show_log(QString("Qt could not set up TLS (%1), trying through the core").arg(_reply->errorString()));
            httpGetThroughCore(_reply->url(), request, viaMixedInbound, maxBytes, &result);
        }
        _reply->deleteLater();
        return result;
    }

    QString NetworkRequestHelper::GetHeader(const QList<QPair<QByteArray, QByteArray>> &header, const QString &name) {
        const QByteArray needle = name.toLatin1();
        for (const auto &p: header) {
            if (p.first.compare(needle, Qt::CaseInsensitive) == 0) return p.second;
        }
        return {};
    }

    QString NetworkRequestHelper::DownloadAsset(const QString &url, const QString &fileName, bool useProxy, bool strictTls) {
        QNetworkRequest request;
        QNetworkAccessManager accessManager;
        accessManager.setTransferTimeout(kDownloadAssetIdleTimeoutMs);
        request.setUrl(url);
        QString proxyError;
        const bool viaMixedInbound = RequestUsesMixedInbound(useProxy, &proxyError);
        if (viaMixedInbound) accessManager.setProxy(MixedInboundProxy());
        else if (!proxyError.isEmpty()) return proxyError;
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        const bool insecure = Configs::dataManager->settingsRepo->net_insecure && !strictTls;
        if (insecure) {
            QSslConfiguration c;
            c.setPeerVerifyMode(QSslSocket::PeerVerifyMode::VerifyNone);
            request.setSslConfiguration(c);
        }

        auto _reply = accessManager.get(request);
        bool sawCertificate = false;
        watchTls(_reply, insecure, &sawCertificate);
        connect(_reply, &QNetworkReply::downloadProgress, _reply, [&](qint64 bytesReceived, qint64 bytesTotal)
        {
            reportDownloadProgress(DownloadProgressReport{fileName, bytesReceived, bytesTotal}, true);
        });

        AssetFile file(Configs::GetBasePath() + "/" + fileName);
        QByteArray batch;
        const auto drain = [&](qint64 least) {
            const int status = _reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (file.failed() || (status != 0 && (status < 200 || status >= 300))) return;
            while (_reply->bytesAvailable() >= least) {
                if (batch.isEmpty()) batch.resize(kDownloadAssetBatchBytes);
                const qint64 n = _reply->read(batch.data(), batch.size());
                if (n <= 0) return;
                if (!file.write(batch.constData(), n)) {
                    _reply->abort();
                    return;
                }
            }
        };
        connect(_reply, &QNetworkReply::readyRead, _reply, [&] { drain(kDownloadAssetBatchBytes); });
        QEventLoop loop;
        connect(_reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        if (_reply->error() == QNetworkReply::NetworkError::NoError) drain(1);

        QString error;
        int httpStatus = _reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QVariant contentLength = _reply->header(QNetworkRequest::ContentLengthHeader);
        if (_reply->error() == QNetworkReply::NetworkError::TimeoutError || _reply->error() == QNetworkReply::NetworkError::OperationCanceledError) {
            // Older Qt ends an idle transfer as a cancel; our own aborts follow a failed write, which AssetFile reports.
            error = QObject::tr("Download stalled: no data arrived for %1 seconds.").arg(kDownloadAssetIdleTimeoutMs / 1000);
        } else if (_reply->error() != QNetworkReply::NetworkError::NoError) {
            error = _reply->errorString();
        } else if (httpStatus / 100 == 2 && file.written() > 0 && contentLength.isValid() && contentLength.toLongLong() != file.written()) {
            // Qt strips the header from a body it decompresses itself.
            error = QObject::tr("Download failed: the file arrived incomplete.");
        }
        // A connection kept across a redirect makes no new handshake, so data can have arrived without a certificate being seen.
        if (file.written() == 0 && qtTlsIncapable(_reply, sawCertificate)) {
            MW_show_log(QString("Qt could not set up TLS (%1), trying through the core").arg(_reply->errorString()));
            HTTPResponse response;
            QElapsedTimer sinceReport;
            const bool asked = fetchThroughCore(_reply->url(), request, viaMixedInbound, kDownloadAssetIdleTimeoutMs, &response,
                                                [&](const QByteArray &data, qint64 total) {
                if (response.status < 200 || response.status >= 300 || !file.write(data.constData(), data.size())) return false;
                if (!sinceReport.isValid() || sinceReport.hasExpired(kDownloadAssetProgressIntervalMs)) {
                    reportDownloadProgress(DownloadProgressReport{fileName, file.written(), total}, true);
                    sinceReport.start();
                }
                return true;
            });
            if (asked) {
                error = response.error;
                httpStatus = response.status;
            }
        }
        reportDownloadProgress({}, false);
        _reply->deleteLater();
        return file.finish(error, httpStatus);
    }

} // namespace Configs_network
