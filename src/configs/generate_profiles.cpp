#include "include/configs/generate.h"
#include "include/configs/generate_internal.h"
#include "include/api/RPC.h"
#include "include/configs/AutoSelectorPlan.h"
#include "include/configs/HopPath.h"
#include "include/configs/common/Protocols.h"
#include "include/configs/common/ResolverSource.h"
#include "include/configs/common/utils.h"
#include "include/global/Configs.hpp"

#include <QApplication>
#include <QFileInfo>
#include <QHostAddress>
#include <QMutex>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QThreadPool>


#include "include/database/GroupsRepo.h"
#include "include/database/IpListsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"


#include "include/database/entities/Profile.h"
#include "include/global/OtpPlaceholder.hpp"
#include "include/global/RunningProfiles.hpp"
#include "include/global/VpnCredentialOverride.hpp"
#ifdef Q_OS_LINUX
#include "include/sys/linux/systemChecks.h"
#endif

#include <algorithm>
#include <optional>
#include <string_view>

namespace Configs {
    using namespace gen;

    namespace gen {

        QString hopTag(const QString &prefix, int index) { return prefix + "-" + Int2String(index); }

        // ------------------------------------------------------ profile queries

        // Build-scoped, so a concurrent test build on a worker thread cannot pollute the started profile's set.
        thread_local QSet<int> *buildProfileSink = nullptr;

        // Build-scoped like buildProfileSink: scan clones shadow ids without ever reaching the repo.
        thread_local const QHash<int, std::shared_ptr<Profile>> *buildProfileOverrides = nullptr;

        // Build-scoped like buildProfileSink; without one every lookup resolves afresh and logs nothing.
        thread_local GenerateEndpointCache *generateEndpointCache = nullptr;

    } // namespace gen

    namespace {

        GenerateServerless generateServerlessReason(const std::shared_ptr<Profile> &profile) {
            if (profile == nullptr || profile->outbound == nullptr) return GenerateServerless::Missing;
            const auto &type = profile->type;
            if (Protocols::Is(type, Protocols::Serverless) || profile->outbound->IsExtraCore() ||
                profile->outbound->IsXrayFullConfig())
                return GenerateServerless::NoServer;
            if (const auto *hy = profile->Hysteria(); hy != nullptr && hy->RealmActive())
                return GenerateServerless::Realm;
            if (const auto *so = profile->Socks(); so != nullptr && so->use_gateway)
                return GenerateServerless::Gateway;
            if (const auto *ol = profile->Outline(); ol != nullptr && ol->TransportActive())
                return GenerateServerless::OutlineTransport;
            return GenerateServerless::None;
        }

        std::shared_ptr<Profile> generateEndpointApply(const std::shared_ptr<Profile> &ent) {
            auto *cache = generateEndpointCache;
            if (cache != nullptr) {
                if (const auto it = cache->profiles.constFind(ent->id); it != cache->profiles.constEnd() && it->live == ent)
                    return it->clone != nullptr ? it->clone : ent;
            }
            std::shared_ptr<Profile> clone;
            if (generateServerlessReason(ent) == GenerateServerless::None) {
                const auto &source = ent->endpoint;
                const auto resolution = ResolveEndpointSource(source);
                if (!resolution.address.isEmpty()) {
                    clone = CloneProfileWithServer(ent, resolution.address, resolution.port);
                    if (clone != nullptr) clone->id = ent->id;
                } else if (!resolution.problem.isEmpty() && cache != nullptr && !cache->loggedLists.contains(source.ipListId)) {
                    cache->loggedLists.insert(source.ipListId);
                    MW_show_log(QObject::tr("%1 dials its own address: %2").arg(ent->outbound->DisplayTypeAndName(), resolution.problem));
                }
            }
            if (cache != nullptr) cache->profiles.insert(ent->id, {ent, clone});
            return clone != nullptr ? clone : ent;
        }

    } // namespace

    namespace gen {

        // Profiles a build hands out (traffic credit, selector members) must be the live ones, not their clones.
        std::shared_ptr<Profile> generateEndpointLive(const std::shared_ptr<Profile> &ent) {
            const auto *cache = generateEndpointCache;
            if (cache == nullptr || ent == nullptr) return ent;
            const auto it = cache->profiles.constFind(ent->id);
            return it != cache->profiles.constEnd() && it->clone == ent ? it->live : ent;
        }

