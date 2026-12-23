#include "include/ui/utils/ConnectionsTreeModel.h"
#include "include/engine/vpn/VpnEndpoints.h"
#include "include/global/Utils.hpp"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/ProcessIcon.h"

#include <QBrush>
#include <QDateTime>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QHostAddress>

#include <algorithm>

using ConnectionsTree::ConnectionLeafItem;
using ConnectionsTree::ProcessGroupItem;
using ConnectionsTree::TreeItem;

namespace {
    using Groups = std::vector<std::unique_ptr<ProcessGroupItem>>;

    constexpr int kOutboundNameGraphemes = 40;

    TreeItem *itemOf(const QModelIndex &index) {
        return static_cast<TreeItem *>(index.internalPointer());
    }

    template <typename Item, typename Key>
    void sortItems(std::vector<std::unique_ptr<Item>> &items, bool descending, Key key) {
        std::stable_sort(items.begin(), items.end(), [&](const std::unique_ptr<Item> &a, const std::unique_ptr<Item> &b) {
            return descending ? key(*b) < key(*a) : key(*a) < key(*b);
        });
    }

    template <typename GroupKey, typename LeafKey>
    void sortTree(Groups &groups, bool descending, GroupKey groupKey, LeafKey leafKey) {
        sortItems(groups, descending, groupKey);
        for (auto &group : groups) sortItems(group->children, descending, leafKey);
    }

    QString outboundToolTip(const QString &name, const QString &tag) {
        return name == tag ? name : QStringLiteral("%1 (%2)").arg(name, tag);
    }

    // Where the rule sent the connection: a well-known tag says it better than the profile behind it,
    // which the Outbound column already shows, while a rule's own server (route-N) has nothing but its name.
    QString routeTarget(const Stats::ConnectionMetadata &meta) {
        static const QStringList plainTags{QStringLiteral("proxy"), QStringLiteral("direct"), QStringLiteral("warp-bypass")};
        return plainTags.contains(meta.outbound) || meta.outboundName.isEmpty() ? meta.outbound : meta.outboundName;
    }

    // IPv4, then IPv6, then names; addresses compare by their bytes, so 2.x sorts before 10.x, then by port and sniffed domain.
    QByteArray destSortKey(const QString &dest, const QString &domain) {
        const QString host = Stats::EndpointHost(dest);
        const quint16 port = host == dest ? 0 : dest.mid(dest.lastIndexOf(QLatin1Char(':')) + 1).toUShort();
        QByteArray key;
        QHostAddress address;
        if (address.setAddress(host) && address.protocol() == QAbstractSocket::IPv4Protocol) {
            const quint32 v4 = address.toIPv4Address();
            key.append('\x00');
            for (int shift = 24; shift >= 0; shift -= 8) key.append(static_cast<char>((v4 >> shift) & 0xff));
        } else if (!address.isNull()) {
            const Q_IPV6ADDR v6 = address.toIPv6Address();
            key.append('\x01').append(reinterpret_cast<const char *>(v6.c), 16);
        } else {
            key.append('\x02').append(host.toLower().toUtf8()).append('\x00');
        }
        key.append(static_cast<char>(port >> 8)).append(static_cast<char>(port & 0xff));
        return key.append(domain.toLower().toUtf8());
    }

    // The rule's entries that matched, else the whole rule, else sing-box's fallback.
    QString matchedPart(const Stats::ConnectionMetadata &meta) {
        if (!meta.ruleItem.isEmpty()) return meta.ruleItem;
        return meta.rule.isEmpty() ? QStringLiteral("final") : meta.rule;
    }

    QString closeButtonText(qsizetype connections) {
        if (connections == 0) return {};
        return connections == 1 ? ConnectionsTreeModel::tr("Close connection")
                                : ConnectionsTreeModel::tr("Close all connections (%1)").arg(connections);
    }

    // Muted and in italics: the italics stay on a selected row, whose text colour the style may replace.
    QVariant closedRowStyle(int role) {
        if (role == Qt::ForegroundRole) {
            const QColor muted = themeManager()->tokens.muted;
            return QBrush(muted.isValid() ? muted : QGuiApplication::palette().color(QPalette::Disabled, QPalette::Text));
        }
        if (role != Qt::FontRole) return {};
        QFont font;
        font.setItalic(true);
        return font;
    }
}

