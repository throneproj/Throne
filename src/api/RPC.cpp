#include "include/api/RPC.h"
#include <utility>

#include "include/global/Configs.hpp"

#include <QCoreApplication>
#include <QLocalSocket>
#include <QDataStream>
#include <QAtomicInt>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QThread>

#include <mutex>
#include <condition_variable>
#include <chrono>
#include <atomic>
#include <exception>
#include <memory>

namespace API {

    namespace {
        // spb throws on malformed input; uncaught on a worker QThread that would terminate the process.
        template <typename T>
        bool tryDeserialize(const std::vector<uint8_t> &resp, T &out) {
            try {
                out = spb::pb::deserialize<T>(resp);
                return true;
            } catch (const std::exception &e) {
                MW_show_log(QString("[RPC] dropped malformed response: ") + e.what());
                return false;
            } catch (...) {
                MW_show_log("[RPC] dropped malformed response");
                return false;
            }
        }
    }

    // Wire format (LE): req = [u32 id][u16 nameLen][name][u32 dataLen][data]; rsp = [u32 id][u8 status 0=OK][u32 dataLen][data]
    // `sock`/`read_buf` are io_thread-only: every socket access is queued to `io_anchor`, so Reconnect's swap cannot race a write.
    // PendingCall is shared_ptr-owned by both Call() and `pending`, so a timed-out Call() cannot destroy it while io_thread notifies.
    class Client::LocalSocketChannel {

        struct PendingCall {
            std::mutex          mu;
            std::condition_variable cv;
            bool                done   = false;
            quint8              status = 1;
            QByteArray          data;
        };

        QThread      *io_thread;
        QObject      *io_anchor;
        QLocalSocket *sock = nullptr;
        QByteArray    read_buf;

        QAtomicInt    next_id{1};
        std::mutex    pending_mu;
        QMap<quint32, std::shared_ptr<PendingCall>> pending;

        std::atomic<bool> connected_{false};

        static constexpr int kIOTimeoutMs = 30000;

    public:
        static constexpr int CallOK = 0;
        static constexpr int CallNotConnected = -1919;

    private:

        void onReadyRead() {
            if (sock == nullptr) return;
            read_buf += sock->readAll();
            processBuffer();
        }

        void wakeAllWithError() {
            std::lock_guard<std::mutex> lock(pending_mu);
            connected_.store(false, std::memory_order_release);
            for (auto &call : pending) {
                std::lock_guard<std::mutex> cg(call->mu);
                call->done = true;
                call->cv.notify_one();
            }
            pending.clear();
        }

        void processBuffer() {
            // Response header: 4 (reqId) + 1 (status) + 4 (dataLen) = 9 bytes
            while (read_buf.size() >= 9) {
                quint32 reqId, dataLen;
                quint8  status;
                {
                    QDataStream ds(read_buf);
                    ds.setByteOrder(QDataStream::LittleEndian);
                    ds >> reqId >> status >> dataLen;
                }

                qint64 totalSize = qint64(9) + dataLen;
                if (read_buf.size() < totalSize) break;

                QByteArray data = read_buf.mid(9, static_cast<int>(dataLen));
                read_buf.remove(0, totalSize);

                std::shared_ptr<PendingCall> call;
                {
                    std::lock_guard<std::mutex> lock(pending_mu);
                    call = pending.value(reqId, nullptr);
                    if (call) pending.remove(reqId);
                }
                if (call) {
                    // Hold call->mu across the notify: a waking Call() must not destroy the cv mid-notification.
                    std::lock_guard<std::mutex> cg(call->mu);
                    call->status = status;
                    call->data   = std::move(data);
                    call->done   = true;
                    call->cv.notify_one();
                }
            }
        }

    public:
        LocalSocketChannel() {
            io_thread = new QThread;
            io_anchor = new QObject;
            io_anchor->moveToThread(io_thread);
            io_thread->start();
        }

        ~LocalSocketChannel() {
            wakeAllWithError();

            QMetaObject::invokeMethod(io_anchor, [this]() {
                if (sock) {
                    sock->close();
                    delete sock;
                    sock = nullptr;
                }
                io_thread->quit();
            }, Qt::QueuedConnection);

            io_thread->wait();
            delete io_anchor;
            delete io_thread;
        }