        QString profileDisplayName(const std::shared_ptr<Profile> &ent) {
            return ent->outbound != nullptr ? ent->outbound->DisplayName() : ent->name;
        }

        std::shared_ptr<Profile> getProfile(int id) {
            if (buildProfileOverrides != nullptr) {
                if (const auto it = buildProfileOverrides->constFind(id); it != buildProfileOverrides->constEnd())
                    return it.value();
            }
            // Ahead of the read, so that a change right after it is noticed.
            NoteBuildReads(id);
            auto ent = dataManager->profilesRepo->GetProfile(id);
            if (ent == nullptr) return nullptr;
            if (buildProfileSink != nullptr) buildProfileSink->insert(id);
            return generateEndpointApply(ent);
        }

        bool isCustomFullConfig(const std::shared_ptr<Profile> &profile) {
            return profile->type == "custom" && profile->Custom() != nullptr &&
                   profile->Custom()->type == Custom::CustomFullConfig;
        }

        bool isXrayFullConfig(const std::shared_ptr<Profile> &profile) {
            return profile->outbound != nullptr && profile->outbound->IsXrayFullConfig();
        }

        bool usesXrayCore(const std::shared_ptr<Profile> &profile) {
            return profile->outbound != nullptr &&
                   (profile->outbound->IsXray() || profile->outbound->IsXrayFullConfig());
        }

    } // namespace gen

    namespace {

        // Accepts host, host:port, [v6] and [v6]:port; a bare IPv6 address has no port.
        void splitWarpEndpoint(const QString &endpoint, int defaultPort, QString &host, int &port) {
            const auto ep = endpoint.trimmed();
            host = ep;
            port = defaultPort;
            QString portText;
            if (ep.startsWith('[')) {
                const auto close = ep.indexOf(']');
                if (close < 0) return;
                host = ep.mid(1, close - 1);
                if (ep.mid(close + 1).startsWith(':')) portText = ep.mid(close + 2);
            } else if (ep.count(':') == 1) {
                const auto sep = ep.lastIndexOf(':');
                host = ep.left(sep);
                portText = ep.mid(sep + 1);
            }
            if (const auto parsed = portText.toInt(); parsed > 0 && parsed <= 65535) port = parsed;
        }

        std::shared_ptr<Profile> warpExitProfile(const SettingsValues &settings) {
            auto warpProfile = std::make_shared<Profile>();
            warpProfile->name = "warp";
            warpProfile->id = warpProfileID;

            if (settings.warp_mode == "masque") {
                warpProfile->type = "masque";
                auto outbound = std::make_shared<masque>();
                outbound->name = "warp";
                splitWarpEndpoint(settings.warp_masque_ep, 443, outbound->server, outbound->server_port);
                outbound->private_key = settings.warp_masque_private_key;
                outbound->peer_public_key = settings.warp_masque_peer_public_key;
                outbound->address = settings.warp_masque_ifc_addrs;
                outbound->mtu = 1280;
                if (!settings.warp_masque_sni.isEmpty()) outbound->tls->server_name = settings.warp_masque_sni;
                switch (settings.warp_masque_http_mode) {
                    case 1:
                        outbound->http_version = 3;
                        outbound->disable_version_fallback = true;
                        break;
                    case 2:
                        outbound->http_version = 2;
                        break;
                    default:
                        break;
                }
                warpProfile->outbound = outbound;
                return warpProfile;
            }

            warpProfile->type = "wireguard";
            auto outbound = std::make_shared<wireguard>();
            outbound->name = "warp";
            splitWarpEndpoint(settings.warp_ep, 2408, outbound->server, outbound->server_port);
            outbound->private_key = settings.warp_private_key;
            outbound->address = settings.warp_ifc_addrs;
            auto peer = std::make_shared<Peer>();
            peer->public_key = settings.warp_public_key;
            peer->address = outbound->server;
            peer->port = outbound->server_port;
            peer->reserved = QStringList2QListInt(settings.warp_reserved);
            peer->persistent_keepalive = "10";
            outbound->peer = peer;
            outbound->mtu = 1280;

            if (settings.warp_mode == "amnezia") {
                outbound->enable_amnezia = true;
                outbound->jc = 4;
                outbound->jmin = 40;
                outbound->jmax = 70;
                // Cloudflare expects the standard WireGuard headers.
                outbound->h1 = "1";
                outbound->h2 = "2";
                outbound->h3 = "3";
                outbound->h4 = "4";
                const auto &packets = settings.warp_amnezia_packets;
                const QList<QString *> fields = {&outbound->i1, &outbound->i2, &outbound->i3, &outbound->i4, &outbound->i5};
                for (qsizetype i = 0; i < fields.size(); ++i)
                    *fields[i] = packets.value(i);
            }

            warpProfile->outbound = outbound;
            return warpProfile;
        }

    } // namespace

