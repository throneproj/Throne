#include "include/configs/outbounds/tailscale.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QSet>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"
#include "include/database/MarkersRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"
#include "include/global/RunningProfiles.hpp"

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#endif

namespace Configs {
    namespace {
        // The core's tailscaleStateDirectory: it falls back to this folder, where older versions ran one node for every profile.
        constexpr auto kTailscaleStateRoot = "tailscale";
        constexpr auto kTailscaleNodeState = "tailscaled.state";
        // What tsnet keeps next to the node state.
        constexpr const char* kTailscaleNodeExtras[] = {"tailscaled.log.conf", "tailscaled.log1.txt", "tailscaled.log2.txt",
                                                       "certs", "tka-profiles", "profile-data"};

        // Import only: a route the core would refuse is dropped with a warning; DB loads and clones keep it.
        QStringList tailscaleKeepRoutes(const QStringList& routes)
        {
            QStringList kept;
            for (const auto& raw : routes) {
                const auto route = raw.trimmed();
                if (route.isEmpty()) continue;
                if (!ParseDiag::Active() || AcceptOptional("advertise_routes", Checks::TailscaleRoute(route), route)) kept << route;
            }
            return kept;
        }

        // The core takes a bare host as a string and one with a port as an object.
        QJsonArray tailscaleDerpToJson(const QStringList& servers)
        {
            QJsonArray array;
            for (const auto& text : servers) {
                QUrl url;
                url.setAuthority(text);
                if (url.port() > 0) array << QJsonObject{{"server", url.host()}, {"server_port", url.port()}};
                else array << (text.startsWith(QLatin1Char('[')) ? text.mid(1, text.size() - 2) : text);
            }
            return array;
        }

        QStringList tailscaleKeepDerpServers(const QStringList& servers)
        {
            QStringList kept;
            for (const auto& raw : servers) {
                const auto server = raw.trimmed();
                if (server.isEmpty()) continue;
                if (!ParseDiag::Active() || AcceptOptional("derp_servers", Validation::HostPort(server, false), server)) kept << server;
            }
            return kept;
        }

        QStringList tailscaleDerpFromJson(const QJsonValue& value)
        {
            QStringList servers;
            for (const auto& item : value.isArray() ? value.toArray() : QJsonArray{value}) {
                if (!item.isObject()) {
                    servers << item.toString();
                    continue;
                }
                const auto object = item.toObject();
                QString host = object["server"].toString().trimmed();
                if (const int port = object["server_port"].toInt(); port > 0 && !host.isEmpty()) {
                    host = (host.contains(QLatin1Char(':')) ? QLatin1Char('[') + host + QLatin1Char(']') : host) + QLatin1Char(':') + QString::number(port);
                }
                QStringList unused = object.keys();
                unused.removeAll("server");
                unused.removeAll("server_port");
                if (!unused.isEmpty()) {
                    ParseDiag::Warn("derp_servers", QCoreApplication::translate("Validation", "These DERP server options are not supported and were ignored: %1.").arg(unused.join(", ")), host);
                }
                servers << host;
            }
            return tailscaleKeepDerpServers(servers);
        }

        bool tailscaleIsLink(const QFileInfo& info)
        {
            return info.isSymLink() || info.isJunction();
        }

        // The folder names TailscaleStateFolder gives; -1 for any other.
        int tailscaleStateFolderId(const QString& name)
        {
            bool ok = false;
            const int id = name.toInt(&ok);
            return ok && id >= 0 && QString::number(id) == name ? id : -1;
        }

