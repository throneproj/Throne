#include "include/ui/utils/ServerListView.h"

#include <QTimer>
#include <cmath>
#include "include/configs/sub/GroupUpdater.hpp"
#include <QItemSelectionModel>

#include <QVariantAnimation>
#include <QEasingCurve>

#include <QApplication>
#include <QDateTime>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScrollBar>

#include "include/configs/common/Outbound.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/Group.h"
#include "include/database/entities/Profile.h"
#include "include/engine/Lifecycle.h"
#include "include/global/Configs.hpp"
#include "include/global/CountryHelper.hpp"
#include "include/global/Utils.hpp"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"
#include <QFile>
#include <QImage>
#include <QSvgRenderer>
#include <QPixmapCache>

namespace {
    constexpr int kGroupHeight = 56;   // includes the 6px gap above the card
    constexpr int kGroupGap = 6;
    constexpr int kProfileHeight = 50;
    constexpr int kRadius = 12;

    // A leading regional-indicator pair (an emoji flag) and the spaces after it.
    bool isRegional(uint cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }

    void splitFlag(const QString &name, QString *flag, QString *rest) {
        const auto cps = name.toUcs4();
        if (cps.size() >= 2 && isRegional(cps[0]) && isRegional(cps[1])) {
            *flag = QString::fromUcs4(cps.constData(), 2);
            *rest = QString::fromUcs4(cps.constData() + 2, cps.size() - 2).trimmed();
            return;
        }
        flag->clear();
        *rest = name;
    }

    // Fills `rect` with the corners rounded only on the requested sides.
    void fillCard(QPainter *p, const QRect &rect, const QColor &color, bool roundTop, bool roundBottom) {
        p->save();
        p->setClipRect(rect);
        p->setPen(Qt::NoPen);
        p->setBrush(color);
        const QRect full = rect.adjusted(0, roundTop ? 0 : -kRadius, 0, roundBottom ? 0 : kRadius);
        p->drawRoundedRect(full, kRadius, kRadius);
        p->restore();
    }

    // A round flag from the bundled circle-flags set; empty when the country has none.
    QPixmap flagPixmap(const QString &code, int diameter, qreal dpr) {
        const QString key = QStringLiteral("flag/%1/%2/%3").arg(code).arg(diameter).arg(dpr);
        QPixmap cached;
        if (QPixmapCache::find(key, &cached)) return cached;
        QPixmap out;
        const QString path = QStringLiteral(":/flags/flags/%1.svg").arg(code);
        if (QFile::exists(path)) {
            QSvgRenderer renderer(path);
            const int px = int(diameter * dpr);
            out = QPixmap(px, px);
            out.fill(Qt::transparent);
            QPainter op(&out);
            op.setRenderHint(QPainter::Antialiasing);
            renderer.render(&op, QRectF(0, 0, px, px));
            op.end();
            out.setDevicePixelRatio(dpr);
        }
        QPixmapCache::insert(key, out);
        return out;
    }

    void drawLucide(QPainter *p, const QString &name, const QRect &r, const QColor &color, int size = 16) {
        const qreal dpr = p->device() != nullptr ? p->device()->devicePixelRatioF() : 1.0;
        const QPixmap pm = Lucide::pixmap(name, color, size, dpr);
        p->drawPixmap(r.center().x() - size / 2 + 1, r.center().y() - size / 2 + 1, pm);
    }
}

// ---------------------------------------------------------------- model

ServerListModel::ServerListModel(QObject *parent) : QAbstractItemModel(parent) {
    m_groups = Configs::dataManager->groupsRepo->GetGroupsTabOrder();
}

const QList<int> &ServerListModel::idsOf(int gid) const {
    auto it = m_ids.find(gid);
    if (it == m_ids.end()) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        it = m_ids.insert(gid, group ? group->DisplayedProfiles() : QList<int>());
    }
    return it.value();
}