        // Must be called on the thread that currently owns `newSock`.
        void Reconnect(QLocalSocket *newSock) {
            wakeAllWithError();

            newSock->setParent(nullptr);
            newSock->moveToThread(io_thread);

            // Queued before any later write dispatch (FIFO), so writes issued after Reconnect always hit the new socket.
            QMetaObject::invokeMethod(io_anchor, [this, newSock]() {
                if (sock) {
                    sock->disconnect(io_anchor);
                    sock->close();
                    sock->deleteLater();
                }
                sock = newSock;
                read_buf.clear();
                QObject::connect(sock, &QLocalSocket::readyRead, io_anchor,
                    [this]() { onReadyRead(); });
                QObject::connect(sock, &QLocalSocket::disconnected, io_anchor,
                    [this]() { wakeAllWithError(); });
                if (sock->bytesAvailable() > 0) onReadyRead();
            }, Qt::QueuedConnection);

            connected_.store(true, std::memory_order_release);
        }

        bool IsConnected() const {
            return connected_.load(std::memory_order_acquire);
        }

        int Call(const QString &methodName, const std::string &req,
                 std::vector<uint8_t> &rsp, int timeout_ms = 0) {
            const int ms = (timeout_ms > 0) ? timeout_ms : kIOTimeoutMs;

            quint32 reqId = static_cast<quint32>(next_id.fetchAndAddOrdered(1));

            auto methodBytes = methodName.toUtf8();
            auto reqBytes    = QByteArray::fromStdString(req);

            QByteArray frame;
            {
                QDataStream ds(&frame, QIODevice::WriteOnly);
                ds.setByteOrder(QDataStream::LittleEndian);
                ds << reqId;
                ds << static_cast<quint16>(methodBytes.size());
                ds.writeRawData(methodBytes.constData(), methodBytes.size());
                ds << static_cast<quint32>(reqBytes.size());
                ds.writeRawData(reqBytes.constData(), reqBytes.size());
            }

            // Must be registered before the write is dispatched, or the response can beat us to `pending`.
            auto call = std::make_shared<PendingCall>();
            {
                std::lock_guard<std::mutex> lock(pending_mu);
                // Under the lock: nothing wakes a call that registers after wakeAllWithError().
                if (!connected_.load(std::memory_order_acquire)) return CallNotConnected;
                pending[reqId] = call;
            }

            QMetaObject::invokeMethod(io_anchor, [this, frame]() {
                if (sock) sock->write(frame);
            }, Qt::QueuedConnection);

            std::unique_lock<std::mutex> lock(call->mu);
            bool ok = call->cv.wait_for(lock,
                std::chrono::milliseconds(ms),
                [&call] { return call->done; });
            lock.unlock();   // never hold call->mu while taking pending_mu

            if (!ok) {
                // Timed out — reclaim our slot unless processBuffer took it.
                bool claimedByReader = false;
                {
                    std::lock_guard<std::mutex> plock(pending_mu);
                    if (pending.remove(reqId) == 0) claimedByReader = true;
                }
                if (claimedByReader) {
                    lock.lock();
                    ok = call->cv.wait_for(lock,
                        std::chrono::milliseconds(ms),
                        [&call] { return call->done; });
                    lock.unlock();
                }
            }

            std::lock_guard<std::mutex> g(call->mu);
            if (!ok || call->status != 0) {
                if (ok && call->status != 0) {
                    MW_show_log("[Core error] " + QString::fromUtf8(call->data));
                    // `rsp` is filled on failure too, so callers can inspect the core's error payload.
                    rsp.assign(call->data.begin(), call->data.end());
                }
                return 1;
            }
            rsp.assign(call->data.begin(), call->data.end());
            return 0;
        }

        // On failure the reply is a default one and coreError receives the core's own message, if it sent one.
        template <typename Resp, typename Req>
        Resp request(const char *method, const Req &req, bool *rpcOK, QString *coreError = nullptr, int timeoutMs = 0) {
            std::vector<uint8_t> resp;
            const int status = Call(QLatin1String(method), spb::pb::serialize<std::string>(req), resp, timeoutMs);
            Resp reply;
            *rpcOK = status == CallOK && tryDeserialize(resp, reply);
            if (*rpcOK) return reply;
            if (coreError && status != CallOK && !resp.empty())
                *coreError = QString::fromUtf8(reinterpret_cast<const char *>(resp.data()), static_cast<int>(resp.size()));
            if (status != CallOK && QLatin1String(method).endsWith(QLatin1String("TestOutbound")) &&
                QByteArrayView(reinterpret_cast<const char *>(resp.data()), resp.size()).startsWith("unknown method")) {
                const auto text = QCoreApplication::translate("Defguard", "Update ThroneCore to test a connected Defguard profile.");
                if (coreError) *coreError = text;
                else MW_show_log(text);
                return {};
            }
            MW_show_log(status == CallNotConnected ? QString("IPC call %1 failed: the core is not connected\n").arg(QLatin1String(method))
                                                   : QString("IPC call %1 failed (code %2)\n").arg(QLatin1String(method)).arg(status));
            return {};
        }
    };

