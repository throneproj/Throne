#pragma once

#include <include/configs/outbounds/tailscale.h>
#include <include/configs/outbounds/wireguard.h>

#include "include/configs/common/Outbound.h"
#include "include/configs/outbounds/anyTLS.h"
#include "include/configs/outbounds/mieru.h"
#include "include/configs/outbounds/snell.h"
#include "include/configs/outbounds/sudoku.h"
#include "include/configs/outbounds/direct.h"
#include "include/configs/outbounds/chain.h"
#include "include/configs/outbounds/autoselector.h"
#include "include/configs/outbounds/custom.h"
#include "include/configs/outbounds/extracore.h"
#include "include/configs/outbounds/socks.h"
#include "include/configs/outbounds/http.h"
#include "include/configs/outbounds/hysteria.h"
#include "include/configs/outbounds/masque.h"
#include "include/configs/outbounds/masqueClient.h"
#include "include/configs/outbounds/shadowsocks.h"
#include "include/configs/outbounds/ssh.h"
#include "include/configs/outbounds/trojan.h"
#include "include/configs/outbounds/tuic.h"
#include "include/configs/outbounds/trusttunnel.h"
#include "include/configs/outbounds/naive.h"
#include "include/configs/outbounds/netbird.h"
#include "include/configs/outbounds/openvpn.h"
#include "include/configs/outbounds/openconnect.h"
#include "include/configs/outbounds/ikev2.h"
#include "include/configs/outbounds/sstp.h"
#include "include/configs/outbounds/shadowtls.h"
#include "include/configs/outbounds/vless.h"
#include "include/configs/outbounds/vmess.h"
#include "include/configs/outbounds/xrayVless.h"
#include "include/configs/outbounds/dnstt.h"
#include "include/configs/outbounds/masterdns.h"

#include "include/database/entities/EndpointSource.h"
#include "include/global/CountryHelper.hpp"

namespace Configs {
    // `latency` sentinel: egress probe failed, but the core reports the tunnel up.
    constexpr int kLatencyConnectOnly = -2;
    // `latency` sentinel: the test failed while the local network was down, so it says nothing about the profile.
    constexpr int kLatencyInconclusive = -3;
    // `latency` sentinel: passed the test, but freezes under load.
    constexpr int kLatencyStalled = -4;

    // What a stored service check says about a set of services; Unchecked when it is silent on one and none is known to fail.
    enum class ServiceReach { Reached, Missed, Unchecked };

    class Profile {
    public:
        QString type;
        QString name;

        int id = -1;
        int gid = 0;
        int latency = 0;
        // Unix seconds when `latency` was measured; 0 = never.
        qint64 latency_at = 0;
        QString dl_speed;
        QString ul_speed;
        QString test_country;
        std::shared_ptr<Configs::outbound> outbound;
        // Inherit, Own or IpList.
        EndpointSource endpoint;
        // The profile that carries this one's handshakes, -1 for none; read it through HandshakeCarrier().
        int handshake_via = -1;

        qint64 traffic_downlink = 0;
        qint64 traffic_uplink = 0;

        QString ip_out;

        // The last service check as JSON (ServiceChecks::ResultJson); empty = never checked.
        QString service_checks;

        QString runningCountryInfo; // volatile, not saved to db

        Profile() = default;
        Profile(Configs::outbound *outbound, const QString &type_);

        [[nodiscard]] QByteArray IdentityKey() const;

        void ClearTestResults();

        // Always set latency through here: it also stamps latency_at, with now when no time (unix seconds) is given.
        void SetLatency(int ms, qint64 measuredAt = 0);

        // Untested profiles are neither; a kLatencyConnectOnly tunnel counts as working.
        [[nodiscard]] bool IsWorking() const { return latency > 0 || latency == kLatencyConnectOnly; }

        [[nodiscard]] static bool IsUnavailable(int ms) {
            return ms < 0 && ms != kLatencyConnectOnly && ms != kLatencyInconclusive && ms != kLatencyStalled;
        }

        [[nodiscard]] bool IsUnavailable() const { return IsUnavailable(latency); }

        // Untested and inconclusive profiles have none: a no-network result counts as never measured.
        [[nodiscard]] bool HasLatencyResult() const { return latency != 0 && latency != kLatencyInconclusive; }

        [[nodiscard]] QString DisplayLatency() const;

        [[nodiscard]] QString DisplayExitIP() const;

        [[nodiscard]] QString DisplaySpeed() const;

        [[nodiscard]] QString DisplayTestResult() const;

        // Epoch seconds of the stored service check; 0 without one.
        [[nodiscard]] qint64 ServiceCheckedAt() const;

        // Available and partly available both count as reached.
        [[nodiscard]] ServiceReach ReachOf(const QStringList &serviceIds) const;

        [[nodiscard]] QString DisplayTraffic() const;
        void ResetTraffic();

        [[nodiscard]] Configs::socks *Socks() const {
            return dynamic_cast<Configs::socks *>(outbound.get());
        };

        [[nodiscard]] Configs::http *Http() const {
            return dynamic_cast<Configs::http *>(outbound.get());
        };

        [[nodiscard]] Configs::shadowsocks *ShadowSocks() const {
            return dynamic_cast<Configs::shadowsocks *>(outbound.get());
        };

        [[nodiscard]] Configs::vmess *VMess() const {
            return dynamic_cast<Configs::vmess *>(outbound.get());
        };