std::shared_ptr<Configs::Profile> ServerListModel::profileOf(int id) const {
    auto it = m_cache.constFind(id);
    if (it != m_cache.constEnd()) return it.value();
    auto profile = Configs::dataManager->profilesRepo->GetProfile(id);
    // Bounded so a huge subscription cannot pin every profile.
    if (m_cache.size() > 600) m_cache.clear();
    m_cache.insert(id, profile);
    return profile;
}

QModelIndex ServerListModel::index(int row, int column, const QModelIndex &parent) const {
    if (column != 0 || row < 0) return {};
    if (!parent.isValid()) return row < m_groups.size() ? createIndex(row, 0, quintptr(0)) : QModelIndex();
    if (!isGroup(parent)) return {};
    const int gid = m_groups.value(parent.row(), -1);
    if (gid < 0 || row >= idsOf(gid).size()) return {};
    return createIndex(row, 0, quintptr(gid) + 1);
}

QModelIndex ServerListModel::parent(const QModelIndex &child) const {
    if (!child.isValid() || child.internalId() == 0) return {};
    const int row = m_groups.indexOf(int(child.internalId() - 1));
    return row < 0 ? QModelIndex() : createIndex(row, 0, quintptr(0));
}

int ServerListModel::rowCount(const QModelIndex &parent) const {
    if (!parent.isValid()) return m_groups.size();
    if (!isGroup(parent)) return 0;
    const int gid = m_groups.value(parent.row(), -1);
    return gid < 0 ? 0 : idsOf(gid).size();
}

Qt::ItemFlags ServerListModel::flags(const QModelIndex &index) const {
    return index.isValid() ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable) : Qt::NoItemFlags;
}

int ServerListModel::groupIdAt(const QModelIndex &index) const {
    if (!index.isValid()) return -1;
    return isGroup(index) ? m_groups.value(index.row(), -1) : int(index.internalId() - 1);
}

QModelIndex ServerListModel::indexOfGroup(int gid) const {
    const int row = m_groups.indexOf(gid);
    return row < 0 ? QModelIndex() : createIndex(row, 0, quintptr(0));
}

QModelIndex ServerListModel::indexOfProfile(int gid, int profileId) const {
    const auto parentIdx = indexOfGroup(gid);
    if (!parentIdx.isValid()) return {};
    const int row = idsOf(gid).indexOf(profileId);
    return row < 0 ? QModelIndex() : createIndex(row, 0, quintptr(gid) + 1);
}

QVariant ServerListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) return {};
    const int gid = groupIdAt(index);

    if (isGroup(index)) {
        const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (!group) return {};
        switch (role) {
        case Qt::DisplayRole: return group->name;
        case IsGroupRole: return true;
        case GroupIdRole: return gid;
        case ExpiredRole: return group->sub_info.isExpired();
        case IsSubscriptionRole: return !group->url.isEmpty();
        case SubtitleRole: {
            const auto &info = group->sub_info;
            if (!group->url.isEmpty() && (info.valid || info.has_quota)) {
                const QString expire = info.expire > 0 ? QDateTime::fromSecsSinceEpoch(info.expire).toString(QStringLiteral("yyyy-MM-dd"))
                                                       : QStringLiteral("∞");
                return QStringLiteral("↑:%1, ↓:%2, TOT:%3, EXPIRE:%4")
                    .arg(QuotaSize(info.upload), QuotaSize(info.download), QuotaSize(info.total), expire);
            }
            return tr("%n config(s)", nullptr, idsOf(gid).size());
        }
        default: return {};
        }
    }

    const int id = idsOf(gid).value(index.row(), -1);
    if (id < 0) return {};
    if (role == ProfileIdRole) return id;
    if (role == GroupIdRole) return gid;
    if (role == IsGroupRole) return false;
    if (role == RunningRole) return id == Engine::Lifecycle::ResumeTargetId();

    const auto profile = profileOf(id);
    if (!profile) return {};
    const QString rawName = profile->outbound ? profile->outbound->name : QString();
    QString flag, rest;
    splitFlag(rawName, &flag, &rest);

    switch (role) {
    case Qt::DisplayRole: return rest;
    case FlagRole: {
        // A lower-case country code; the emoji stays in the profile's name for the editor and for copying.
        // The exit country found by a test is where the traffic really comes out, so it wins over the name's flag.
        if (!profile->test_country.trimmed().isEmpty()) return profile->test_country.trimmed().toLower();
        if (!flag.isEmpty()) {
            const auto cps = flag.toUcs4();
            return QString(QChar(char16_t('a' + (cps[0] - 0x1F1E6)))) + QChar(char16_t('a' + (cps[1] - 0x1F1E6)));
        }
        return profile->test_country.toLower();
    }
    case SubtitleRole: {
        if (!profile->outbound) return QString();
        QString text = profile->outbound->DisplayType();
        const QString sec = profile->outbound->DisplaySecurity();
        if (!sec.isEmpty()) text += QStringLiteral(" / ") + sec;
        return text.replace(QLatin1Char('+'), QStringLiteral(" / ")).toUpper();
    }
    case LatencyTextRole: {
        const int ms = profile->latency;
        if (ms > 0) return QStringLiteral("%1ms").arg(ms);
        if (ms == Configs::kLatencyConnectOnly) return QStringLiteral("OK");
        if (ms == Configs::kLatencyInconclusive) return QStringLiteral("?");
        if (ms < 0) return tr("Timeout");
        return QString();
    }
    case LatencyKindRole: {
        const int ms = profile->latency;
        if (ms > 0) return ms <= 300 ? 1 : 2;
        if (ms == Configs::kLatencyConnectOnly) return 4;
        if (ms == Configs::kLatencyInconclusive) return 0;
        return ms < 0 ? 3 : 0;
    }
    default: return {};
    }
}