    Client::~Client() = default;

    Client::Client() {
        this->channel = std::make_unique<LocalSocketChannel>();
    }

    void Client::Reconnect(QLocalSocket *socket) {
        channel->Reconnect(socket);
    }

    bool Client::IsConnected() const {
        return channel->IsConnected();
    }

    namespace {
        // Never empty for a failed call: an empty text means success.
        QString errorText(bool rpcOK, const auto &reply) {
            return rpcOK ? QString::fromStdString(reply.error.value()) : QStringLiteral("IPC error");
        }
    }

    QString Client::Start(bool *rpcOK, const libcore::LoadConfigReq &request) {
        // The core first downloads the remote rule sets it has no copy of.
        const auto reply = channel->request<libcore::ErrorResp>("Start", request, rpcOK, nullptr, 90000);
        return QString::fromStdString(reply.error.value());
    }

    void Client::Stop(bool *rpcOK, int timeoutMs) {
        channel->request<libcore::ErrorResp>("Stop", libcore::EmptyReq{}, rpcOK, nullptr, timeoutMs);
    }

    // Polled twice a second with a short deadline, so a miss is not logged.
    libcore::QueryStatsResp Client::QueryStats() {
        libcore::QueryStatsResp reply;
        std::vector<uint8_t> resp;
        const auto status = channel->Call("QueryStats", spb::pb::serialize<std::string>(libcore::EmptyReq{}), resp, 500);
        if (status == LocalSocketChannel::CallOK) tryDeserialize(resp, reply);
        return reply;
    }

    libcore::TestResp Client::Test(bool *rpcOK, const libcore::TestReq &request, QString *coreError, int timeoutMs) {
        // Older cores ignore explicit live tags. A separate method makes them fail before dialing.
        const bool tagged = request.test_current.value_or(false) && !request.outbound_tags.empty();
        return channel->request<libcore::TestResp>(tagged ? "TestOutbound" : "Test", request, rpcOK, coreError, timeoutMs);
    }

    void Client::StopTests(bool *rpcOK) {
        channel->request<libcore::EmptyResp>("StopTest", libcore::EmptyReq{}, rpcOK);
    }

    libcore::QueryURLTestResponse Client::QueryURLTest(bool *rpcOK) {
        return channel->request<libcore::QueryURLTestResponse>("QueryURLTest", libcore::EmptyReq{}, rpcOK);
    }

    libcore::IPTestResp Client::IPTest(bool *rpcOK, const libcore::IPTestRequest &request, QString *coreError, int timeoutMs) {
        return channel->request<libcore::IPTestResp>("IPTest", request, rpcOK, coreError, timeoutMs);
    }

    libcore::QueryIPTestResponse Client::QueryIPTest(bool *rpcOK) {
        return channel->request<libcore::QueryIPTestResponse>("QueryIPTest", libcore::EmptyReq{}, rpcOK);
    }

    libcore::ServiceTestResponse Client::ServiceTest(bool *rpcOK, const libcore::ServiceTestRequest &request, QString *coreError, int timeoutMs) {
        return channel->request<libcore::ServiceTestResponse>("ServiceTest", request, rpcOK, coreError, timeoutMs);
    }

    libcore::QueryServiceTestResponse Client::QueryServiceTest(bool *rpcOK) {
        return channel->request<libcore::QueryServiceTestResponse>("QueryServiceTest", libcore::EmptyReq{}, rpcOK);
    }

    libcore::ParseServiceChecksResponse Client::ParseServiceChecks(bool *rpcOK, const QByteArray &checks, QString *coreError) {
        libcore::ParseServiceChecksRequest request;
        request.checks = checks.toStdString();
        return channel->request<libcore::ParseServiceChecksResponse>("ParseServiceChecks", request, rpcOK, coreError);
    }