    namespace gen {

        ExitThrough activeExit() { return ExitOf(dataManager->settingsRepo->exit_through); }

        bool exitWrapperOn() { return activeExit() != ExitThrough::Server; }

        std::shared_ptr<Profile> exitProfile(QString *error) {
            const auto &settings = *dataManager->settingsRepo;
            std::shared_ptr<Profile> profile;
            QString refusal;
            switch (activeExit()) {
                case ExitThrough::Server:
                    break;
                case ExitThrough::Warp:
                    if (WarpConfigured(settings.warp_mode)) profile = warpExitProfile(settings);
                    else refusal = "WARP is enabled but its config has not been generated. Please generate the WARP config first in Network Settings.";
                    break;
            }
            if (error != nullptr) *error = refusal;
            return profile;
        }

        QString exitError() {
            QString error;
            exitProfile(&error);
            return error;
        }

        // ------------------------------------------------------- prerequisites

        std::shared_ptr<Profile> resolveExtraCoreProfile(const std::shared_ptr<Profile> &ent)
        {
            // Only the hop dialed directly can be one: the group's front, the top of a chain or the profile itself.
            const auto path = WithGroupHops(OwnHops(ent), dataManager->groupsRepo->GetGroup(ent->gid));
            const auto hop = path.isEmpty() ? nullptr : getProfile(path.last());
            return HopKindOf(hop) == HopKind::ExtraCore ? hop : nullptr;
        }

        QString scanCloneBlocker(const std::shared_ptr<Profile> &profile) {
            switch (generateServerlessReason(profile)) {
                case GenerateServerless::Missing:
                    return QObject::tr("The profile no longer exists");
                case GenerateServerless::NoServer:
                    return QObject::tr("%1 profiles have no single server to scan").arg(profile->type);
                case GenerateServerless::Realm:
                    return QObject::tr("Hysteria2 realm profiles have no fixed server to scan");
                case GenerateServerless::Gateway:
                    return QObject::tr("SOCKS profiles that use the network gateway have no fixed server to scan");
                case GenerateServerless::OutlineTransport:
                    return QObject::tr("Outline profiles that use a transport config have no fixed server to scan");
                case GenerateServerless::None:
                    break;
            }
            return {};
        }

        std::shared_ptr<Profile> scanDeepClone(const std::shared_ptr<Profile> &base) {
            auto clone = base == nullptr ? nullptr : ProfilesRepo::CloneProfile(*base);
            if (clone == nullptr) return nullptr;
            clone->id = -1;
            clone->endpoint = {};
            return clone;
        }

    } // namespace gen

    std::shared_ptr<Profile> CloneProfileWithServer(const std::shared_ptr<Profile> &base, const QString &address, int port)
    {
        if (!scanCloneBlocker(base).isEmpty()) return nullptr;
        auto clone = scanDeepClone(base);
        if (clone == nullptr) return nullptr;
        if (auto *ovpn = clone->OpenVPN(); ovpn != nullptr) {
            // server/server_port and servers are mutually exclusive; the first remote supplies what the scan keeps.
            if (!ovpn->servers.isEmpty()) {
                const auto &first = ovpn->servers.first();
                if (first->server_port > 0) ovpn->server_port = first->server_port;
                if (!first->network.isEmpty()) ovpn->network = first->network;
            }
            ovpn->servers.clear();
            ovpn->remote_random = false;
        }
        ReplaceServer(*clone, address, port);
        return clone;
    }

