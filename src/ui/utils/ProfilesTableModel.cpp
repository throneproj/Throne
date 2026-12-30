#include "include/ui/utils/ProfilesTableModel.h"
#include "include/global/Configs.hpp"
#include "include/database/entities/Profile.h"
#include "include/configs/common/Outbound.h"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/LatencyGrade.h"
#include "include/ui/utils/ServiceCheckHtml.h"
#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QPalette>
#include <QRegularExpression>
#include <algorithm>

#include "include/configs/generate.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/engine/Lifecycle.h"

namespace {
    bool showsServices(const Configs::Profile &profile) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(profile.gid);
        return group == nullptr || group->show_services;
    }

    QColor latencyColor(int latency, const RowTextColors &text) {
        switch (latencyGradeOf(latency)) {
            case LatencyGrade::ConnectOnly: return text.info;
            case LatencyGrade::Failed:      return text.muted;
            case LatencyGrade::None:        return {};
            case LatencyGrade::Good:        return text.success;
            case LatencyGrade::Fair:        return text.warning;
            case LatencyGrade::Slow:        return text.danger;
            case LatencyGrade::Stalled:     return text.danger;
        }
        return {};
    }
}

ProfilesTableModel::ProfilesTableModel(QObject *parent)
    : QAbstractTableModel(parent) {}

int ProfilesTableModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid()) return 0;
    return m_profileIds.size();
}

int ProfilesTableModel::columnCount(const QModelIndex &parent) const {
    if (parent.isValid()) return 0;
    return ColumnCount;
}

Qt::ItemFlags ProfilesTableModel::flags(const QModelIndex &index) const {
    Qt::ItemFlags defaultFlags = QAbstractTableModel::flags(index);
    if (index.isValid()) {
        return Qt::ItemIsDragEnabled | defaultFlags;
    }
    return Qt::ItemIsDropEnabled | defaultFlags;
}

Qt::DropActions ProfilesTableModel::supportedDropActions() const {
    return Qt::MoveAction;
}

QStringList ProfilesTableModel::mimeTypes() const {
    return {"application/profile-id"};
}

QMimeData* ProfilesTableModel::mimeData(const QModelIndexList &indexes) const {
    auto *mimeData = new QMimeData;
    QByteArray encodedData;

    QDataStream stream(&encodedData, QIODevice::WriteOnly);

    if (!indexes.isEmpty()) {
        stream << indexes.at(0).data(ProfileIdRole).toInt();
    }

    mimeData->setData("application/profile-id", encodedData);
    return mimeData;
}

void ProfilesTableModel::ensureCached(int profileId) const {
    if (m_cache.contains(profileId)) {
        for (int i = 0; i < m_lruOrder.size(); ++i) {
            if (m_lruOrder[i] == profileId) {
                m_lruOrder.move(i, m_lruOrder.size() - 1);
                break;
            }
        }
        return;
    }

    auto profile = Configs::dataManager->profilesRepo->GetProfile(profileId);
    if (!profile) return;

    while (m_cache.size() >= m_cacheSize && !m_lruOrder.isEmpty()) {
        evictOne();
    }
    m_cache[profileId] = profile;
    m_lruOrder.append(profileId);
}

void ProfilesTableModel::evictOne() const {
    if (m_lruOrder.isEmpty()) return;
    int id = m_lruOrder.takeFirst();
    m_cache.remove(id);
    m_addressCache.remove(id);
}

