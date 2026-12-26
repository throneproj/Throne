#pragma once

#include "include/configs/common/Outbound.h"

namespace Configs
{
    inline QStringList outlineMethods = {"chacha20-ietf-poly1305", "aes-256-gcm", "aes-128-gcm", "aes-192-gcm"};
    inline QStringList outlineNetworks = {"", "tcp", "udp"};

    // True when an ss:// link carries the Outline markers in its raw query: a prefix= key (even empty),
    // or outline=1 / outline=true. Also sees the ?query Shadowrocket appends to a v2rayN base64 ss:// link.
    bool IsOutlineShadowsocksLink(const QString &link);

    // Byte-exact prefix codecs: every one keeps the raw bytes 0x00..0xFF without UTF-8 corruption.
    // A prefix text is one byte per QChar (c.unicode() <= 0x00FF); anything wider is an error.
    QByteArray DecodeOutlinePrefixJson(const QString &text, QString *error = nullptr);
    QString EncodeOutlinePrefixJson(const QByteArray &prefix);
    // The official ss:// prefix= codec: each prefix byte becomes the code point U+0000..U+00FF, the
    // string is UTF-8 encoded, then percent-encoded (0xDC -> U+00DC -> %C3%9C, 0xA8 -> U+00A8 -> %C2%A8).
    // Decode reverses it: valid U+0000..U+00FF UTF-8 folds back to bytes; legacy raw %DC%A8 links or
    // code points above 0xFF fall back to the raw percent-decoded bytes, so both import accurately.
    QByteArray DecodeOutlinePrefixPercent(const QByteArray &rawPercentEncoded);
    QByteArray EncodeOutlinePrefixPercent(const QByteArray &prefix);
    // The edit-field pair: Format escapes for editing, Parse reverses it.
    QString FormatOutlinePrefixForEdit(const QByteArray &prefix);
    bool ParseOutlinePrefixFromEdit(const QString &text, QByteArray &out, QString *error = nullptr);

    // The key salt a cipher prepends: 16, 24 or 32 bytes; 0 for an unknown method.
    int OutlineCipherSaltSize(const QString &method);

    // A short, secret-free display label (wss://example.com, host:port, SDK pipeline) for a transport config.
    QString ExtractOutlineTransportSummary(const QString &transportConfig);
    // A whole-document Outline transport subscription (YAML or JSON): a non-empty `transport` string or a `transport`/root mapping whose `$type` is a non-empty string, merge keys included. Fills *name from a top-level string `name`.
    bool LooksLikeOutlineTransportDocument(const QString &text, QString *name = nullptr);

    namespace Checks {
        QString OutlinePassword(const QString &password);
        QString OutlinePrefix(const QString &method, const QString &editText);
        QString OutlineTransportConfig(const QString &text);
    }

    class outline : public outbound
    {
    public:
        QString method = QStringLiteral("chacha20-ietf-poly1305");
        QString password;
        QByteArray prefix;
        // "", "tcp" or "udp".
        QString network;
        bool use_transport_config = false;
        QString transport_config;

        [[nodiscard]] bool TransportActive() const { return use_transport_config; }

        // Transport mode dials through the SDK pipeline, so it has no server or port of its own.
        bool ServerAddressOptional() override { return TransportActive(); }
        bool ServerPortOptional() override { return TransportActive(); }

        QString DisplayAddress() override;
        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        bool ParseFromLink(const QString &link) override;
        bool ParseFromJson(const QJsonObject &object) override;
        // A classic Outline Dynamic Access Key: flat JSON without a "type".
        bool ParseFromOutlineJson(const QJsonObject &object);
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        // Stable identity for subscription dedup: the transport config in transport mode,
        // the server plus the hex prefix in Basic mode.
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        void Validate(Validation::Issues &issues) override;
    };
}