QString ConnectionsTreeModel::matchedRuleText(const Stats::ConnectionMetadata &meta, int maxGraphemes) {
    return tr("Matched: %1 → %2").arg(ShortDisplayName(matchedPart(meta), maxGraphemes), ShortDisplayName(routeTarget(meta)));
}

QString ConnectionsTreeModel::matchedRuleToolTip(const Stats::ConnectionMetadata &meta) {
    // The full server name too: the Outbound column cuts it, and this tooltip is the only place left to read it.
    return tr("Matched: %1 → %2").arg(matchedPart(meta), outboundToolTip(meta.outboundName, meta.outbound));
}

ConnectionsTreeModel::ConnectionsTreeModel(QObject *parent)
    : QAbstractItemModel(parent) {}

QModelIndex ConnectionsTreeModel::indexOf(TreeItem *item, int column) const {
    return createIndex(item->row, column, item);
}

QModelIndex ConnectionsTreeModel::index(int row, int column, const QModelIndex &parent) const {
    if (row < 0 || column < 0 || column >= ColumnCount) return {};
    if (!parent.isValid()) {
        if (row >= static_cast<int>(m_groups.size())) return {};
        return indexOf(m_groups[row].get(), column);
    }
    auto *item = itemOf(parent);
    if (parent.column() != 0 || !item->isProcess()) return {};
    const auto &children = static_cast<ProcessGroupItem *>(item)->children;
    if (row >= static_cast<int>(children.size())) return {};
    return indexOf(children[row].get(), column);
}

QModelIndex ConnectionsTreeModel::parent(const QModelIndex &child) const {
    if (!child.isValid()) return {};
    auto *item = itemOf(child);
    if (item->isProcess()) return {};
    return indexOf(static_cast<ConnectionLeafItem *>(item)->parent, 0);
}

int ConnectionsTreeModel::rowCount(const QModelIndex &parent) const {
    if (!parent.isValid()) return static_cast<int>(m_groups.size());
    auto *item = itemOf(parent);
    if (parent.column() != 0 || !item->isProcess()) return 0;
    return static_cast<int>(static_cast<ProcessGroupItem *>(item)->children.size());
}

int ConnectionsTreeModel::columnCount(const QModelIndex &) const {
    return ColumnCount;
}

Qt::ItemFlags ConnectionsTreeModel::flags(const QModelIndex &index) const {
    if (!index.isValid()) return Qt::NoItemFlags;
    const Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    return itemOf(index)->isProcess() ? flags : flags | Qt::ItemNeverHasChildren;
}

QString ConnectionsTreeModel::displayProcessName(const QString &processName) {
    return processName.isEmpty() ? tr("System") : processName;
}