void ServerListModel::reloadGroups() {
    beginResetModel();
    m_groups = Configs::dataManager->groupsRepo->GetGroupsTabOrder();
    m_ids.clear();
    m_cache.clear();
    endResetModel();
}

void ServerListModel::syncAll() {
    m_cache.clear();
    if (m_groups != Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        reloadGroups();
        return;
    }
    for (int row = 0; row < m_groups.size(); ++row) {
        const int gid = m_groups[row];
        const auto parentIdx = createIndex(row, 0, quintptr(0));
        if (m_ids.contains(gid)) {
            const auto group = Configs::dataManager->groupsRepo->GetGroup(gid);
            const QList<int> fresh = group ? group->DisplayedProfiles() : QList<int>();
            if (fresh != m_ids[gid]) {
                const int old = m_ids[gid].size();
                if (old > 0) {
                    beginRemoveRows(parentIdx, 0, old - 1);
                    m_ids[gid].clear();
                    endRemoveRows();
                }
                if (!fresh.isEmpty()) {
                    beginInsertRows(parentIdx, 0, fresh.size() - 1);
                    m_ids[gid] = fresh;
                    endInsertRows();
                } else {
                    m_ids[gid] = fresh;
                }
            } else if (!fresh.isEmpty()) {
                emit dataChanged(createIndex(0, 0, quintptr(gid) + 1), createIndex(fresh.size() - 1, 0, quintptr(gid) + 1));
            }
        }
        emit dataChanged(parentIdx, parentIdx);
    }
}

// ---------------------------------------------------------------- delegate

QSize ServerItemDelegate::sizeHint(const QStyleOptionViewItem &, const QModelIndex &index) const {
    return QSize(100, ServerListModel::isGroup(index) ? kGroupHeight : kProfileHeight);
}

QRect ServerItemDelegate::refreshButtonRect(const QRect &content) {
    return QRect(content.right() - 58, content.center().y() - 12, 24, 24);
}

QRect ServerItemDelegate::infoButtonRect(const QRect &content) {
    return QRect(content.right() - 32, content.center().y() - 12, 24, 24);
}