        // Profiles with a state folder; none while the root folder is missing or a link.
        QSet<int> tailscaleStateFolderIds()
        {
            const QDir root(QString::fromLatin1(kTailscaleStateRoot));
            QSet<int> ids;
            if (const QFileInfo info(root.path()); tailscaleIsLink(info) || !info.isDir()) return ids;
            for (const auto& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
                if (const int id = tailscaleStateFolderId(name); id >= 0) ids.insert(id);
            }
            return ids;
        }

#ifdef Q_OS_UNIX
        // Dir fds opened with O_NOFOLLOW: the data dir's owner may swap a folder for a link at any moment; a link is only unlinked.
        bool tailscaleRemoveTree(int parentFd, const char* name, int depth)
        {
            const int fd = ::openat(parentFd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0) {
                if (errno == ENOENT) return true;
                return (errno == ELOOP || errno == ENOTDIR) && ::unlinkat(parentFd, name, 0) == 0;
            }
            std::vector<std::string> entries;
            const int listFd = ::dup(fd);
            if (DIR* dir = listFd >= 0 ? ::fdopendir(listFd) : nullptr; dir != nullptr) {
                while (const dirent* entry = ::readdir(dir)) {
                    if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0) entries.emplace_back(entry->d_name);
                }
                ::closedir(dir);
            } else if (listFd >= 0) {
                ::close(listFd);
            }
            for (const auto& entry : entries) {
                struct stat st{};
                if (::fstatat(fd, entry.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
                if (!S_ISDIR(st.st_mode)) ::unlinkat(fd, entry.c_str(), 0);
                else if (depth < 64) tailscaleRemoveTree(fd, entry.c_str(), depth + 1);
            }
            ::close(fd);
            return ::unlinkat(parentFd, name, AT_REMOVEDIR) == 0;
        }
#else
        // As on Unix: a link or junction is only unlinked, never entered.
        bool tailscaleRemoveTree(const QString& path, int depth)
        {
            const QFileInfo info(path);
            if (tailscaleIsLink(info)) return QDir().rmdir(path) || QFile::remove(path);
            if (!info.exists()) return true;
            if (!info.isDir()) return QFile::remove(path);
            if (depth < 64) {
                QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                while (it.hasNext()) tailscaleRemoveTree(it.next(), depth + 1);
            }
            return QDir().rmdir(path);
        }
#endif

        // True once the folder is gone; a link in its place or above it is never followed.
        bool tailscaleRemoveStateFolder(int profileId)
        {
#ifdef Q_OS_UNIX
            const int rootFd = ::open(kTailscaleStateRoot, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (rootFd < 0) return errno == ENOENT;
            const bool removed = tailscaleRemoveTree(rootFd, QByteArray::number(profileId).constData(), 0);
            ::close(rootFd);
            return removed;
#else
            if (tailscaleIsLink(QFileInfo(QString::fromLatin1(kTailscaleStateRoot)))) return false;
            return tailscaleRemoveTree(TailscaleStateFolder(profileId), 0);
#endif
        }

        // The oldest Tailscale profile keeps the shared node, so its users stay logged in; false to try again at the next launch.
        bool tailscaleAdoptSharedNode()
        {
            QDir root(QString::fromLatin1(kTailscaleStateRoot));
            const QFileInfo state(root.filePath(QString::fromLatin1(kTailscaleNodeState)));
            if (tailscaleIsLink(QFileInfo(root.path())) || tailscaleIsLink(state) || !state.isFile()) return true;
            const auto ids = dataManager->profilesRepo->GetProfileIdsByType("tailscale");
            // With no Tailscale profile it stays where custom configs still run their nodes.
            if (ids.isEmpty()) return true;
            const QString folder = QString::number(ids.first());
            const QFileInfo target(root.filePath(folder));
            if (tailscaleIsLink(target) || QFileInfo::exists(target.filePath() + QLatin1Char('/') + state.fileName())) return true;
            if (!target.isDir()) {
                if (!root.mkdir(folder)) {
                    LOG_WARN(QString("Tailscale: could not create %1 for the shared node").arg(target.absoluteFilePath()));
                    return false;
                }
                // The mode tsnet gives it: the folder holds the node's keys.
                QFile::setPermissions(target.filePath(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            }
            if (!root.rename(state.fileName(), folder + QLatin1Char('/') + state.fileName())) {
                LOG_WARN(QString("Tailscale: could not move %1 into %2").arg(state.absoluteFilePath(), target.absoluteFilePath()));
                return false;
            }
            for (const char* extra : kTailscaleNodeExtras) {
                const QString name = QString::fromLatin1(extra);
                if (QFileInfo::exists(root.filePath(name)) && !root.rename(name, folder + QLatin1Char('/') + name)) {
                    LOG_WARN(QString("Tailscale: left %1 in the shared folder").arg(root.absoluteFilePath(name)));
                }
            }
            LOG_INFO(QString("Tailscale: profile %1 keeps the node all Tailscale profiles shared before").arg(ids.first()));
            return true;
        }
    }

    QString TailscaleStateFolder(int profileId)
    {
        return QString::fromLatin1(kTailscaleStateRoot) + QLatin1Char('/') + QString::number(profileId);
    }

    void RemoveTailscaleState(const QList<int>& profileIds)
    {
        if (profileIds.isEmpty()) return;
        const auto folders = tailscaleStateFolderIds();
        for (const int id : profileIds) {
            if (!folders.contains(id)) continue;
            if (RunningUsesProfile(id) || Engine::Lifecycle::RunningProfileId() == id) {
                LOG_INFO(QString("Tailscale: the running core still uses deleted profile %1; its state folder goes at the next launch").arg(id));
                continue;
            }
            if (!tailscaleRemoveStateFolder(id)) {
                LOG_WARN(QString("Tailscale: could not remove all of %1").arg(QDir::current().absoluteFilePath(TailscaleStateFolder(id))));
            }
        }
    }

    void TidyTailscaleState()
    {
        auto& markers = *dataManager->markersRepo;
        if (!markers.IsMarked(Markers::TailscaleStatePerProfile) && tailscaleAdoptSharedNode()) {
            markers.Mark(Markers::TailscaleStatePerProfile);
        }
        // Folders of profiles deleted while the core still ran them, or whose removal was cut short.
        const auto folders = tailscaleStateFolderIds();
        if (folders.isEmpty()) return;
        // nullopt after a database error, when no folder is known to be orphaned.
        if (const auto missing = dataManager->profilesRepo->MissingIds(folders)) {
            RemoveTailscaleState(QList<int>(missing->cbegin(), missing->cend()));
        }
    }

    namespace Checks {
        QString TailscaleControlUrl(const QString& text)
        {
            return Validation::Url(text, {"https", "http"});
        }

        // sing-box protocol/tailscale/endpoint.go: an unspecified address with prefix length 0.
        QString TailscaleRoute(const QString& item)
        {
            if (auto message = Validation::Cidr(item); !message.isEmpty()) return message;
            const auto route = item.trimmed();
            const auto slash = route.lastIndexOf('/');
            const QHostAddress address(route.left(slash));
            if (route.mid(slash + 1) == "0" && (address == QHostAddress(QHostAddress::AnyIPv4) || address == QHostAddress(QHostAddress::AnyIPv6))) {
                return QCoreApplication::translate("Validation", "Do not advertise the default route; tick Advertise exit node instead.");
            }
            return {};
        }

        QString TailscaleExitNode(const QString& exitNode, bool advertiseExitNode)
        {
            if (!advertiseExitNode || exitNode.trimmed().isEmpty()) return {};
            return QCoreApplication::translate("Validation", "A node that advertises itself as an exit node cannot use another one; clear the exit node or untick Advertise exit node.");
        }

        QString TailscaleDerpRegion(const QString& text)
        {
            return Validation::Int(text, 1, 65535);
        }

        QString TailscaleDerpRegionUse(int region, bool ownServers, bool ignoreControlServers)
        {
            if (region <= 0 || (!ownServers && !ignoreControlServers)) return {};
            return QCoreApplication::translate("Validation", "A DERP region is one of the control server's; clear it to use your own servers.");
        }
    }

    bool tailscale::ParseFromLink(const QString& link)
    {
        auto url = QUrl(link);
        if (!url.isValid()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);

        if (query.hasQueryItem("auth_key")) auth_key = query.queryItemValue("auth_key", QUrl::FullyDecoded);
        if (query.hasQueryItem("control_url")) control_url = query.queryItemValue("control_url", QUrl::FullyDecoded);
        if (query.hasQueryItem("ephemeral")) ephemeral = query.queryItemValue("ephemeral", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("hostname")) hostname = query.queryItemValue("hostname", QUrl::FullyDecoded);
        if (query.hasQueryItem("accept_routes")) accept_routes = query.queryItemValue("accept_routes", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("exit_node")) exit_node = query.queryItemValue("exit_node", QUrl::FullyDecoded);
        if (query.hasQueryItem("exit_node_allow_lan_access")) exit_node_allow_lan_access = query.queryItemValue("exit_node_allow_lan_access", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("advertise_routes")) {
            advertise_routes = tailscaleKeepRoutes(SplitAndTrim(query.queryItemValue("advertise_routes", QUrl::FullyDecoded), ",", false));
        }
        if (query.hasQueryItem("advertise_exit_node")) advertise_exit_node = query.queryItemValue("advertise_exit_node", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("globalDNS")) globalDNS = query.queryItemValue("globalDNS", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("global_dns")) globalDNS = query.queryItemValue("global_dns", QUrl::FullyDecoded) == "true";
        if (query.hasQueryItem("derp_region")) derp_region = qMax(0, query.queryItemValue("derp_region", QUrl::FullyDecoded).toInt());
        if (query.hasQueryItem("derp_servers")) {
            derp_servers = tailscaleKeepDerpServers(SplitAndTrim(query.queryItemValue("derp_servers", QUrl::FullyDecoded), ",", false));
        }
        if (query.hasQueryItem("disable_control_derp_servers")) {
            disable_control_derp_servers = query.queryItemValue("disable_control_derp_servers", QUrl::FullyDecoded) == "true";
        }

        return true;
    }

    bool tailscale::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "tailscale") return false;
        outbound::ParseFromJson(object);
        if (object.contains("auth_key")) auth_key = object["auth_key"].toString();
        if (object.contains("control_url")) control_url = object["control_url"].toString();
        if (object.contains("ephemeral")) ephemeral = object["ephemeral"].toBool();
        if (object.contains("hostname")) hostname = object["hostname"].toString();
        if (object.contains("accept_routes")) accept_routes = object["accept_routes"].toBool();
        if (object.contains("exit_node")) exit_node = object["exit_node"].toString();
        if (object.contains("exit_node_allow_lan_access")) exit_node_allow_lan_access = object["exit_node_allow_lan_access"].toBool();
        // Older editor saves stored [""] for an empty field, which the core rejects.
        if (object.contains("advertise_routes")) advertise_routes = tailscaleKeepRoutes(QJsonArray2QListString(object["advertise_routes"].toArray()));
        if (object.contains("advertise_exit_node")) advertise_exit_node = object["advertise_exit_node"].toBool();
        if (object.contains("globalDNS")) globalDNS = object["globalDNS"].toBool();
        if (object.contains("derp_region")) derp_region = qMax(0, object["derp_region"].toInt());
        if (object.contains("derp_servers")) derp_servers = tailscaleDerpFromJson(object["derp_servers"]);
        if (object.contains("disable_control_derp_servers")) disable_control_derp_servers = object["disable_control_derp_servers"].toBool();
        return true;
    }

    bool tailscale::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "tailscale") return false;
        name = QString::fromStdString(object.name);
        auth_key = QString::fromStdString(object.auth_key).trimmed();
        // Empty keeps Tailscale's own control plane, as in mihomo.
        if (const auto url = QString::fromStdString(object.control_url).trimmed(); !url.isEmpty()) control_url = url;
        hostname = QString::fromStdString(object.hostname).trimmed();
        ephemeral = object.ephemeral;
        if (object.accept_routes) accept_routes = *object.accept_routes;
        exit_node = QString::fromStdString(object.exit_node).trimmed();
        if (object.exit_node_allow_lan_access) exit_node_allow_lan_access = *object.exit_node_allow_lan_access;
        return true;
    }