QVariant ConnectionsTreeModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) return {};
    auto *item = itemOf(index);

    if (item->isProcess()) {
        const auto *group = static_cast<const ProcessGroupItem *>(item);
        switch (role) {
        case IsProcessRole:
            return true;
        case ProcessNameRole:
            return group->processName;
        case ConnIdsRole:
            return group->connectionIds();
        case Qt::DisplayRole:
            switch (index.column()) {
            case ColTarget:
                return QStringLiteral("%1 (%2)").arg(displayProcessName(group->processName), QString::number(group->totalConnections));
            case ColSource:
                return group->sameSource ? group->commonSource : QStringLiteral("-");
            case ColProtocol:
                return QStringLiteral("-");
            case ColOutbound:
                return group->sameOutbound ? group->commonOutboundText : QStringLiteral("-");
            case ColTraffic:
                return ReadableSize(group->totalUpload) + "↑ " + ReadableSize(group->totalDownload) + "↓";
            case ColSpeed:
                if (group->closed) return tr("Closed");
                return ReadableSize(group->totalUploadSpeed) + "/s↑ " + ReadableSize(group->totalDownloadSpeed) + "/s↓";
            default:
                return {};
            }
        case Qt::DecorationRole:
            if (index.column() != ColTarget) return {};
            return ProcessIcon::ForPath(group->processPath);
        case Qt::ForegroundRole:
        case Qt::FontRole:
            return group->closed ? closedRowStyle(role) : QVariant();
        case Qt::AccessibleTextRole:
            return index.column() == ColClose ? closeButtonText(group->connectionIds().size()) : QVariant();
        case Qt::ToolTipRole: {
            if (index.column() == ColClose) return closeButtonText(group->connectionIds().size());
            if (index.column() == ColOutbound && group->sameOutbound) return group->commonOutbound;
            if (index.column() != ColTarget) return {};
            QString tip = tr("Process: %1\nActive connections: %2\nTotal traffic: %3↑ %4↓\nTotal speed: %5/s↑ %6/s↓")
                .arg(displayProcessName(group->processName), QString::number(group->totalConnections - group->closedConnections),
                     ReadableSize(group->totalUpload), ReadableSize(group->totalDownload),
                     ReadableSize(group->totalUploadSpeed), ReadableSize(group->totalDownloadSpeed));
            if (group->closedConnections > 0) tip += '\n' + tr("Recently closed: %1").arg(group->closedConnections);
            return tip;
        }
        default:
            return {};
        }
    }

    const auto *leaf = static_cast<const ConnectionLeafItem *>(item);
    switch (role) {
    case IsProcessRole:
        return false;
    case ProcessNameRole:
        return leaf->parent->processName;
    case ConnIdsRole:
        return leaf->connectionIds;
    case Qt::DisplayRole:
        switch (index.column()) {
        case ColTarget:
            return leaf->count > 1 ? QStringLiteral("%1 (%2)").arg(leaf->destText, QString::number(leaf->count)) : leaf->destText;
        case ColSource:
            return leaf->meta.sourceDisplay;
        case ColProtocol:
            return leaf->protocolText;
        case ColOutbound:
            return leaf->outboundText;
        case ColTraffic:
            return ReadableSize(leaf->upload) + "↑ " + ReadableSize(leaf->download) + "↓";
        case ColSpeed:
            if (leaf->closed) return tr("Closed");
            return ReadableSize(leaf->uploadSpeed) + "/s↑ " + ReadableSize(leaf->downloadSpeed) + "/s↓";
        default:
            return {};
        }
    case Qt::ForegroundRole:
    case Qt::FontRole:
        return leaf->closed ? closedRowStyle(role) : QVariant();
    case Qt::AccessibleTextRole:
        return index.column() == ColClose ? closeButtonText(leaf->connectionIds.size()) : QVariant();
    case Qt::ToolTipRole: {
        if (index.column() == ColClose) return closeButtonText(leaf->connectionIds.size());
        if (index.column() == ColOutbound) return matchedRuleToolTip(leaf->meta);
        const QString outbound = outboundToolTip(leaf->meta.outboundName, leaf->meta.outbound);
        if (index.column() != ColTarget) return {};
        const QString process = displayProcessName(leaf->parent->processName);
        QString tip = leaf->count > 1
            ? tr("Destination: %1\nConnections: %2\nProcess: %3\nProtocol: %4\nOutbound: %5\nTotal traffic: %6↑ %7↓\nTotal speed: %8/s↑ %9/s↓")
                  .arg(leaf->destText, QString::number(leaf->count), process, leaf->protocolText, outbound,
                       ReadableSize(leaf->upload), ReadableSize(leaf->download),
                       ReadableSize(leaf->uploadSpeed), ReadableSize(leaf->downloadSpeed))
            : tr("Destination: %1\nProcess: %2\nProtocol: %3\nOutbound: %4")
                  .arg(leaf->destText, process, leaf->protocolText, outbound);
        const long long nowMs = QDateTime::currentMSecsSinceEpoch();
        const QString lifetime = Stats::HumanizeDuration((leaf->closed ? leaf->lifetimeMs : nowMs - leaf->openedAtMs) / 1000);
        tip += '\n' + (leaf->count > 1 ? tr("Longest lifetime: %1") : tr("Lifetime: %1")).arg(lifetime);
        if (leaf->closed) {
            const long long seconds = std::max(0LL, (nowMs - leaf->closedAtMs) / 1000);
            tip += '\n' + tr("Closed %1 s ago").arg(seconds);
        }
        return tip;
    }
    default:
        return {};
    }
}

