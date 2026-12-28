#include "include/configs/common/NodeState.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QSet>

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

namespace Configs::NodeState {
    namespace {
        struct NodeStateRoot {
            const char* folder;
            const char* label;
        };

        constexpr NodeStateRoot kNodeStateRoots[] = {{kTailscaleRoot, "Tailscale"}, {kNetBirdRoot, "NetBird"}};

        // The folder names Folder() gives; -1 for any other.
        int nodeStateFolderId(const QString& name)
        {
            bool ok = false;
            const int id = name.toInt(&ok);
            return ok && id >= 0 && QString::number(id) == name ? id : -1;
        }

        // Profiles with a state folder; none while the root folder is missing or a link.
        QSet<int> nodeStateFolderIds(const char* rootName)
        {
            const QDir root(QString::fromLatin1(rootName));
            QSet<int> ids;
            if (const QFileInfo info(root.path()); IsLink(info) || !info.isDir()) return ids;
            for (const auto& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
                if (const int id = nodeStateFolderId(name); id >= 0) ids.insert(id);
            }
            return ids;
        }

#ifdef Q_OS_UNIX
        // Dir fds opened with O_NOFOLLOW: the data dir's owner may swap a folder for a link at any moment; a link is only unlinked.
        bool nodeStateRemoveTree(int parentFd, const char* name, int depth)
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
                else if (depth < 64) nodeStateRemoveTree(fd, entry.c_str(), depth + 1);
            }
            ::close(fd);
            return ::unlinkat(parentFd, name, AT_REMOVEDIR) == 0;
        }
#else
        // As on Unix: a link or junction is only unlinked, never entered.
        bool nodeStateRemoveTree(const QString& path, int depth)
        {
            const QFileInfo info(path);
            if (IsLink(info)) return QDir().rmdir(path) || QFile::remove(path);
            if (!info.exists()) return true;
            if (!info.isDir()) return QFile::remove(path);
            if (depth < 64) {
                QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                while (it.hasNext()) nodeStateRemoveTree(it.next(), depth + 1);
            }
            return QDir().rmdir(path);
        }
#endif

        // True once the folder is gone; a link in its place or above it is never followed.
        bool nodeStateRemoveFolder(const char* rootName, int profileId)
        {
#ifdef Q_OS_UNIX
            const int rootFd = ::open(rootName, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (rootFd < 0) return errno == ENOENT;
            const bool removed = nodeStateRemoveTree(rootFd, QByteArray::number(profileId).constData(), 0);
            ::close(rootFd);
            return removed;
#else
            if (IsLink(QFileInfo(QString::fromLatin1(rootName)))) return false;
            return nodeStateRemoveTree(Folder(rootName, profileId), 0);
#endif
        }
    }

    QString Folder(const char* root, int profileId)
    {
        return QString::fromLatin1(root) + QLatin1Char('/') + QString::number(profileId);
    }

    bool IsLink(const QFileInfo& info)
    {
        return info.isSymLink() || info.isJunction();
    }

    void Remove(const QList<int>& profileIds)
    {
        if (profileIds.isEmpty()) return;
        for (const auto& [folder, label] : kNodeStateRoots) {
            const auto folders = nodeStateFolderIds(folder);
            for (const int id : profileIds) {
                if (!folders.contains(id)) continue;
                const auto kind = QString::fromLatin1(label);
                if (RunningUsesProfile(id) || Engine::Lifecycle::RunningProfileId() == id) {
                    LOG_INFO(QString("%1: the running core still uses deleted profile %2; its state folder goes at the next launch").arg(kind).arg(id));
                    continue;
                }
                if (!nodeStateRemoveFolder(folder, id)) {
                    LOG_WARN(QString("%1: could not remove all of %2").arg(kind, QDir::current().absoluteFilePath(Folder(folder, id))));
                }
            }
        }
    }

    void Tidy()
    {
        // Folders of profiles deleted while the core still ran them, or whose removal was cut short.
        QSet<int> folders;
        for (const auto& root : kNodeStateRoots) folders.unite(nodeStateFolderIds(root.folder));
        if (folders.isEmpty()) return;
        // nullopt after a database error, when no folder is known to be orphaned.
        if (const auto missing = dataManager->profilesRepo->MissingIds(folders)) {
            Remove(QList<int>(missing->cbegin(), missing->cend()));
        }
    }
}