    QString tailscale::ExportToLink()
    {
        QUrl url;
        QUrlQuery query;
        url.setScheme("ts");
        url.setHost("tailscale");
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        if (!auth_key.isEmpty()) query.addQueryItem("auth_key", QUrl::toPercentEncoding(auth_key));
        if (!control_url.isEmpty()) query.addQueryItem("control_url", QUrl::toPercentEncoding(control_url));
        if (ephemeral) query.addQueryItem("ephemeral", "true");
        if (!hostname.isEmpty()) query.addQueryItem("hostname", QUrl::toPercentEncoding(hostname));
        if (accept_routes) query.addQueryItem("accept_routes", "true");
        if (!exit_node.isEmpty()) query.addQueryItem("exit_node", queryText(exit_node));
        if (exit_node_allow_lan_access) query.addQueryItem("exit_node_allow_lan_access", "true");
        if (!advertise_routes.isEmpty()) query.addQueryItem("advertise_routes", QUrl::toPercentEncoding(advertise_routes.join(",")));
        if (advertise_exit_node) query.addQueryItem("advertise_exit_node", "true");
        if (globalDNS) query.addQueryItem("global_dns", "true");
        if (derp_region > 0) query.addQueryItem("derp_region", QString::number(derp_region));
        if (!derp_servers.isEmpty()) query.addQueryItem("derp_servers", QUrl::toPercentEncoding(derp_servers.join(",")));
        if (disable_control_derp_servers) query.addQueryItem("disable_control_derp_servers", "true");

        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject tailscale::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "tailscale";
        object["tag"] = name;
        if (!auth_key.isEmpty()) object["auth_key"] = auth_key;
        if (!control_url.isEmpty()) object["control_url"] = control_url;
        if (ephemeral) object["ephemeral"] = ephemeral;
        if (!hostname.isEmpty()) object["hostname"] = hostname;
        if (accept_routes) object["accept_routes"] = accept_routes;
        if (!exit_node.isEmpty()) object["exit_node"] = exit_node;
        if (exit_node_allow_lan_access) object["exit_node_allow_lan_access"] = exit_node_allow_lan_access;
        if (!advertise_routes.isEmpty()) object["advertise_routes"] = QListStr2QJsonArray(advertise_routes);
        if (advertise_exit_node) object["advertise_exit_node"] = advertise_exit_node;
        if (derp_region > 0) object["derp_region"] = derp_region;
        if (!derp_servers.isEmpty()) object["derp_servers"] = tailscaleDerpToJson(derp_servers);
        if (disable_control_derp_servers) object["disable_control_derp_servers"] = disable_control_derp_servers;
        if (globalDNS) object["globalDNS"] = globalDNS;
        return object;
    }