QVariant ConnectionsTreeModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal) return {};

    if (role == Qt::DisplayRole) {
        switch (section) {
        case ColTarget: return tr("Process / Destination");
        case ColSource: return tr("Source");
        case ColProtocol: return tr("Protocol");
        case ColOutbound: return tr("Outbound");
        case ColTraffic: return tr("Traffic");
        case ColSpeed: return tr("Speed");
        default: return {};
        }
    }

    if (role == Qt::ToolTipRole) {
        switch (section) {
        case ColTarget: return tr("Click To Sort By Process");
        case ColSource: return tr("Click To Sort By Source");
        case ColProtocol: return tr("Click To Sort By Protocol");
        case ColOutbound: return tr("Click To Sort By Outbound");
        case ColTraffic: return tr("Click to sort by traffic; right-click to choose total/down/up");
        case ColSpeed: return tr("Click to sort by speed; right-click to choose total/down/up");
        default: return {};
        }
    }

    return {};
}

void ConnectionsTreeModel::setConnections(const QList<Stats::ConnectionMetadata> &connections,
                                          Stats::ConnectionSort sort, bool ascending) {
    Groups groups;
    QHash<QString, ProcessGroupItem *> groupByName;
    QHash<QString, ConnectionLeafItem *> leafByKey;
    QHash<QString, QString> shortOutbounds;
    const auto outboundText = [&shortOutbounds](const QString &name) -> const QString & {
        auto it = shortOutbounds.find(name);
        if (it == shortOutbounds.end()) it = shortOutbounds.insert(name, ShortDisplayName(name, kOutboundNameGraphemes));
        return it.value();
    };

    for (const auto &c : connections) {
        const QString process = c.process.trimmed();
        ProcessGroupItem *&group = groupByName[process];
        if (group == nullptr) {
            group = groups.emplace_back(std::make_unique<ProcessGroupItem>()).get();
            group->processName = process;
        }
        if (group->processPath.isEmpty()) group->processPath = c.processPath;

        const QString dest = DisplayDest(c.dest, c.domain);
        const QString protocol = c.protocol.isEmpty() ? c.network : c.network + " (" + c.protocol + ")";
        // Closed sockets share the key, so a row that closes keeps its selection and expansion.
        const QString key = dest + "\t" + protocol + "\t" + c.outbound + "\t" + c.sourceDisplay + "\t" + c.rule + "\t" + c.ruleItem;
        const bool closed = c.closedAtMs != 0;
        ConnectionLeafItem *&leaf = leafByKey[process + "\n" + key];
        if (leaf == nullptr) {
            leaf = group->children.emplace_back(std::make_unique<ConnectionLeafItem>()).get();
            leaf->parent = group;
            leaf->meta = c;
            leaf->key = key;
            leaf->destText = dest;
            leaf->destKey = destSortKey(c.dest, c.domain);
            leaf->protocolText = protocol;
            leaf->outboundText = outboundText(c.outboundName);
            leaf->closed = closed;
        } else if (closed != leaf->closed) {
            if (closed) continue;
            leaf->meta = c;
            leaf->closed = false;
            leaf->closedAtMs = 0;
            leaf->lifetimeMs = 0;
            leaf->count = 0;
            leaf->upload = 0;
            leaf->download = 0;
            leaf->uploadSpeed = 0;
            leaf->downloadSpeed = 0;
        }
        leaf->count++;
        if (closed) {
            leaf->closedAtMs = std::max(leaf->closedAtMs, c.closedAtMs);
            leaf->lifetimeMs = std::max(leaf->lifetimeMs, c.closedAtMs - c.createdAtMs);
        } else {
            leaf->openedAtMs = leaf->openedAtMs == 0 ? c.createdAtMs : std::min(leaf->openedAtMs, c.createdAtMs);
            if (!c.id.isEmpty()) leaf->connectionIds.append(c.id);
        }
        leaf->upload += c.upload;
        leaf->download += c.download;
        leaf->uploadSpeed += c.uploadSpeed;
        leaf->downloadSpeed += c.downloadSpeed;
    }

    // Totals come from the rows as shown, once the closed sockets a live one hides are gone.
    for (auto &group : groups) {
        const auto &first = *group->children.front();
        group->commonOutbound = first.meta.outboundName;
        group->commonOutboundText = first.outboundText;
        group->commonSource = first.meta.sourceDisplay;
        group->closed = true;
        for (const auto &leaf : group->children) {
            group->sameOutbound = group->sameOutbound && group->commonOutbound == leaf->meta.outboundName;
            group->sameSource = group->sameSource && group->commonSource == leaf->meta.sourceDisplay;
            group->closed = group->closed && leaf->closed;
            group->totalConnections += leaf->count;
            if (leaf->closed) group->closedConnections += leaf->count;
            group->totalUpload += leaf->upload;
            group->totalDownload += leaf->download;
            group->totalUploadSpeed += leaf->uploadSpeed;
            group->totalDownloadSpeed += leaf->downloadSpeed;
        }
    }

    // Rows arrive in the lister's order, which already implements Default, Source, Protocol and Outbound.
    const bool descending = Stats::SortIsDescending(sort, ascending);
    switch (sort) {
    case Stats::ByTraffic:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalUpload + g.totalDownload; },
                 [](const ConnectionLeafItem &l) { return l.upload + l.download; });
        break;
    case Stats::ByDownload:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalDownload; },
                 [](const ConnectionLeafItem &l) { return l.download; });
        break;
    case Stats::ByUpload:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalUpload; },
                 [](const ConnectionLeafItem &l) { return l.upload; });
        break;
    case Stats::BySpeed:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalUploadSpeed + g.totalDownloadSpeed; },
                 [](const ConnectionLeafItem &l) { return l.uploadSpeed + l.downloadSpeed; });
        break;
    case Stats::ByDownloadSpeed:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalDownloadSpeed; },
                 [](const ConnectionLeafItem &l) { return l.downloadSpeed; });
        break;
    case Stats::ByUploadSpeed:
        sortTree(groups, descending, [](const ProcessGroupItem &g) { return g.totalUploadSpeed; },
                 [](const ConnectionLeafItem &l) { return l.uploadSpeed; });
        break;
    case Stats::ByProcess:
        sortTree(groups, descending, [](const ProcessGroupItem &g) -> const QString & { return g.processName; },
                 [](const ConnectionLeafItem &l) -> const QByteArray & { return l.destKey; });
        break;
    default:
        break;
    }

    for (size_t g = 0; g < groups.size(); ++g) {
        groups[g]->row = static_cast<int>(g);
        auto &children = groups[g]->children;
        for (size_t l = 0; l < children.size(); ++l) children[l]->row = static_cast<int>(l);
    }

    // Moving persistent indexes by key instead of resetting keeps selection, expansion and a half-finished click.
    emit layoutAboutToBeChanged();
    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex &index : from) {
        const auto *item = itemOf(index);
        TreeItem *moved = nullptr;
        if (item->isProcess()) {
            moved = groupByName.value(static_cast<const ProcessGroupItem *>(item)->processName);
        } else {
            const auto *leaf = static_cast<const ConnectionLeafItem *>(item);
            moved = leafByKey.value(leaf->parent->processName + "\n" + leaf->key);
        }
        to.append(moved != nullptr ? indexOf(moved, index.column()) : QModelIndex());
    }
    m_groups.swap(groups);
    changePersistentIndexList(from, to);
    emit layoutChanged();
}