    libcore::GetDefaultInterfaceResponse Client::GetDefaultInterface(bool *rpcOK) const {
        return channel->request<libcore::GetDefaultInterfaceResponse>("GetDefaultInterface", libcore::EmptyReq{}, rpcOK);
    }

    libcore::QueryAutoSelectorsResponse Client::QueryAutoSelectors(bool *rpcOK) const {
        return channel->request<libcore::QueryAutoSelectorsResponse>("QueryAutoSelectors", libcore::EmptyReq{}, rpcOK);
    }

    QString Client::AutoSelectorAction(bool *rpcOK, const QString &tag, const QString &action,
                                       const QString &member) const {
        libcore::AutoSelectorActionRequest request;
        request.tag = tag.toStdString();
        request.action = action.toStdString();
        request.member = member.toStdString();
        const auto reply = channel->request<libcore::ErrorResp>("AutoSelectorAction", request, rpcOK);
        return errorText(*rpcOK, reply);
    }

    libcore::VPNStatusResponse Client::QueryVPNStatus(bool *rpcOK, const QStringList &endpointTags,
                                                      int timeoutMs) const {
        libcore::VPNStatusRequest request;
        for (const auto &tag : endpointTags) request.endpoint_tags.push_back(tag.toStdString());
        request.timeout_ms = timeoutMs;
        return channel->request<libcore::VPNStatusResponse>("QueryVPNStatus", request, rpcOK);
    }

    QString Client::SubmitVPNChallenge(bool *rpcOK, const QString &endpointTag, const QString &challengeId,
                                       const QString &username, const QString &password, const QString &secret,
                                       const QMap<QString, QString> &formValues) const {
        libcore::SubmitVPNChallengeRequest request;
        request.endpoint_tag = endpointTag.toStdString();
        request.challenge_id = challengeId.toStdString();
        request.username = username.toStdString();
        request.password = password.toStdString();
        request.secret = secret.toStdString();
        for (auto it = formValues.constBegin(); it != formValues.constEnd(); ++it)
            request.form_values[it.key().toStdString()] = it.value().toStdString();
        const auto reply = channel->request<libcore::ErrorResp>("SubmitVPNChallenge", request, rpcOK);
        return errorText(*rpcOK, reply);
    }

    QString Client::CancelVPNChallenge(bool *rpcOK, const QString &endpointTag, const QString &challengeId) const {
        libcore::SubmitVPNChallengeRequest request;
        request.endpoint_tag = endpointTag.toStdString();
        request.challenge_id = challengeId.toStdString();
        const auto reply = channel->request<libcore::ErrorResp>("CancelVPNChallenge", request, rpcOK);
        return errorText(*rpcOK, reply);
    }

    libcore::QueryConnectionsResp Client::QueryConnections(const quint64 closedAfter) const {
        libcore::QueryConnectionsReq request;
        request.closed_after = closedAfter;
        bool ok = false;
        return channel->request<libcore::QueryConnectionsResp>("QueryConnections", request, &ok);
    }

    libcore::QueryConnectionCountResp Client::QueryConnectionCount(bool *rpcOK) const {
        return channel->request<libcore::QueryConnectionCountResp>("QueryConnectionCount", libcore::EmptyReq{}, rpcOK);
    }

    QString Client::CloseConnections(bool *rpcOK, const QStringList &ids, int *closedCount) const {
        libcore::CloseConnectionsRequest request;
        for (const auto &id : ids) request.ids.push_back(id.toStdString());
        const auto reply = channel->request<libcore::CloseConnectionsResponse>("CloseConnections", request, rpcOK);
        if (closedCount != nullptr) *closedCount = reply.closed.value();
        return errorText(*rpcOK, reply);
    }

    libcore::ListProcessesResponse Client::ListProcesses(bool *rpcOK) const {
        return channel->request<libcore::ListProcessesResponse>("ListProcesses", libcore::EmptyReq{}, rpcOK);
    }

    QString Client::UpdateRuleSets(bool *rpcOK, int *updatedCount) const {
        // Must outlast the core's 60 s deadline in rulesets.go.
        const auto reply = channel->request<libcore::UpdateRuleSetsResponse>("UpdateRuleSets", libcore::EmptyReq{}, rpcOK, nullptr, 75000);
        if (updatedCount != nullptr) *updatedCount = reply.updated.value();
        return errorText(*rpcOK, reply);
    }