    BuildResult tailscale::Build()
    {
        QJsonObject object;
        object["type"] = "tailscale";
        // An unsaved profile has no folder of its own and runs in the one the core falls back to.
        if (profile_id >= 0) object["state_directory"] = TailscaleStateFolder(profile_id);
        if (!auth_key.isEmpty()) object["auth_key"] = auth_key;
        if (!control_url.isEmpty()) object["control_url"] = control_url;
        if (ephemeral) object["ephemeral"] = ephemeral;
        if (!hostname.isEmpty()) object["hostname"] = hostname;
        if (accept_routes) object["accept_routes"] = accept_routes;
        if (!exit_node.isEmpty()) object["exit_node"] = exit_node;
        if (exit_node_allow_lan_access) object["exit_node_allow_lan_access"] = exit_node_allow_lan_access;
        if (!advertise_routes.isEmpty()) object["advertise_routes"] = QListStr2QJsonArray(advertise_routes);
        if (advertise_exit_node) object["advertise_exit_node"] = advertise_exit_node;
        if (derp_region > 0) object["derp_region"] = derp_region;
        if (!derp_servers.isEmpty()) object["derp_servers"] = tailscaleDerpToJson(derp_servers);
        if (disable_control_derp_servers) object["disable_control_derp_servers"] = disable_control_derp_servers;
        return {object, ""};
    }