QVariant ProfilesTableModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_profileIds.size()
        || index.column() < 0 || index.column() >= ColumnCount) {
        return {};
    }
    const int profileId = m_profileIds[index.row()];
    if (role == ProfileIdRole) {
        return profileId;
    }
    if (role == PinnedRole) {
        return isPinnedRow(index.row());
    }
    ensureCached(profileId);
    auto it = m_cache.constFind(profileId);
    if (it == m_cache.constEnd()) return {};
    const std::shared_ptr<Configs::Profile> &profile = it.value();
    if (!profile) return {};
    if (role == ServiceItemsRole) {
        if (index.column() != ColExitIP || !showsServices(*profile)) return {};
        return QVariant::fromValue(ServiceCheckHtml::items(*profile));
    }

    const int startedId = Engine::Lifecycle::ResumeTargetId();
    const bool isRunning = (profile->id == startedId);
    const ThemeTokens &tokens = themeManager()->tokens;

    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case ColType: {
            if (!profile->outbound) return QString();
            auto type = profile->outbound->DisplayType();
            if (Configs::dataManager->settingsRepo->show_config_security) {
                auto sec = profile->outbound->DisplaySecurity();
                if (!sec.isEmpty()) type += QStringLiteral(" (%1)").arg(sec);
            }
            return type;
        }
        case ColAddress: {
            auto address = m_addressCache.constFind(profileId);
            if (address == m_addressCache.constEnd()) address = m_addressCache.insert(profileId, Configs::DisplayEffectiveAddress(profile));
            return address.value();
        }
        case ColName: return profile->outbound ? profile->outbound->name : QString();
        case ColLatency: return profile->DisplayLatency();
        case ColExitIP: return profile->DisplayExitIP();
        case ColSpeed: return profile->DisplaySpeed();
        case ColTraffic: return profile->DisplayTraffic();
        default: return {};
        }
    }
    if (role == Qt::ToolTipRole) {
        if (index.column() == ColType && profile->outbound && profile->outbound->invalid)
            return QCoreApplication::translate("Validation", "Unsupported profile type \"%1\".").arg(profile->type);
        if (index.column() == ColType && Configs::dataManager->settingsRepo->show_config_security && profile->outbound) {
            const auto security = profile->outbound->EffectiveSecurity();
            if (security.compromised) return tr("Certificate checks off: \"Skip TLS certificate authentication\" is "
                                                "set.");
            if (security.isDangerous()) return tr("This config's traffic is not properly protected.");
        }
        if (index.column() == ColExitIP && !profile->service_checks.isEmpty() && showsServices(*profile)) {
            return ServiceCheckHtml::summaryLine(*profile);
        }
        if (index.column() == ColLatency && profile->latency == Configs::kLatencyInconclusive) {
            return tr("The network was down during the test, so it says nothing about this profile.");
        }
        if (index.column() == ColLatency && profile->latency == Configs::kLatencyStalled) {
            return tr("Passes the test, but freezes once data flows.");
        }
        return {};
    }
    if (role == Qt::ForegroundRole || role == IdleForegroundRole || role == RunningForegroundRole) {
        const bool running = role == Qt::ForegroundRole ? isRunning : role == RunningForegroundRole;
        if (index.column() == ColLatency) {
            const RowTextColors &text = running && tokens.runningRow.isValid() ? tokens.runningRowText
                                        : isPinnedRow(index.row())              ? tokens.pinnedRowText
                                                                                : tokens.rowText;
            const QColor color = latencyColor(profile->latency, text);
            if (color.isValid()) return color;
        }
        if (!running) return {};
        if (const auto *look = themeManager()->look()) return index.column() == ColName ? look->runningInk() : QVariant();
        return tokens.runningRow.isValid() ? tokens.onRunningRow : QApplication::palette().link().color();
    }
    if (role == Qt::BackgroundRole) {
        if (isRunning && tokens.runningRow.isValid()) return tokens.runningRow;
        if (isPinnedRow(index.row())) return tokens.pinnedRow;
    }
    return {};
}

QVariant ProfilesTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole) return {};
    if (orientation == Qt::Horizontal) {
        switch (section) {
        case ColType: return tr("Type");
        case ColAddress: return tr("Address");
        case ColName: return tr("Name");
        case ColLatency: return tr("Latency");
        case ColExitIP: return tr("Exit IP");
        case ColSpeed: return tr("Speed");
        case ColTraffic: return tr("Traffic");
        default: return {};
        }
    }
    return {};
}

void ProfilesTableModel::setProfileIds(const QList<int> &ids, int pinnedCount) {
    const int oldPinned = m_pinnedCount;
    const bool reorder = ids.size() == m_profileIds.size() && ids != m_profileIds
                         && std::all_of(ids.cbegin(), ids.cend(), [this](int id) { return id2row.contains(id); });
    if (reorder) emit aboutToReorder();
    beginResetModel();
    m_profileIds = ids;
    m_pinnedCount = std::clamp(pinnedCount, 0, static_cast<int>(ids.size()));
    id2row.clear();
    int idx=0;
    for (const auto &id : ids) {
        id2row.insert(id, idx++);
    }
    m_cache.clear();
    m_lruOrder.clear();
    m_addressCache.clear();
    m_filterKeys.clear();
    m_filterIndexBuilt = false;
    endResetModel();
    if (m_pinnedCount != oldPinned) emit pinnedCountChanged();
    if (reorder) emit reordered();
}