    void ReplaceServer(Profile &profile, const QString &address, int port)
    {
        auto *out = profile.outbound.get();
        const int originalPort = out->server_port;
        QString original = out->GetAddress().trimmed();
        UnwrapIPV6Host(original);

        if (!original.isEmpty() && !IsIpAddress(original)) {
            const auto tls = out->HasTLS() ? out->GetTLS() : nullptr;
            if (tls != nullptr && tls->server_name.isEmpty()) tls->server_name = original;
            // Over TLS the Host defaults to the TLS name, and for http to a fixed one.
            if (out->HasTransport() && (tls == nullptr || !tls->enabled)) {
                if (auto transport = out->GetTransport(); transport != nullptr) {
                    if (transport->type == "ws") MoveHostHeader(transport->headers, transport->host);
                    if (transport->host.isEmpty() && (transport->type == "ws" || transport->type == "httpupgrade" || transport->type == "http"))
                        transport->host = original;
                }
            }
            if (out->HasXrayStream()) {
                // XDRIVE dials its storage, which its TLS name defaults to.
                if (auto stream = out->GetXrayStream(); stream != nullptr && stream->network != "xdrive") {
                    if (stream->network == "ws") MoveHostHeader(stream->ws->headers, stream->ws->host);
                    // With TLS or REALITY the Host defaults to their server name.
                    QString *name = nullptr;
                    if (stream->security == "tls") name = &stream->TLS->serverName;
                    else if (stream->security == "reality") name = &stream->reality->serverName;
                    else if (stream->network == "ws") name = &stream->ws->host;
                    else if (stream->network == "httpupgrade") name = &stream->httpupgrade->host;
                    else if (stream->network == "xhttp") name = &stream->xhttp->host;
                    else if (stream->network == "grpc") name = &stream->grpc->authority;
                    if (name != nullptr && name->isEmpty()) *name = original;
                }
            }
            if (auto *ocon = profile.OpenConnect(); ocon != nullptr && ocon->tls->server_name.isEmpty())
                ocon->tls->server_name = original;
            // Without a remote ID the core checks the server certificate against the address it dials; a PSK has no certificate.
            if (auto *ike = profile.IKEv2(); ike != nullptr && ike->remote_id.isEmpty() && ike->auth != kIKEv2AuthPsk)
                ike->remote_id = original;
            if (auto *ss = profile.ShadowSocks(); ss != nullptr) ss->NamePluginHost(original);
            // sing-sstp and the MASQUE client default the Host to the TLS name, with the dialed port unless that is 443.
            if (port > 0 && port != originalPort) {
                const auto defaultHost = [originalPort](QString name) {
                    return originalPort > 0 && originalPort != 443 ? DisplayAddress(name, originalPort) : WrapIPV6Host(name);
                };
                if (auto *sst = profile.SSTP(); sst != nullptr && sst->host.isEmpty()) sst->host = defaultHost(sst->tls->server_name);
                if (auto *mc = profile.MasqueClient(); mc != nullptr) {
                    bool host = false;
                    for (qsizetype i = 0; i + 1 < mc->headers.size(); i += 2)
                        host = host || mc->headers[i].compare(QLatin1String("host"), Qt::CaseInsensitive) == 0;
                    if (!host) mc->headers << QStringLiteral("Host") << defaultHost(mc->tls->server_name);
                }
            }
        }

        if (port > 0) {
            if (auto *hy = profile.Hysteria(); hy != nullptr) {
                hy->server_ports.clear();
                hy->hop_interval.clear();
                hy->hop_interval_max.clear();
            }
            if (auto *mi = profile.Mieru(); mi != nullptr) {
                mi->server_ports.clear();
                mi->port_bindings.clear();
            }
        }

        QString host = address.trimmed();
        UnwrapIPV6Host(host);
        out->SetAddress(host);
        if (port > 0) out->SetPort(port);
    }

    QString EndpointResolution::DisplayTarget() const
    {
        return port > 0 ? DisplayAddress(address, port) : address;
    }

