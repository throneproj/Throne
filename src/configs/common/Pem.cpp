#include "include/configs/common/Pem.h"

#include <QList>

#include <optional>

namespace Configs::Pem {
    namespace {
        struct DerElement {
            quint8 tag = 0;
            qsizetype start = 0;
            qsizetype end = 0;
        };

        std::optional<DerElement> derElement(const QByteArray &der, qsizetype pos, qsizetype limit) {
            if (pos < 0 || pos + 2 > limit) return std::nullopt;
            DerElement element{quint8(der[pos]), pos + 2, 0};
            quint64 length = quint8(der[pos + 1]);
            if (length & 0x80) {
                const int bytes = int(length & 0x7f);
                if (bytes == 0 || bytes > 4 || element.start + bytes > limit) return std::nullopt;
                length = 0;
                for (int i = 0; i < bytes; ++i) length = (length << 8) | quint8(der[element.start + i]);
                element.start += bytes;
            }
            if (length > quint64(limit - element.start)) return std::nullopt;
            element.end = element.start + qsizetype(length);
            return element;
        }

        // None when one of them is malformed.
        QList<DerElement> derChildren(const QByteArray &der, const DerElement &parent) {
            QList<DerElement> children;
            for (qsizetype pos = parent.start; pos < parent.end && children.size() <= 16;) {
                const auto child = derElement(der, pos, parent.end);
                if (!child) return {};
                children << *child;
                pos = child->end;
            }
            return children;
        }

        // The elements of the one SEQUENCE that is all of der.
        QList<DerElement> derRoot(const QByteArray &der) {
            const auto root = derElement(der, 0, der.size());
            return root && root->tag == 0x30 && root->end == der.size() ? derChildren(der, *root) : QList<DerElement>();
        }

        QByteArray derTags(const QList<DerElement> &elements) {
            QByteArray tags;
            for (const auto &element : elements) tags.append(char(element.tag));
            return tags;
        }

        // Signing requests and revocation lists have the same outer shape, so the inner one decides.
        bool isCertificate(const QByteArray &der) {
            const auto root = derRoot(der);
            if (derTags(root) != "\x30\x30\x03") return false;
            auto body = derTags(derChildren(der, root.first()));
            if (body.startsWith('\xa0')) body.remove(0, 1);
            return body.startsWith("\x02\x30\x30\x30\x30\x30");
        }

        bool wanted(const QString &type, Kind kind) {
            switch (kind) {
                case Kind::Certificate: return type == QLatin1String("CERTIFICATE");
                case Kind::PrivateKey: return type == QLatin1String("PRIVATE KEY") || type.endsWith(QLatin1String(" PRIVATE KEY"));
                case Kind::OpenVPNKey: return type.startsWith(QLatin1String("OpenVPN "));
            }
            return false;
        }

        // Only the wanted blocks, so a file with both never puts a private key into a certificate field.
        QStringList wantedBlocks(const QString &text, Kind kind) {
            QStringList kept, block;
            QString type;
            for (const auto &raw : text.split(u'\n')) {
                const auto line = raw.trimmed();
                if (line.startsWith(QLatin1String("-----BEGIN ")) && line.endsWith(QLatin1String("-----")) && line.size() > 16) {
                    type = line.mid(11, line.size() - 16);
                    block = {line};
                } else if (!block.isEmpty() && !line.isEmpty()) {
                    block << line;
                    if (line != QStringLiteral("-----END %1-----").arg(type)) continue;
                    if (wanted(type, kind)) kept << block;
                    if (kind != Kind::Certificate && !kept.isEmpty()) break;
                    block.clear();
                }
            }
            return kept;
        }
    } // namespace

    QStringList FromFile(const QByteArray &data, Kind kind) {
        if (data.isEmpty() || data.size() > kMaxFileSize) return {};
        if (data.contains("-----BEGIN ")) return wantedBlocks(QString::fromUtf8(data), kind);
        QString type;
        if (kind == Kind::PrivateKey) type = PrivateKeyType(data);
        else if (kind == Kind::Certificate && isCertificate(data)) type = QStringLiteral("CERTIFICATE");
        return type.isEmpty() ? QStringList() : Wrap(type, data);
    }

    // OpenSSH's own format, or PKCS#8 (plain or encrypted), SEC1, DSA or PKCS#1 told apart by their ASN.1 shape.
    QString PrivateKeyType(const QByteArray &der) {
        if (der.startsWith(QByteArray("openssh-key-v1\0", 15))) return QStringLiteral("OPENSSH PRIVATE KEY");
        const auto root = derRoot(der);
        const auto tags = derTags(root);
        if (tags.startsWith("\x02\x30\x04")) return QStringLiteral("PRIVATE KEY");
        if (tags == "\x30\x04") return QStringLiteral("ENCRYPTED PRIVATE KEY");
        if (tags.startsWith("\x02\x04") && der.mid(root.first().start, root.first().end - root.first().start) == "\x01") return QStringLiteral("EC PRIVATE KEY");
        if (tags == QByteArray(6, '\x02')) return QStringLiteral("DSA PRIVATE KEY");
        if (tags.startsWith(QByteArray(9, '\x02'))) return QStringLiteral("RSA PRIVATE KEY");
        return {};
    }

    QStringList Wrap(const QString &type, const QByteArray &der) {
        QStringList lines{QStringLiteral("-----BEGIN %1-----").arg(type)};
        const auto encoded = der.toBase64();
        for (qsizetype i = 0; i < encoded.size(); i += 64) lines << QString::fromLatin1(encoded.mid(i, 64));
        lines << QStringLiteral("-----END %1-----").arg(type);
        return lines;
    }
} // namespace Configs::Pem
