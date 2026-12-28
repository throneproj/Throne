#pragma once

#ifndef Q_MOC_RUN
#include <core/gen/libcore.pb.h>
#endif
#include <memory>

#include <QByteArray>
#include <QString>

class QLocalServer;
class QLocalSocket;

namespace API {
    // The bulk data of one core RPC, over a local socket of its own instead of one large reply: put request() in the RPC, then
    // read() until it stops returning Data. Destroying it earlier cancels the RPC's work. Blocks, so worker threads only.
    // core/internal/ipc/stream.go is the other end.
    class DataStream {
    public:
        enum class Status {
            Data,
            // The core sent everything.
            End,
            // The core gave up; error() says why, or is empty when the core itself is gone.
            Failed,
        };

        DataStream();

        ~DataStream();

        DataStream(const DataStream &) = delete;

        DataStream &operator=(const DataStream &) = delete;

        bool listen();

        [[nodiscard]] libcore::DataStream request() const;

        // timeoutMs must outlast the core's own limit on a pause.
        Status read(QByteArray *chunk, int timeoutMs);

        [[nodiscard]] QString error() const { return m_error; }

    private:
        bool accept(int timeoutMs);

        std::unique_ptr<QLocalServer> m_server;
        // Owned by m_server.
        QLocalSocket *m_socket = nullptr;
        QByteArray m_token;
        QString m_error;
    };
} // namespace API