    QString Client::CheckConfig(bool *rpcOK, const QString &config, bool isXray) const {
        libcore::LoadConfigReq request;
        if (isXray) {
            request.need_xray = true;
            request.xray_config = config.toStdString();
        } else {
            request.core_config = config.toStdString();
        }
        const auto reply = channel->request<libcore::ErrorResp>("CheckConfig", request, rpcOK);
        return errorText(*rpcOK, reply);
    }

    bool Client::IsPrivileged(bool *rpcOK, int timeoutMs) const {
        return Privileges(rpcOK, timeoutMs).privileged;
    }

    PrivilegeInfo Client::Privileges(bool *rpcOK, int timeoutMs) const {
        const auto reply = channel->request<libcore::IsPrivilegedResponse>("IsPrivileged", libcore::EmptyReq{}, rpcOK, nullptr, timeoutMs);
        PrivilegeInfo info;
        info.privileged = reply.has_privilege.value_or(false);
        info.tunDevice = reply.tun_device;
        info.netAdmin = reply.net_admin;
        info.killSwitch = reply.kill_switch_privilege;
        if (reply.detail) info.detail = QString::fromStdString(*reply.detail);
        info.corePid = reply.core_pid.value_or(0);
        return info;
    }

    libcore::SpeedTestResponse Client::SpeedTest(bool *rpcOK, const libcore::SpeedTestRequest &request, QString *coreError, int timeoutMs) {
        // Older cores ignore explicit live tags. A separate method makes them fail before dialing.
        const bool tagged = request.test_current.value_or(false) && !request.outbound_tags.empty();
        return channel->request<libcore::SpeedTestResponse>(tagged ? "SpeedTestOutbound" : "SpeedTest", request, rpcOK, coreError, timeoutMs);
    }

    libcore::QuerySpeedTestResponse Client::QueryCurrentSpeedTests(bool *rpcOK) {
        return channel->request<libcore::QuerySpeedTestResponse>("QuerySpeedTest", libcore::EmptyReq{}, rpcOK);
    }

    libcore::GenWgKeyPairResponse Client::GenWgKeyPair(bool *rpcOK) {
        return channel->request<libcore::GenWgKeyPairResponse>("GenWgKeyPair", libcore::EmptyReq{}, rpcOK);
    }

    libcore::WarpRegisterResponse Client::WarpRegister(bool *rpcOK, const QString &tunnelType, const QString &proxy,
                                                       const QStringList &apiHosts, const QString &tlsFragment,
                                                       const QString &tlsFragmentFallbackDelay) {
        libcore::WarpRegisterRequest request;
        request.tunnel_type = tunnelType.toStdString();
        request.proxy = proxy.toStdString();
        for (const auto &host : apiHosts) request.api_hosts.push_back(host.toStdString());
        request.tls_fragment = tlsFragment.toStdString();
        request.tls_fragment_fallback_delay = tlsFragmentFallbackDelay.toStdString();
        // Must outlast the core's per-host budget in rpc/warp.go; empty means the core's two default hosts.
        const int timeoutMs = qMax(60000, 30000 + 25000 * static_cast<int>(qMax<qsizetype>(apiHosts.size(), 2)));
        return channel->request<libcore::WarpRegisterResponse>("WarpRegister", request, rpcOK, nullptr, timeoutMs);
    }

    libcore::GenQuicSignatureResponse Client::GenQuicSignature(bool *rpcOK, const QString &domain) {
        libcore::GenQuicSignatureRequest request;
        request.domain = domain.toStdString();
        return channel->request<libcore::GenQuicSignatureResponse>("GenQuicSignature", request, rpcOK);
    }

    libcore::HttpFetchResponse Client::HttpFetch(bool *rpcOK, const libcore::HttpFetchRequest &request, int timeoutMs) const {
        return channel->request<libcore::HttpFetchResponse>("HttpFetch", request, rpcOK, nullptr, timeoutMs);
    }

    libcore::DefguardEdgeResponse Client::PrepareDefguardEdge(bool *rpcOK, const libcore::DefguardEdgeRequest &request,
                                                            QString *coreError) const {
        // This only reserves a local socket. DNS and dialing happen after the helper connects.
        return channel->request<libcore::DefguardEdgeResponse>("PrepareDefguardEdge", request, rpcOK, coreError, 1500);
    }