void ServerItemDelegate::paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const QPalette &pal = option.palette;
    const auto sc = ShellColors::from(qApp->palette());
    const QColor card = sc.window;
    const QColor header = sc.surface;
    const QColor text = sc.text;
    const QColor muted = ShellColors::mix(sc.window, sc.text, 0.66);
    const QColor accent = sc.accent;
    // Neutral, never blue: a faint wash on hover, a bit stronger once selected.
    const auto wash = [&](int alpha) { QColor c = sc.text; c.setAlpha(alpha); return c; };
    const bool hovered = option.state & QStyle::State_MouseOver;
    const QColor accentTint = wash(sc.dark ? 30 : 22);
    const QColor hoverTint = wash(sc.dark ? 16 : 12);
    const QColor line = ShellColors::mix(sc.surface, sc.text, 0.12);
    const bool selected = option.state & QStyle::State_Selected;

    p->save();
    p->setRenderHint(QPainter::Antialiasing);

    QFont base = option.font;
    base.setPixelSize(12);

    if (ServerListModel::isGroup(index)) {
        const QRect r = option.rect.adjusted(0, kGroupGap, 0, 0);
        const bool open = option.state & QStyle::State_Open;
        fillCard(p, r, header, true, !open);
        if (selected) fillCard(p, r, accentTint, true, !open);
        else if (hovered) fillCard(p, r, hoverTint, true, !open);

        drawLucide(p, open ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"), QRect(r.left() + 8, r.top(), 20, r.height()), muted);

        const int textLeft = r.left() + 34;
        const bool isSubscription = index.data(ServerListModel::IsSubscriptionRole).toBool();
        const int textRight = (isSubscription ? refreshButtonRect(r) : infoButtonRect(r)).left() - 6;
        QFont title = base;
        title.setWeight(QFont::DemiBold);
        title.setPixelSize(14);
        p->setFont(title);
        p->setPen(index.data(ServerListModel::ExpiredRole).toBool() ? pal.color(QPalette::BrightText) : text);
        const QRect titleRect(textLeft, r.top() + 9, textRight - textLeft, 19);
        p->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(title).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, titleRect.width()));

        QFont sub = base;
        sub.setPixelSize(11);
        p->setFont(sub);
        p->setPen(muted);
        const QRect subRect(textLeft, r.top() + 29, textRight - textLeft, 15);
        p->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(sub).elidedText(index.data(ServerListModel::SubtitleRole).toString(), Qt::ElideRight, subRect.width()));

        qreal angle = 0.0;
        const auto *listView = qobject_cast<const ServerListView *>(option.widget);
        if (!isSubscription) {
            // A plain group (Default, or one made by hand) has nothing to update from.
        } else if (listView != nullptr && listView->updatingAngle(index, &angle)) {
            // Updating: the icon turns and takes the accent colour so it is clear something is happening.
            const QRect box = refreshButtonRect(r);
            p->save();
            p->translate(box.center().x() + 1, box.center().y() + 1);
            p->rotate(angle);
            p->translate(-(box.center().x() + 1), -(box.center().y() + 1));
            drawLucide(p, QStringLiteral("refresh-cw"), box, QColor(0x0A, 0x84, 0xFF), 15);
            p->restore();
        } else {
            drawLucide(p, QStringLiteral("refresh-cw"), refreshButtonRect(r), muted, 15);
        }
        drawLucide(p, QStringLiteral("info"), infoButtonRect(r), muted, 15);
        p->restore();
        return;
    }

    // Config row
    const QRect r = option.rect;
    const auto *model = index.model();
    const bool last = index.row() == model->rowCount(index.parent()) - 1;
    fillCard(p, r, header, false, last);
    // Hovered row rises a little (animated by the view).
    if (const auto *view = qobject_cast<const ServerListView *>(option.widget)) {
        if (const qreal lift = view->liftOf(index); lift > 0.0) p->translate(0, -2.5 * lift);
    }
    if (selected) fillCard(p, r, accentTint, false, last);
    else if (hovered) fillCard(p, r, hoverTint, false, last);

    // Yellow dot: the config the VPN uses (running or last used) and the one a click has selected to start next.
    // While something is connected the dot marks that config alone; a click elsewhere only selects. With nothing connected
    // it marks the selected config (the one that will start) or the last one used.
    const int connectedId = Engine::Lifecycle::RunningProfileId();
    const bool running = connectedId != Configs::NoProfileId
                             ? index.data(ServerListModel::ProfileIdRole).toInt() == connectedId
                             : index.data(ServerListModel::RunningRole).toBool() ||
                                   (selected && option.widget != nullptr && static_cast<const QAbstractItemView *>(option.widget)->currentIndex() == index);
    if (running) {
        p->setPen(Qt::NoPen);
        p->setBrush(QColor(0xFF, 0x9F, 0x0A));
        p->drawEllipse(QPointF(r.left() + 8, r.center().y()), 3.5, 3.5);
    }

    // Flag badge
    const QRect badge(r.left() + 16, r.center().y() - 14, 28, 28);
    const QString flag = index.data(ServerListModel::FlagRole).toString();
    p->setPen(Qt::NoPen);
    const qreal flagDpr = p->device() != nullptr ? p->device()->devicePixelRatioF() : 1.0;
    const QPixmap flagPm = flag.isEmpty() ? QPixmap() : flagPixmap(flag, badge.width(), flagDpr);
    if (flagPm.isNull()) {
        p->setBrush(QColor(0x2F, 0x7B, 0xDB));
        p->drawEllipse(badge);
        p->setBrush(Qt::white);
        p->drawEllipse(QRectF(badge).adjusted(7, 9, -7, -7));
    } else {
        p->drawPixmap(badge.topLeft(), flagPm);
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(QColor(255, 255, 255, sc.dark ? 28 : 0), 1));
        p->drawEllipse(QRectF(badge).adjusted(0.5, 0.5, -0.5, -0.5));
    }

    const int textLeft = badge.right() + 12;
    const QRect infoR = ServerItemDelegate::infoButtonRect(r);
    const QString latency = index.data(ServerListModel::LatencyTextRole).toString();
    QFont lat = base;
    lat.setPixelSize(12);
    const int latW = latency.isEmpty() ? 0 : QFontMetrics(lat).horizontalAdvance(latency) + 8;
    const int textRight = infoR.left() - latW - 4;

    QFont title = base;
    title.setWeight(QFont::DemiBold);
    title.setPixelSize(14);
    p->setFont(title);
    p->setPen(text);
    const QRect nameRect(textLeft, r.top() + 8, textRight - textLeft, 19);
    p->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                QFontMetrics(title).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, nameRect.width()));

    QFont sub = base;
    sub.setPixelSize(11);
    p->setFont(sub);
    p->setPen(muted);
    const QRect subRect(textLeft, r.top() + 27, textRight - textLeft, 15);
    p->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
                QFontMetrics(sub).elidedText(index.data(ServerListModel::SubtitleRole).toString(), Qt::ElideRight, subRect.width()));

    if (!latency.isEmpty()) {
        QColor lc = muted;
        switch (index.data(ServerListModel::LatencyKindRole).toInt()) {
        case 1: lc = QColor(0x30, 0xD1, 0x58); break;
        case 2: lc = QColor(0xFF, 0x9F, 0x0A); break;
        case 3: lc = QColor(0xFF, 0x45, 0x3A); break;
        case 4: lc = accent; break;
        default: break;
        }
        p->setFont(lat);
        p->setPen(lc);
        p->drawText(QRect(infoR.left() - latW - 2, r.top(), latW, r.height()), Qt::AlignRight | Qt::AlignVCenter, latency);
    }
    drawLucide(p, QStringLiteral("info"), infoR, muted, 15);

    if (!last) {
        p->setPen(QPen(line, 1));
        p->drawLine(textLeft - 10 + 0, r.bottom(), r.right() - 14, r.bottom());
    }
    p->restore();
}

