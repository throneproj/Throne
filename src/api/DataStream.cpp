#include "include/api/DataStream.h"

#include <QDeadlineTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QUuid>
#include <QtEndian>

namespace API {
    namespace {
        constexpr qint64 kDataStreamBufferBytes = 1024 * 1024;
        // The core sends frames of 64 KB.
        constexpr quint32 kDataStreamMaxFrame = 512 * 1024;

        bool dataStreamTake(QLocalSocket *socket, qint64 size, const QDeadlineTimer &deadline, QByteArray *out) {
            while (socket->bytesAvailable() < size) {
                if (!socket->waitForReadyRead(static_cast<int>(deadline.remainingTime())) && socket->bytesAvailable() < size) return false;
            }
            *out = socket->read(size);
            return out->size() == size;
        }

        bool dataStreamTakeSize(QLocalSocket *socket, const QDeadlineTimer &deadline, quint32 *size) {
            QByteArray bytes;
            if (!dataStreamTake(socket, sizeof(quint32), deadline, &bytes)) return false;
            *size = qFromLittleEndian<quint32>(bytes.constData());
            return *size <= kDataStreamMaxFrame;
        }
    } // namespace

    DataStream::DataStream() = default;

    DataStream::~DataStream() = default;

    bool DataStream::listen() {
        m_token = QUuid::createUuid().toRfc4122();
        m_server = std::make_unique<QLocalServer>();
        m_server->setSocketOptions(QLocalServer::UserAccessOption);
        return m_server->listen("throneData-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    }

    libcore::DataStream DataStream::request() const {
        libcore::DataStream request;
        request.socket = m_server->fullServerName().toStdString();
        const auto *token = reinterpret_cast<const std::byte *>(m_token.constData());
        request.token = std::vector<std::byte>(token, token + m_token.size());
        return request;
    }

    bool DataStream::accept(int timeoutMs) {
        const QDeadlineTimer deadline(timeoutMs);
        while (m_server->hasPendingConnections() || m_server->waitForNewConnection(static_cast<int>(deadline.remainingTime()))) {
            auto *socket = m_server->nextPendingConnection();
            if (socket == nullptr) continue;
            socket->setReadBufferSize(kDataStreamBufferBytes);
            QByteArray token;
            if (dataStreamTake(socket, m_token.size(), deadline, &token) && token == m_token) {
                m_socket = socket;
                m_server->close();
                return true;
            }
            delete socket;
        }
        return false;
    }

    DataStream::Status DataStream::read(QByteArray *chunk, int timeoutMs) {
        // The core connects before it answers the RPC, but its token comes with the first data.
        if (m_socket == nullptr && !accept(timeoutMs)) return Status::Failed;
        const QDeadlineTimer deadline(timeoutMs);
        quint32 size = 0;
        if (!dataStreamTakeSize(m_socket, deadline, &size)) return Status::Failed;
        if (size > 0) return dataStreamTake(m_socket, size, deadline, chunk) ? Status::Data : Status::Failed;
        QByteArray error;
        if (!dataStreamTakeSize(m_socket, deadline, &size) || !dataStreamTake(m_socket, size, deadline, &error)) return Status::Failed;
        m_error = QString::fromUtf8(error);
        return m_error.isEmpty() ? Status::End : Status::Failed;
    }
} // namespace API