    void tailscale::DetourTraffic(QJsonObject& endpoint) const
    {
        const QJsonObject dialer{{"detour", endpoint["detour"]}};
        endpoint["wireguard_dialer"] = dialer;
        // Without any DERP server the core refuses the dialer.
        if (!disable_control_derp_servers || !derp_servers.isEmpty()) endpoint["derp_dialer"] = dialer;
    }

    void tailscale::SetAddress(QString newAddr) {
        control_url = newAddr;
    }

    QString tailscale::GetAddress() {
        return control_url;
    }

    QString tailscale::DisplayAddress()
    {
        return control_url;
    }

    QString tailscale::DisplayType()
    {
        return "Tailscale";
    }

    SecurityInfo tailscale::GetSecurity()
    {
        return {QObject::tr("Encrypted"), "WireGuard", SecurityLevel::Secure};
    }

    bool tailscale::IsEndpoint()
    {
        return true;
    }

    void tailscale::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        const auto report = [&issues](const QString& field, const QString& message, const QString& value = {}) {
            if (!message.isEmpty()) issues << Validation::Issue{Validation::Severity::Error, field, message, value};
        };
        report("control_url", Checks::TailscaleControlUrl(control_url), control_url);
        for (const auto& route : advertise_routes) {
            if (const auto message = Checks::TailscaleRoute(route); !message.isEmpty()) {
                report("advertise_routes", message, route);
                break;
            }
        }
        report("exit_node", Checks::TailscaleExitNode(exit_node, advertise_exit_node), exit_node);
        for (const auto& server : derp_servers) {
            if (const auto message = Validation::HostPort(server, false); !message.isEmpty()) {
                report("derp_servers", message, server);
                break;
            }
        }
        report("derp_region", Checks::TailscaleDerpRegionUse(derp_region, !derp_servers.isEmpty(), disable_control_derp_servers));
    }
}