// ---------------------------------------------------------------- view

ServerListView::ServerListView(QWidget *parent) : QTreeView(parent) {
    setObjectName(QStringLiteral("serverList"));
    setHeaderHidden(true);
    setRootIsDecorated(false);
    setIndentation(0);
    setItemsExpandable(true);
    setExpandsOnDoubleClick(false);
    setMouseTracking(true);
    m_liftAnim = new QVariantAnimation(this);
    m_liftAnim->setDuration(140);
    m_liftAnim->setEasingCurve(QEasingCurve::OutCubic);
    m_liftAnim->setStartValue(0.0);
    m_liftAnim->setEndValue(1.0);
    connect(m_liftAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
        m_lift = v.toReal();
        for (const auto &i : {m_hover, m_prev}) {
            if (i.isValid()) viewport()->update(visualRect(i).adjusted(-4, -6, 4, 6));
        }
    });
    setUniformRowHeights(false);
    setAnimated(false);
    setFrameShape(QFrame::NoFrame);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // The page scrolls, not the list: the connect card above scrolls away with it.
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(this, &QTreeView::expanded, this, &ServerListView::fitHeight);
    connect(this, &QTreeView::collapsed, this, &ServerListView::fitHeight);
    setContextMenuPolicy(Qt::CustomContextMenu);
    setItemDelegate(new ServerItemDelegate(this));

    // Polls the updater: any way a subscription update starts (button, startup, schedule) makes its icon turn.
    m_spinTimer = new QTimer(this);
    m_spinTimer->setInterval(50);
    connect(m_spinTimer, &QTimer::timeout, this, [this] {
        auto *m = qobject_cast<ServerListModel *>(model());
        if (m == nullptr || !isVisible()) return;
        QSet<int> busy;
        for (int row = 0; row < m->rowCount(); ++row) {
            const int gid = m->groupIdAt(m->index(row, 0));
            if (Subscription::updater()->IsBusy(gid)) busy.insert(gid);
        }
        if (busy.isEmpty() && m_updating.isEmpty()) return;
        const auto finished = m_updating - busy;
        m_updating = busy;
        m_spin = std::fmod(m_spin + 30.0, 360.0);
        for (int row = 0; row < m->rowCount(); ++row) {
            const QModelIndex idx = m->index(row, 0);
            const int gid = m->groupIdAt(idx);
            if (busy.contains(gid) || finished.contains(gid)) viewport()->update(visualRect(idx));
        }
    });
    m_spinTimer->start();
}

