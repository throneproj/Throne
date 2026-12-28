#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace Configs::Pem {
    enum class Kind { Certificate, PrivateKey, OpenVPNKey };

    // A larger file counts as holding nothing.
    inline constexpr qsizetype kMaxFileSize = 1024 * 1024;

    // The PEM lines a chosen PEM or DER file holds: every certificate, or the first key; empty when there is none.
    QStringList FromFile(const QByteArray &data, Kind kind);

    // The PEM type of a DER or OpenSSH private key, told from its structure; empty for anything else.
    QString PrivateKeyType(const QByteArray &der);

    QStringList Wrap(const QString &type, const QByteArray &der);
} // namespace Configs::Pem