    QString Client::InstallDashboard(bool *rpcOK, const QString &archivePath, const QString &targetDir) const {
        libcore::InstallDashboardRequest request;
        request.archive_path = archivePath.toStdString();
        request.target_dir = targetDir.toStdString();
        const auto reply = channel->request<libcore::ErrorResp>("InstallDashboard", request, rpcOK);
        return errorText(*rpcOK, reply);
    }

    libcore::DiagnosticsResponse Client::CaptureDiagnostics(bool *rpcOK, const libcore::DiagnosticsRequest &request, int timeoutMs) {
        return channel->request<libcore::DiagnosticsResponse>("CaptureDiagnostics", request, rpcOK, nullptr, timeoutMs);
    }

    void Client::StopDiagnostics(bool *rpcOK) {
        channel->request<libcore::EmptyResp>("StopDiagnostics", libcore::EmptyReq{}, rpcOK);
    }

    libcore::ScanProbeResponse Client::ScanProbe(bool *rpcOK, const libcore::ScanProbeRequest &request, QString *coreError, int timeoutMs) {
        return channel->request<libcore::ScanProbeResponse>("ScanProbe", request, rpcOK, coreError, timeoutMs);
    }

    libcore::QueryScanResponse Client::QueryScan(bool *rpcOK, const QString &sessionId, qint64 afterSeq) const {
        libcore::QueryScanRequest request;
        request.session_id = sessionId.toStdString();
        request.after_seq = afterSeq;
        return channel->request<libcore::QueryScanResponse>("QueryScan", request, rpcOK, nullptr, 5000);
    }

    void Client::StopScan(bool *rpcOK, const QString &sessionId) const {
        libcore::StopScanRequest request;
        request.session_id = sessionId.toStdString();
        channel->request<libcore::EmptyResp>("StopScan", request, rpcOK, nullptr, 5000);
    }

    libcore::TestResp Client::ScanURLTest(bool *rpcOK, const libcore::ScanURLTestRequest &request, QString *coreError, int timeoutMs) {
        return channel->request<libcore::TestResp>("ScanURLTest", request, rpcOK, coreError, timeoutMs);
    }

    bool Client::ScanCheckNetwork(bool *rpcOK, const QStringList &targets, int timeoutMs, QString *error) const {
        libcore::ScanCheckNetworkRequest request;
        for (const auto &target : targets) request.targets.push_back(target.toStdString());
        request.timeout_ms = timeoutMs;
        QString coreError;
        // Must outlast the core's own dial deadline.
        const auto reply = channel->request<libcore::ScanCheckNetworkResponse>("ScanCheckNetwork", request, rpcOK, &coreError, timeoutMs + 5000);
        if (error != nullptr) *error = coreError.isEmpty() ? errorText(*rpcOK, reply) : coreError;
        return reply.up.value();
    }

    bool Client::ScanCheckNetworkDns(bool *rpcOK, int timeoutMs, QStringList *systemResolvers, QString *error) const {
        libcore::ScanCheckNetworkRequest request;
        request.timeout_ms = timeoutMs;
        request.dns = true;
        QString coreError;
        const auto reply = channel->request<libcore::ScanCheckNetworkResponse>("ScanCheckNetwork", request, rpcOK, &coreError, timeoutMs + 5000);
        if (error != nullptr) *error = coreError.isEmpty() ? errorText(*rpcOK, reply) : coreError;
        if (systemResolvers != nullptr) {
            systemResolvers->clear();
            for (const auto &resolver : reply.system_resolvers) systemResolvers->append(QString::fromStdString(resolver));
        }
        return reply.up.value();
    }

    libcore::ResolveDomainsResponse Client::ResolveDomains(bool *rpcOK, const QStringList &domains, const QString &config,
                                                           QString *coreError) const {
        libcore::ResolveDomainsRequest request;
        for (const auto &domain : domains) request.domains.push_back(domain.toStdString());
        request.config = config.toStdString();
        // The core may start a probe box first, then runs 16 lookups at a time with 5 s each.
        const int timeoutMs = 30000 + static_cast<int>((domains.size() + 15) / 16) * 5000;
        return channel->request<libcore::ResolveDomainsResponse>("ResolveDomains", request, rpcOK, coreError, timeoutMs);
    }

    libcore::TestRouteResponse Client::TestRoute(bool *rpcOK, const libcore::TestRouteRequest &request, QString *coreError) const {
        // A stripped config may download its remote rule sets first.
        return channel->request<libcore::TestRouteResponse>("TestRoute", request, rpcOK, coreError, 90000);
    }

} // namespace API
