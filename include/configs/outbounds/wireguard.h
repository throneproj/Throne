#pragma once
#include "include/configs/common/Outbound.h"

#include <variant>

namespace Configs
{
    // Shared by the WireGuard editors (widget text) and wireguard::Validate (bean fields).
    namespace Checks {
        // Three bytes separated by ',', '-', ';' or spaces, optionally in brackets, as the editor, links and WARP generators write them.
        QString WireguardReserved(const QString &text, QList<int> *bytes = nullptr);
        // Seconds, or an AmneziaWG range such as 22-30.
        QString WireguardKeepalive(const QString &text);
        // n or lo-hi, both uint32.
        QString AmneziaRange(const QString &text);
        // S1-S4 caps of sing-wireguard (amnezia/amnezia.go): each padded message stays within 1692 bytes.
        inline constexpr qint64 kAmneziaPaddingMax[] = {1544, 1600, 1628, 1660};
        // H1-H4 in order; unset ones are 1, 2, 3 and 4.
        QString AmneziaHeaders(const QStringList &headers);
        QString AmneziaHeaderProtection(const QString &key, const QList<qint64> &paddings);
        QString AmneziaJunkSizes(qint64 jmin, qint64 jmax);
        // sing-wireguard parseSignature: <b 0xHEX>, <r N>, <rc N>, <rd N>, <dz N>, <t>, <d>, <ds>; text outside tags is ignored.
        QString AmneziaSignature(const QString &spec);
    }

    class Peer : public baseConfig
    {
        public:
        QString address;
        int port = 0;
        QString public_key;
        QString pre_shared_key;
        QList<int> reserved;
        // Seconds, or an AmneziaWG 3.0 range such as "22-30".
        QString persistent_keepalive;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        BuildResult Build() override;

        private:
        void WriteKeepalive(QJsonObject& object) const;
    };

    class wireguard : public outbound
    {
        public:
        QString private_key;
        std::shared_ptr<Peer> peer = std::make_shared<Peer>();
        QStringList address;
        int mtu = 1420;
        bool system = false;
        int worker_count = 0;
        QString udp_timeout;

        // AmneziaWG: jc/jmin/jmax and s1-s4 are integers; h1-h4 (magic headers) and i1-i5 (signature packets) are strings.
        bool enable_amnezia = false;
        int jc = 0;
        int jmin = 0;
        int jmax = 0;
        int s1 = 0;
        int s2 = 0;
        int s3 = 0;
        int s4 = 0;
        QString h1;
        QString h2;
        QString h3;
        QString h4;
        QString i1;
        QString i2;
        QString i3;
        QString i4;
        QString i5;

        // AmneziaWG 3.0: header_protection_key is a base64 32-byte key; the rest are ranges ("30" or "22-30").
        QString header_protection_key;
        QString content_padding_addition;
        QString rekey_after_time;
        QString rekey_timeout;
        QString reject_after_time;
        QString keepalive_timeout;
        QString max_handshake_attempts;

        // AmneziaWG 3.1
        bool random_trailers = false;
        bool disable_cookies = false;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        // A wg-quick .conf holding only the keys the WireGuard and AmneziaWG apps know; they refuse a file with any other.
        [[nodiscard]] QString ExportToConf(const QStringList& dns) const;
        // The keys the stored form and the core's config spell alike.
        QJsonObject Fields() const;
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        void SetPort(int newPort) override;
        QString GetPort() override;
        void SetAddress(QString newAddr) override;
        QString GetAddress() override;
        QString DisplayAddress() override;
        QString DisplayType() override;
        SecurityInfo GetSecurity() override;
        bool IsEndpoint() override;

        void Validate(Validation::Issues& issues) override;

        // The AmneziaWG part of Validate, keyed by amnezia_wg field; it applies only with enable_amnezia.
        Validation::Issues AmneziaIssues() const;

        private:
        QJsonObject AmneziaToJson() const;
        void AmneziaFromJson(const QJsonObject& object);
    };

    // An amnezia_wg option. Links and .conf files may leave the underscores out of its key.
    struct AmneziaOption {
        // Range is "n" or "lo-hi"; Key is a base64 32-byte key.
        enum Kind { Integer, Flag, Range, Signature, Key };
        QString key;
        Kind kind;
        std::variant<int wireguard::*, bool wireguard::*, QString wireguard::*> member;
        // The editor's label, in its EditWireguardAmnezia context.
        const char* label = nullptr;
        // Of an Integer. One that must match the server's refuses the profile when it is bad.
        qint64 max = 0;
        bool matchesServer = false;

        template<typename T, typename Bean>
        [[nodiscard]] auto* field(Bean& bean) const {
            const auto* pointer = std::get_if<T wireguard::*>(&member);
            return pointer != nullptr ? &(bean.*(*pointer)) : nullptr;
        }
        [[nodiscard]] QString check(const QString& value) const;
        // header_protection_key is HeaderProtectionKey in a .conf file.
        [[nodiscard]] QString confKey() const;
    };

    const QList<AmneziaOption>& AmneziaOptions();
    // Ignores case, underscores and hyphens; null for any other name.
    const AmneziaOption* FindAmneziaOption(const QString& name);
}