void ProfilesTableModel::setPinnedCount(int count) {
    count = std::clamp(count, 0, static_cast<int>(m_profileIds.size()));
    if (count == m_pinnedCount) return;
    m_pinnedCount = count;
    emit pinnedCountChanged();
}

namespace {
    QList<ProfilesTableModel::ServiceFilterKey> serviceFilterKeys(const QString &serviceChecks) {
        if (serviceChecks.isEmpty()) return {};
        const auto root = QJsonDocument::fromJson(serviceChecks.toUtf8()).object();
        if (!root["error"].toString().isEmpty()) return {};
        QHash<QString, QString> categoryNames;
        for (const auto &value : root["cats"].toArray()) {
            const auto category = value.toObject();
            categoryNames.insert(category["id"].toString(), category["name"].toString());
        }
        static const QRegularExpression separators(QStringLiteral("[^\\p{L}\\p{N}]+"));
        const auto &disabled = Configs::dataManager->settingsRepo->service_check_disabled;
        QList<ProfilesTableModel::ServiceFilterKey> services;
        for (const auto &value : root["checks"].toArray()) {
            const auto check = value.toObject();
            if (disabled.contains(check["id"].toString())) continue;
            const auto category = check["cat"].toString();
            const auto status = check["status"].toString();
            ProfilesTableModel::ServiceFilterKey service;
            service.state = status == "available" ? 2 : status == "partial" ? 1 : status == "restricted" || status == "blocked" ? -1 : 0;
            service.region = check["region"].toString().toLower();
            for (const auto &name : {check["id"].toString(), check["name"].toString(), category, categoryNames.value(category)}) {
                if (name.isEmpty()) continue;
                service.names << name.toLower();
                service.words << name.toLower().split(separators, Qt::SkipEmptyParts);
            }
            services << service;
        }
        return services;
    }

    ProfilesTableModel::FilterKey makeFilterKey(const std::shared_ptr<Configs::Profile> &profile) {
        ProfilesTableModel::FilterKey key;
        key.type = profile->type;
        key.country = profile->test_country;
        key.services = serviceFilterKeys(profile->service_checks);
        if (profile->outbound) {
            key.address = profile->outbound->server;
            key.effectiveAddress = Configs::EffectiveEndpointHost(profile);
            key.name = profile->outbound->name;
            key.port = profile->outbound->server_port;
        }
        return key;
    }
}

void ProfilesTableModel::ensureFilterIndex() const {
    if (m_filterIndexBuilt) return;
    m_filterIndexBuilt = true;
    m_filterKeys.clear();
    m_filterKeys.reserve(m_profileIds.size());
    m_serviceNames.clear();
    m_serviceWords.clear();
    for (const auto &profile : Configs::dataManager->profilesRepo->GetProfileBatch(m_profileIds)) {
        if (profile) insertFilterKey(profile->id, makeFilterKey(profile));
    }
}

void ProfilesTableModel::insertFilterKey(int profileId, FilterKey key) const {
    for (const auto &service : key.services) {
        for (const auto &name : service.names) m_serviceNames.insert(name);
        for (const auto &word : service.words) m_serviceWords.insert(word);
    }
    m_filterKeys.insert(profileId, std::move(key));
}

const ProfilesTableModel::FilterKey *ProfilesTableModel::filterKeyAt(int row) const {
    if (row < 0 || row >= m_profileIds.size()) return nullptr;
    ensureFilterIndex();
    auto it = m_filterKeys.constFind(m_profileIds[row]);
    return it == m_filterKeys.constEnd() ? nullptr : &it.value();
}

bool ProfilesTableModel::termPicksAnyService(const QString &term) const {
    ensureFilterIndex();
    return termPicksService(m_serviceNames, m_serviceWords, term);
}