        [[nodiscard]] Configs::Trojan *Trojan() const {
            return dynamic_cast<Configs::Trojan *>(outbound.get());
        };

        [[nodiscard]] Configs::vless *VLESS() const {
            return dynamic_cast<Configs::vless *>(outbound.get());
        };

        [[nodiscard]] Configs::xrayVless *XrayVLESS() const {
            return dynamic_cast<Configs::xrayVless *>(outbound.get());
        }

        [[nodiscard]] Configs::anyTLS *AnyTLS() const {
            return dynamic_cast<Configs::anyTLS *>(outbound.get());
        };

        [[nodiscard]] Configs::mieru *Mieru() const {
            return dynamic_cast<Configs::mieru *>(outbound.get());
        };

        [[nodiscard]] Configs::snell *Snell() const {
            return dynamic_cast<Configs::snell *>(outbound.get());
        };

        [[nodiscard]] Configs::sudoku *Sudoku() const {
            return dynamic_cast<Configs::sudoku *>(outbound.get());
        };

        [[nodiscard]] Configs::hysteria *Hysteria() const {
            return dynamic_cast<Configs::hysteria *>(outbound.get());
        };

        [[nodiscard]] Configs::ssh *SSH() const {
            return dynamic_cast<Configs::ssh *>(outbound.get());
        };

        [[nodiscard]] Configs::tailscale *Tailscale() const {
            return dynamic_cast<Configs::tailscale *>(outbound.get());
        };

        [[nodiscard]] Configs::tuic *TUIC() const {
            return dynamic_cast<Configs::tuic *>(outbound.get());
        };

        [[nodiscard]] Configs::trusttunnel *TrustTunnel() const {
            return dynamic_cast<Configs::trusttunnel *>(outbound.get());
        };

        [[nodiscard]] Configs::naive *Naive() const {
            return dynamic_cast<Configs::naive *>(outbound.get());
        };

        [[nodiscard]] Configs::shadowtls *ShadowTLS() const {
            return dynamic_cast<Configs::shadowtls *>(outbound.get());
        };

        [[nodiscard]] Configs::wireguard *Wireguard() const {
            return dynamic_cast<Configs::wireguard *>(outbound.get());
        };

        [[nodiscard]] Configs::masque *Masque() const {
            return dynamic_cast<Configs::masque *>(outbound.get());
        };

        [[nodiscard]] Configs::masqueClient *MasqueClient() const {
            return dynamic_cast<Configs::masqueClient *>(outbound.get());
        };

        [[nodiscard]] Configs::openvpn *OpenVPN() const {
            return dynamic_cast<Configs::openvpn *>(outbound.get());
        };

        [[nodiscard]] Configs::openconnect *OpenConnect() const {
            return dynamic_cast<Configs::openconnect *>(outbound.get());
        };

        [[nodiscard]] Configs::ikev2 *IKEv2() const {
            return dynamic_cast<Configs::ikev2 *>(outbound.get());
        };

        [[nodiscard]] Configs::sstp *SSTP() const {
            return dynamic_cast<Configs::sstp *>(outbound.get());
        };

        [[nodiscard]] Configs::netbird *NetBird() const {
            return dynamic_cast<Configs::netbird *>(outbound.get());
        };

        [[nodiscard]] Configs::Custom *Custom() const {
            return dynamic_cast<Configs::Custom *>(outbound.get());
        };

        [[nodiscard]] Configs::chain *Chain() const {
            return dynamic_cast<Configs::chain *>(outbound.get());
        };

        [[nodiscard]] Configs::autoSelector *AutoSelector() const {
            return dynamic_cast<Configs::autoSelector *>(outbound.get());
        };

        [[nodiscard]] Configs::direct *Direct() const {
            return dynamic_cast<Configs::direct *>(outbound.get());
        };

        [[nodiscard]] Configs::extracore *ExtraCore() const {
            return dynamic_cast<Configs::extracore *>(outbound.get());
        };

        [[nodiscard]] Configs::dnstt *Dnstt() const {
            return dynamic_cast<Configs::dnstt *>(outbound.get());
        };

        [[nodiscard]] Configs::masterdns *MasterDns() const {
            return dynamic_cast<Configs::masterdns *>(outbound.get());
        };
    };
    class ProfileFilter {
    public:
        static void Uniq(
            const QList<std::shared_ptr<Profile>> &in,
            QList<std::shared_ptr<Profile>> &out,
            bool keep_last = false, // def keep first
            bool ignoreMetadata = true
        );

        static void Common(
            const QList<std::shared_ptr<Profile>> &src,
            const QList<std::shared_ptr<Profile>> &dst,
            QList<std::shared_ptr<Profile>> &outSrc,
            QList<std::shared_ptr<Profile>> &outDst,
            bool ignoreMetadata = true
        );

        static void OnlyInSrc(
            const QList<std::shared_ptr<Profile>> &src,
            const QList<std::shared_ptr<Profile>> &dst,
            QList<std::shared_ptr<Profile>> &out,
            bool ignoreMetadata = true
        );

        static void OnlyInSrc_ByPointer(
            const QList<std::shared_ptr<Profile>> &src,
            const QList<std::shared_ptr<Profile>> &dst,
            QList<std::shared_ptr<Profile>> &out);
    };
} // namespace Configs