bool ConnectionsTreeModel::isProcessIndex(const QModelIndex &index) const {
    return index.isValid() && itemOf(index)->isProcess();
}

QString ConnectionsTreeModel::processNameAt(const QModelIndex &index) const {
    if (!index.isValid()) return {};
    auto *item = itemOf(index);
    if (item->isProcess()) return static_cast<ProcessGroupItem *>(item)->processName;
    return static_cast<ConnectionLeafItem *>(item)->parent->processName;
}

const Stats::ConnectionMetadata *ConnectionsTreeModel::metaAt(const QModelIndex &index) const {
    if (!index.isValid() || itemOf(index)->isProcess()) return nullptr;
    return &static_cast<ConnectionLeafItem *>(itemOf(index))->meta;
}

QStringList ConnectionsTreeModel::connectionIdsAt(const QModelIndex &index) const {
    if (!index.isValid()) return {};
    auto *item = itemOf(index);
    if (item->isProcess()) return static_cast<ProcessGroupItem *>(item)->connectionIds();
    return static_cast<ConnectionLeafItem *>(item)->connectionIds;
}

const ProcessGroupItem *ConnectionsTreeModel::groupAt(int row) const {
    if (row < 0 || row >= static_cast<int>(m_groups.size())) return nullptr;
    return m_groups[row].get();
}