void ProfilesTableModel::refreshTable(const QList<int> &ids, int pinnedCount, bool mayNeedReset) {
    if (m_profileIds.isEmpty() && ids.isEmpty()) return;

    const bool sameOrder = ids == m_profileIds;
    if (mayNeedReset && !sameOrder) {
        setProfileIds(ids, pinnedCount);
    } else {
        // A stale order keeps its own count until the reset that replaces it.
        if (sameOrder) setPinnedCount(pinnedCount);
        m_addressCache.clear();
        m_filterKeys.clear();
        m_filterIndexBuilt = false;

        QModelIndex topLeft = index(0, 0);
        QModelIndex bottomRight = index(m_profileIds.count() - 1, columnCount() - 1);

        emit dataChanged(topLeft, bottomRight);
    }
}

void ProfilesTableModel::refreshProfileId(int profileId) {
    if (!id2row.contains(profileId)) return;
    m_addressCache.remove(profileId);
    // Keep the filter key in step before dataChanged makes the proxy re-test the row.
    if (m_filterIndexBuilt) {
        if (auto profile = Configs::dataManager->profilesRepo->GetProfile(profileId)) {
            insertFilterKey(profileId, makeFilterKey(profile));
        }
    }
    auto r = id2row.value(profileId);
    QModelIndex top = index(r, 0);
    QModelIndex bottom = index(r, columnCount() - 1);
    emit dataChanged(top, bottom);
}

void ProfilesTableModel::invalidateAddresses() {
    m_addressCache.clear();
    m_filterKeys.clear();
    m_filterIndexBuilt = false;
    if (m_profileIds.isEmpty()) return;
    emit dataChanged(index(0, ColAddress), index(static_cast<int>(m_profileIds.size()) - 1, ColAddress), {Qt::DisplayRole});
}

int ProfilesTableModel::indexOfProfile(int id) {
    if (id2row.contains(id)) return id2row.value(id);
    return -1;
}

int ProfilesTableModel::columnOfSort(const Configs::Group &group) {
    switch (group.sort.method) {
    case GroupSortMethod::ByType:
    case GroupSortMethod::BySecurity: return ColType;
    case GroupSortMethod::ByAddress: return ColAddress;
    case GroupSortMethod::ByName: return ColName;
    case GroupSortMethod::ByLatency: return ColLatency;
    case GroupSortMethod::ByTestResult:
        switch (group.test_sort_by) {
        case Configs::testBy::latency: return ColLatency;
        case Configs::testBy::ipOut: return ColExitIP;
        case Configs::testBy::dlSpeed:
        case Configs::testBy::ulSpeed: return ColSpeed;
        default: return -1;
        }
    case GroupSortMethod::ByTraffic: return ColTraffic;
    default: return -1;
    }
}

GroupSortMethod::GroupSortMethod ProfilesTableModel::sortOfColumn(int column) {
    switch (column) {
    case ColType: return GroupSortMethod::ByType;
    case ColAddress: return GroupSortMethod::ByAddress;
    case ColName: return GroupSortMethod::ByName;
    case ColLatency: return GroupSortMethod::ByLatency;
    case ColExitIP:
    case ColSpeed: return GroupSortMethod::ByTestResult;
    case ColTraffic: return GroupSortMethod::ByTraffic;
    default: return GroupSortMethod::Raw;
    }
}

bool ProfilesTableModel::isStartedRow(int sourceRow) const {
    return sourceRow >= 0 && sourceRow < m_profileIds.size()
        && m_profileIds[sourceRow] == Engine::Lifecycle::ResumeTargetId();
}

bool ProfilesTableModel::endsPinnedBlock(const QModelIndex &index) {
    if (!index.data(PinnedRole).toBool()) return false;
    const QModelIndex next = index.siblingAtRow(index.row() + 1);
    return next.isValid() && !next.data(PinnedRole).toBool();
}

QString ProfilesTableModel::rowLabel(int sourceRow, int displayRow) const {
    if (sourceRow < 0 || sourceRow >= m_profileIds.size()) return {};
    if (isStartedRow(sourceRow)) {
        return QStringLiteral("✓");
    }
    return QString::number(displayRow + 1) + QStringLiteral("  ");
}
