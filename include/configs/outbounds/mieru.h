#pragma once
#include "include/configs/common/Outbound.h"

namespace Configs
{
    inline QStringList mieruTransports = {"TCP", "UDP"};
    inline QStringList mieruMultiplexing = {"", "MULTIPLEXING_OFF", "MULTIPLEXING_LOW", "MULTIPLEXING_MIDDLE", "MULTIPLEXING_HIGH"};
    inline QStringList mieruHandshakeModes = {"", "HANDSHAKE_STANDARD", "HANDSHAKE_NO_WAIT"};

    // mieru #336: a fixed nonce that opens like an HTTP request line ("GET / HTTP/1", "POST / HTTP/", "HEAD / HTTP/").
    inline const QString mieruHttpNoncePattern =
        QStringLiteral("IlAIAyoYNDc0NTU0MjAyZjIwNDg1NDU0NTAyZjMxKhg1MDRmNTM1NDIwMmYyMDQ4NTQ1NDUwMmYqGDQ4NDU0MTQ0MjAyZjIwNDg1NDU0NTAyZg==");

    // mieru #337 (3.41): splits only each connection's first write, into an 8-16 byte fragment and the rest, 1-10 ms apart.
    inline const QString mieruFirstPacketFragmentPattern = QStringLiteral("GgwIARAKGAEgCCgQMAI=");

    // The preset's top-level fields replace the pattern's; an empty or unreadable pattern becomes the preset.
    QString MieruMergeTrafficPattern(const QString &pattern, const QString &preset);

    namespace Checks {
        // The core reads each range with Sscanf("%d-%d"), so a single port must be written n-n.
        QString MieruServerPorts(const QString &ports);

        // Ports or begin-end ranges, each optionally followed by /TCP or /UDP.
        QString MieruPortBindings(const QString &bindings);

        // The core decodes it as padded standard base64.
        QString MieruTrafficPattern(const QString &pattern);

        QString MieruMtu(const QString &mtu);
    }

    class mieru : public outbound
    {
        public:
        QString transport = "TCP";
        QString username;
        QString password;
        QString multiplexing;
        QString handshake_mode;
        // UDP only; 0 keeps mieru's default.
        int mtu = 0;
        QString traffic_pattern;
        // Comma-separated port ranges ("9000-9010,9020-9030") on transport; exported as sing-box's server_ports array.
        QString server_ports;
        // Comma-separated ports or ranges with their own protocol ("8964/UDP,9000-9010/TCP"); without one they use transport.
        QString port_bindings;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        bool ServerPortOptional() override;
        void Validate(Validation::Issues &issues) override;
    };

    // "8964/udp" as its port part and upper-cased protocol; the protocol is empty without a slash.
    QPair<QString, QString> MieruSplitBinding(const QString &item);
}