    EndpointResolution ResolveEndpointSource(const EndpointSource &source)
    {
        if (source.mode != EndpointSource::Mode::IpList) return {};

        auto *cache = generateEndpointCache;
        if (cache != nullptr) {
            if (const auto it = cache->lists.constFind(source.ipListId); it != cache->lists.constEnd()) return it.value();
        }
        EndpointResolution res;
        if (const auto list = dataManager->ipListsRepo->GetIpListHeader(source.ipListId); list == nullptr || list->IsHidden()) {
            res.problem = QObject::tr("The IP list no longer exists");
        } else {
            res.origin = QObject::tr("IP list \"%1\"").arg(list->name);
            if (const auto best = dataManager->ipListsRepo->GetBestEntry(source.ipListId)) {
                res.address = best->cidr.section('/', 0, 0);
                res.port = best->port;
            } else
                res.problem = QObject::tr("The IP list \"%1\" is empty").arg(list->name);
        }
        if (cache != nullptr) cache->lists.insert(source.ipListId, res);
        return res;
    }

    QString EndpointOverrideBlocker(const std::shared_ptr<Profile> &profile)
    {
        switch (generateServerlessReason(profile)) {
            case GenerateServerless::Missing:
                return QObject::tr("The profile no longer exists");
            case GenerateServerless::NoServer:
                return QObject::tr("%1 profiles have no single server address to replace").arg(profile->type);
            case GenerateServerless::Realm:
                return QObject::tr("Hysteria2 realm profiles have no fixed server address to replace");
            case GenerateServerless::Gateway:
                return QObject::tr("SOCKS profiles that use the network gateway have no fixed server address to replace");
            case GenerateServerless::OutlineTransport:
                return QObject::tr("Outline profiles that use a transport config have no fixed server address to replace");
            case GenerateServerless::None:
                break;
        }
        return {};
    }

    namespace {
        QMutex generateDisplayListsMutex;
        QHash<int, EndpointResolution> generateDisplayLists;

        EndpointResolution generateDisplayEndpoint(const std::shared_ptr<Profile> &profile)
        {
            if (generateServerlessReason(profile) != GenerateServerless::None) return {};
            const auto &source = profile->endpoint;
            if (source.mode != EndpointSource::Mode::IpList) return {};
            {
                QMutexLocker locker(&generateDisplayListsMutex);
                if (const auto it = generateDisplayLists.constFind(source.ipListId); it != generateDisplayLists.constEnd())
                    return it.value();
            }
            const auto resolution = ResolveEndpointSource(source);
            QMutexLocker locker(&generateDisplayListsMutex);
            generateDisplayLists.insert(source.ipListId, resolution);
            return resolution;
        }
    } // namespace

    QString EffectiveEndpointHost(const std::shared_ptr<Profile> &profile)
    {
        return generateDisplayEndpoint(profile).address;
    }

    QString DisplayEffectiveAddress(const std::shared_ptr<Profile> &profile)
    {
        if (profile == nullptr || profile->outbound == nullptr) return {};
        if (const auto endpoint = generateDisplayEndpoint(profile); !endpoint.address.isEmpty()) {
            if (const auto clone = CloneProfileWithServer(profile, endpoint.address, endpoint.port); clone != nullptr)
                return clone->outbound->DisplayAddress();
        }
        return profile->outbound->DisplayAddress();
    }

    void InvalidateEndpointDisplayCache()
    {
        QMutexLocker locker(&generateDisplayListsMutex);
        generateDisplayLists.clear();
    }

    void SplitWarpEndpoint(const QString &endpoint, int defaultPort, QString &host, int &port)
    {
        splitWarpEndpoint(endpoint, defaultPort, host, port);
    }

    bool WarpConfigured(const QString &mode)
    {
        const auto &settings = *dataManager->settingsRepo;
        if (mode == "masque") {
            return !settings.warp_masque_private_key.isEmpty() &&
                   !settings.warp_masque_peer_public_key.isEmpty() &&
                   !settings.warp_masque_ep.isEmpty() &&
                   !settings.warp_masque_ifc_addrs.isEmpty();
        }
        return !settings.warp_private_key.isEmpty() &&
               !settings.warp_public_key.isEmpty() &&
               !settings.warp_ep.isEmpty() &&
               !settings.warp_ifc_addrs.isEmpty() &&
               !(mode == "amnezia" && settings.warp_amnezia_packets.isEmpty());
    }
}