bool ServerListView::updatingAngle(const QModelIndex &group, qreal *angle) const {
    auto *m = qobject_cast<ServerListModel *>(model());
    if (m == nullptr || !ServerListModel::isGroup(group) || !m_updating.contains(m->groupIdAt(group))) return false;
    *angle = m_spin;
    return true;
}

void ServerListView::expandGroup(int gid) {
    if (auto *m = qobject_cast<ServerListModel *>(model())) {
        if (const auto idx = m->indexOfGroup(gid); idx.isValid()) expand(idx);
    }
}

void ServerListView::mousePressEvent(QMouseEvent *event) {
    const QModelIndex idx = indexAt(event->pos());
    auto *m = qobject_cast<ServerListModel *>(model());
    if (!idx.isValid() || !m || event->button() != Qt::LeftButton) {
        QTreeView::mousePressEvent(event);
        return;
    }
    const QRect rect = visualRect(idx);
    const int gid = m->groupIdAt(idx);
    if (ServerListModel::isGroup(idx)) {
        const QRect content = rect.adjusted(0, kGroupGap, 0, 0);
        if (idx.data(ServerListModel::IsSubscriptionRole).toBool() && ServerItemDelegate::refreshButtonRect(content).contains(event->pos())) {
            emit groupRefreshClicked(gid);
            return;
        }
        if (ServerItemDelegate::infoButtonRect(content).contains(event->pos())) {
            emit groupInfoClicked(gid);
            return;
        }
        // Opening or closing a group must not change what is selected: a click here is not on a config.
        // Collapsing deselects the rows it hides, so the selection is kept aside and put back as soon as its group is visible.
        m_toggling = true;
        setExpanded(idx, !isExpanded(idx));
        restoreKeptSelection();
        m_toggling = false;
        emit groupToggled(gid, isExpanded(idx));
        return;
    }
    QTreeView::mousePressEvent(event);
    if (ServerItemDelegate::infoButtonRect(rect).contains(event->pos())) {
        emit profileInfoClicked(gid, idx.data(ServerListModel::ProfileIdRole).toInt());
    }
}

qreal ServerListView::liftOf(const QModelIndex &index) const {
    if (index == m_hover) return m_lift;
    if (index == m_prev) return 1.0 - m_lift;
    return 0.0;
}

void ServerListView::hoverTo(const QModelIndex &index) {
    const QModelIndex target = (index.isValid() && !ServerListModel::isGroup(index)) ? index : QModelIndex();
    if (target == m_hover) return;
    m_prev = m_hover;
    m_hover = target;
    m_liftAnim->stop();
    m_liftAnim->start();
}

void ServerListView::mouseMoveEvent(QMouseEvent *event) {
    hoverTo(indexAt(event->pos()));
    QTreeView::mouseMoveEvent(event);
}

void ServerListView::leaveEvent(QEvent *event) {
    hoverTo({});
    QTreeView::leaveEvent(event);
}

void ServerListView::mouseDoubleClickEvent(QMouseEvent *event) {
    const QModelIndex idx = indexAt(event->pos());
    if (idx.isValid() && !ServerListModel::isGroup(idx) && event->button() == Qt::LeftButton) {
        auto *m = qobject_cast<ServerListModel *>(model());
        emit profileActivated(m->groupIdAt(idx), idx.data(ServerListModel::ProfileIdRole).toInt());
        return;
    }
    // Group headers toggle on a single press; ignore the second one so it does not flip back.
    if (idx.isValid()) return;
    QTreeView::mouseDoubleClickEvent(event);
}

void ServerListView::rememberSelection() {
    auto *m = qobject_cast<ServerListModel *>(model());
    if (m == nullptr || selectionModel() == nullptr) return;
    int gid = -1;
    QList<int> ids;
    for (const QModelIndex &sel : selectionModel()->selectedRows()) {
        if (ServerListModel::isGroup(sel)) continue;
        const int g = m->groupIdAt(sel);
        if (gid < 0) gid = g;
        if (g == gid) ids << sel.data(ServerListModel::ProfileIdRole).toInt();
    }
    // Anything else (a group picked, a click on nothing) is a deliberate change: nothing to keep.
    m_keptGroup = gid;
    m_keptIds = ids;
}

void ServerListView::restoreKeptSelection() {
    auto *m = qobject_cast<ServerListModel *>(model());
    if (m == nullptr || m_keptIds.isEmpty() || !selectionModel()->selectedIndexes().isEmpty()) return;
    const QModelIndex group = m->indexOfGroup(m_keptGroup);
    if (!group.isValid() || !isExpanded(group)) return;
    bool first = true;
    for (const int pid : std::as_const(m_keptIds)) {
        const QModelIndex row = m->indexOfProfile(m_keptGroup, pid);
        if (!row.isValid()) continue;
        if (first) selectionModel()->setCurrentIndex(row, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        else selectionModel()->select(row, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        first = false;
    }
}

void ServerListView::setModel(QAbstractItemModel *m) {
    QTreeView::setModel(m);
    if (m == nullptr) return;
    connect(selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (!m_toggling) rememberSelection();
    });
    connect(m, &QAbstractItemModel::modelReset, this, &ServerListView::fitHeight);
    connect(m, &QAbstractItemModel::rowsInserted, this, &ServerListView::fitHeight);
    connect(m, &QAbstractItemModel::rowsRemoved, this, &ServerListView::fitHeight);
    connect(m, &QAbstractItemModel::layoutChanged, this, &ServerListView::fitHeight);
    fitHeight();
}

void ServerListView::fitHeight() {
    if (m_fitQueued) return;
    m_fitQueued = true;
    QMetaObject::invokeMethod(this, [this] {
        m_fitQueued = false;
        auto *m = model();
        if (m == nullptr) return;
        int total = 8;
        for (int row = 0; row < m->rowCount(); ++row) {
            const QModelIndex idx = m->index(row, 0);
            total += kGroupHeight;
            if (isExpanded(idx)) total += m->rowCount(idx) * kProfileHeight;
        }
        setFixedHeight(total);
    }, Qt::QueuedConnection);
}
