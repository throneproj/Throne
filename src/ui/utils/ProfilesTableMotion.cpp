#include "include/ui/utils/ProfilesTableMotion.h"

#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/MotionPrefs.h"
#include "include/ui/utils/ProfilesFilterProxyModel.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ProfilesTableView.h"

#include <QHeaderView>
#include <QHoverEvent>
#include <QItemSelectionModel>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QScrollBar>
#include <QStyleOptionViewItem>
#include <QThread>
#include <QtMath>

#include <algorithm>
#include <climits>
#include <cmath>

namespace {
    constexpr int kFastFrameMs = 16;
    constexpr int kSlowFrameMs = 40;
    constexpr int kClassicLookMs = 260;
    constexpr int kCheckDrawMs = 260;
    constexpr int kCheckUndrawMs = 140;
    constexpr int kCheckAfterGlideMs = 210;
    constexpr int kCheckAfterFadeMs = 60;
    constexpr int kBandGlideMs = 300;
    constexpr int kBandFadeMs = 220;
    constexpr int kBandDimMs = 200;
    constexpr qreal kBandDimmed = 0.45;
    constexpr int kSelectionGlideMs = 170;
    constexpr int kHoverInMs = 70;
    constexpr int kHoverOutMs = 130;
    constexpr int kSpinnerTurnMs = 900;
    constexpr int kFlashMs = 700;
    constexpr int kLocateRiseMs = 120;
    constexpr int kLocateHoldMs = 280;
    constexpr int kLocateFallMs = 700;
    constexpr int kLocateMs = kLocateRiseMs + kLocateHoldMs + kLocateFallMs;
    constexpr int kProgressInMs = 160;
    constexpr int kProgressMoveMs = 240;
    constexpr int kProgressOutMs = 250;
    constexpr int kGlideMoveMs = 340;
    constexpr int kGlideTotalMs = 430;
    // Per snapshot, in device pixels; the glide holds two for its 430 ms.
    constexpr qint64 kGlideMaxPixels = 6'000'000;
    // The glide paints the table twice more, so it is skipped where one paint already overruns a 60 Hz frame.
    constexpr qreal kGlideMaxPaintNs = 16'000'000;

    // Opaque for its whole run, so the table underneath is never repainted for it.
    class ProfilesTableGlideOverlay : public QWidget {
    public:
        ProfilesTableGlideOverlay(const ProfilesTableMotion *motion, QWidget *parent)
            : QWidget(parent), m_motion(motion) {
            setAttribute(Qt::WA_TransparentForMouseEvents);
            setAttribute(Qt::WA_OpaquePaintEvent);
            setAttribute(Qt::WA_NoSystemBackground);
            hide();
        }

    protected:
        void paintEvent(QPaintEvent *) override {
            QPainter painter(this);
            m_motion->paintGlide(&painter, rect());
        }

    private:
        const ProfilesTableMotion *m_motion;
    };

    class ProfilesTableProgressLine : public QWidget {
    public:
        ProfilesTableProgressLine(const ProfilesTableMotion *motion, QWidget *parent)
            : QWidget(parent), m_motion(motion) {
            setAttribute(Qt::WA_TransparentForMouseEvents);
            hide();
        }

    protected:
        void paintEvent(QPaintEvent *) override {
            QPainter painter(this);
            m_motion->paintProgress(&painter, rect());
        }

    private:
        const ProfilesTableMotion *m_motion;
    };
}

qreal ProfilesTableMotion::Anim::valueAt(qint64 now) const {
    if (duration <= 0) return to;
    const qint64 begin = start + delay;
    if (now <= begin) return from;
    if (now >= begin + duration) return to;
    qreal t = qreal(now - begin) / duration;
    switch (curve) {
    case Curve::Linear: break;
    case Curve::OutCubic: {
        const qreal u = 1 - t;
        t = 1 - u * u * u;
        break;
    }
    case Curve::InOutCubic: {
        if (t < 0.5) {
            t = 4 * t * t * t;
        } else {
            const qreal u = 2 - 2 * t;
            t = 1 - u * u * u / 2;
        }
        break;
    }
    }
    return from + (to - from) * t;
}

bool ProfilesTableMotion::Anim::changedBetween(qint64 since, qint64 now) const {
    if (duration <= 0 || from == to) return false;
    const qint64 begin = start + delay;
    return begin < now && begin + duration > since;
}

ProfilesTableMotion::ProfilesTableMotion(ProfilesTableView *view)
    : QObject(view), m_view(view) {
    m_clock.start();
    connect(&m_timer, &QTimer::timeout, this, &ProfilesTableMotion::tick);
    view->viewport()->installEventFilter(this);
    connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this, &ProfilesTableMotion::scrolled);
    connect(view->horizontalScrollBar(), &QScrollBar::valueChanged, this, &ProfilesTableMotion::columnsChanged);
    connect(themeManager(), &ThemeManager::themeChanged, this, [this] {
        updateTracking();
        snap();
    });
}

ProfilesTableMotion::~ProfilesTableMotion() {
    delete m_glideOverlay.data();
    delete m_progressLine.data();
}

ProfilesTableMotion::Anim ProfilesTableMotion::anim(qreal from, qreal to, int duration, Curve curve, int delay) const {
    if (from == to || duration <= 0) return held(to);
    return Anim{now(), delay, duration, from, to, curve};
}

ProfilesTableMotion::Anim ProfilesTableMotion::held(qreal value) {
    Anim held;
    held.from = held.to = value;
    return held;
}

bool ProfilesTableMotion::canRun() const {
    return m_view->isVisible() && !(m_view->window()->windowState() & Qt::WindowMinimized);
}

bool ProfilesTableMotion::canAnimate() const {
    return canRun() && MotionPrefs::enabled();
}

bool ProfilesTableMotion::ownsSelection() const {
    return m_refined && !themeManager()->tokens.runningRow.isValid();
}

void ProfilesTableMotion::setModels(ProfilesTableModel *model, ProfilesFilterProxyModel *proxy) {
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    if (m_proxy) disconnect(m_proxy, nullptr, this, nullptr);
    cancelGlide();
    m_model = model;
    m_proxy = proxy;
    m_inReorder = false;
    if (m_model) {
        connect(m_model, &ProfilesTableModel::aboutToReorder, this, &ProfilesTableMotion::beforeReorder);
        connect(m_model, &ProfilesTableModel::reordered, this, &ProfilesTableMotion::afterReorder);
    }
    if (QAbstractItemModel *rows = m_proxy ? static_cast<QAbstractItemModel *>(m_proxy) : m_model) {
        connect(rows, &QAbstractItemModel::modelReset, this, &ProfilesTableMotion::rowsChanged);
        connect(rows, &QAbstractItemModel::layoutChanged, this, &ProfilesTableMotion::rowsChanged);
        connect(rows, &QAbstractItemModel::rowsInserted, this, &ProfilesTableMotion::rowsChanged);
        connect(rows, &QAbstractItemModel::rowsRemoved, this, &ProfilesTableMotion::rowsChanged);
    }
    if (QItemSelectionModel *selection = m_view->selectionModel()) {
        connect(selection, &QItemSelectionModel::selectionChanged, this, &ProfilesTableMotion::selectionChanged, Qt::UniqueConnection);
    }
    connect(m_view->horizontalHeader(), &QHeaderView::sectionResized, this, &ProfilesTableMotion::columnsChanged, Qt::UniqueConnection);
    connect(m_view->horizontalHeader(), &QHeaderView::sectionMoved, this, &ProfilesTableMotion::columnsChanged, Qt::UniqueConnection);
    watchWindow();
    rowsChanged();
}

void ProfilesTableMotion::setRefined(bool refined) {
    m_refined = refined;
    if (!m_refined && m_progressLine) m_progressLine->hide();
    updateTracking();
    m_selRow = singleSelectedRow();
    snap();
}

void ProfilesTableMotion::snap() {
    const bool enabled = MotionPrefs::enabled();
    cancelGlide();
    m_looks.clear();
    m_flashes.clear();
    m_locateId = -1;
    m_bandGliding = false;
    m_selGliding = false;
    m_hover.clear();
    if (m_hoverRow >= 0 && ownsSelection()) m_hover.insert(m_hoverRow, held(1));
    else m_hoverRow = -1;
    const qreal band = bandTargetOpacity();
    m_bandId = m_refined && band > 0 ? m_runningId : -1;
    m_bandOpacity = held(band);
    m_bandRowValid = false;
    m_spinners = enabled && !m_pending.isEmpty();
    m_connectingShown = enabled && m_connectingId >= 0;
    m_progress = held(m_progress.to);
    m_progressOpacity = held(m_refined ? m_progressOpacity.to : 0);
    if (m_progressLine) {
        m_progressLine->setVisible(m_progressOpacity.to > 0);
        m_progressLine->update();
    }
    repaintAll();
    ensureClock();
}

void ProfilesTableMotion::viewGeometryChanged() {
    placeProgressLine();
}

void ProfilesTableMotion::watchWindow() {
    QWidget *window = m_view->window();
    if (window == m_watchedWindow) return;
    if (m_watchedWindow) m_watchedWindow->removeEventFilter(this);
    m_watchedWindow = window;
    if (window != nullptr && window != m_view) window->installEventFilter(this);
}

void ProfilesTableMotion::updateTracking() {
    QWidget *viewport = m_view->viewport();
    // Fusion sets no WA_Hover on item views, so the wash follows mouse moves.
    if (ownsSelection()) {
        if (!viewport->hasMouseTracking()) {
            viewport->setMouseTracking(true);
            m_trackingSet = true;
        }
        return;
    }
    if (m_trackingSet) {
        viewport->setMouseTracking(false);
        m_trackingSet = false;
    }
    m_hover.clear();
    m_hoverRow = -1;
}

// ---- clock

void ProfilesTableMotion::ensureClock() {
    int interval = 0;
    if (canRun()) {
        const qint64 t = now();
        const auto running = [t](const Anim &a) { return a.runningAt(t); };
        const bool fast = m_bandGliding || m_selGliding || m_glideState == GlideState::Running || m_locateId >= 0
                          || (m_bandId >= 0 && m_bandOpacity.runningAt(t))
                          || std::any_of(m_looks.cbegin(), m_looks.cend(), running)
                          || std::any_of(m_hover.cbegin(), m_hover.cend(), running);
        const bool slow = m_spinners || m_connectingShown || !m_flashes.isEmpty() || m_progress.runningAt(t)
                          || m_progressOpacity.runningAt(t);
        interval = fast ? kFastFrameMs : slow ? kSlowFrameMs : 0;
    }
    if (interval == 0) {
        m_timer.stop();
        return;
    }
    if (m_timer.isActive() && m_timer.interval() == interval) return;
    if (!m_timer.isActive()) m_lastTick = m_lastSlowTick = now();
    m_timer.setTimerType(interval == kFastFrameMs ? Qt::PreciseTimer : Qt::CoarseTimer);
    m_timer.start(interval);
}

void ProfilesTableMotion::tick() {
    if (!canRun()) {
        snap();
        return;
    }
    const qint64 t = now();
    const qint64 since = m_lastTick;
    m_lastTick = t;
    // Spinners and flashes are slow enough for 25 frames a second, even while a row glides.
    const qint64 slowSince = m_lastSlowTick;
    const bool slowDue = t - m_lastSlowTick >= kSlowFrameMs - 4;
    if (slowDue) m_lastSlowTick = t;

    QRegion cells, header;
    const int viewportWidth = m_view->viewport()->width();
    const int headerWidth = m_view->verticalHeader()->width();
    // From one frame's position to the next: a repaint between ticks may have drawn the band anywhere in between.
    const auto addSpan = [&](qreal from, qreal to, bool toHeader) {
        const QRect span = spanRect(from, to);
        if (span.isEmpty()) return;
        cells += span;
        if (toHeader) header += QRect(0, span.y(), headerWidth, span.height());
    };
    const auto addProfile = [&](int profileId, bool toCells, bool toHeader) {
        const int row = proxyRowOf(profileId);
        if (row < 0) return;
        const int top = m_view->rowViewportPosition(row);
        const int height = m_view->rowHeight(row);
        if (toCells) cells += QRect(0, top, viewportWidth, height);
        if (toHeader) header += QRect(0, top, headerWidth, height);
    };

    for (auto it = m_looks.begin(); it != m_looks.end();) {
        if (it->changedBetween(since, t)) addProfile(it.key(), !m_refined, true);
        if (!it->runningAt(t) && it->to == (it.key() == m_runningId ? 1 : 0)) {
            it = m_looks.erase(it);
        } else {
            ++it;
        }
    }

    if (m_bandId >= 0 && (m_bandGliding || m_bandOpacity.changedBetween(since, t))) {
        const qreal top = bandTop(t);
        addSpan(m_bandPaintedY, top, true);
        m_bandPaintedY = top;
    }
    if (m_bandGliding && !m_bandGlide.runningAt(t)) m_bandGliding = false;
    if (m_bandId >= 0 && !m_bandOpacity.runningAt(t) && m_bandOpacity.to <= 0) {
        m_bandId = -1;
        m_bandRowValid = false;
    }

    if (m_selGliding) {
        const qreal top = selectionTop(t);
        addSpan(m_selPaintedY, top, false);
        m_selPaintedY = top;
        if (!m_selGlide.runningAt(t)) m_selGliding = false;
    }

    for (auto it = m_hover.begin(); it != m_hover.end();) {
        if (it->changedBetween(since, t)) {
            const qreal top = m_view->rowViewportPosition(it.key());
            addSpan(top, top, false);
        }
        if (!it->runningAt(t) && it->to <= 0) {
            it = m_hover.erase(it);
        } else {
            ++it;
        }
    }

    if (slowDue) {
        if (m_spinners || !m_flashes.isEmpty()) {
            int first = 0, last = -1;
            if (visibleRows(&first, &last)) {
                for (int row = first; row <= last; ++row) {
                    const int id = idAtRow(row);
                    if (m_spinners && m_pending.contains(id)) {
                        cells += spinnerRect(row);
                    } else if (const auto flash = m_flashes.constFind(id);
                               flash != m_flashes.cend() && *flash < t && *flash + kFlashMs > slowSince) {
                        cells += cellRect(row, m_flashColumn);
                    }
                }
            }
            for (auto it = m_flashes.begin(); it != m_flashes.end();) {
                if (t - *it >= kFlashMs) {
                    it = m_flashes.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (m_connectingShown) addProfile(m_connectingId, false, true);
    }

    if (m_locateId >= 0) {
        // The row may have scrolled or moved since the last frame: clear where it was drawn, draw where it is.
        cells += m_locatePainted;
        m_locatePainted = rowSpanRect(proxyRowOf(m_locateId));
        cells += m_locatePainted;
        if (t - m_locateStart >= kLocateMs) {
            m_locateId = -1;
            m_locatePainted = {};
        }
    }

    if (m_progressLine && m_progressLine->isVisible()) {
        const bool fading = m_progressOpacity.changedBetween(since, t);
        if (fading || m_progress.changedBetween(since, t)) repaintProgress(t, fading);
        if (!m_progressOpacity.runningAt(t) && m_progressOpacity.to <= 0) m_progressLine->hide();
    }

    if (m_glideState == GlideState::Running) {
        if (t - m_glideStart >= kGlideTotalMs) {
            cancelGlide();
        } else if (m_glideOverlay) {
            m_glideOverlay->update();
        }
    }

    if (!cells.isEmpty()) m_view->viewport()->update(cells);
    if (!header.isEmpty()) m_view->verticalHeader()->viewport()->update(header);
    ensureClock();
}

// ---- geometry

int ProfilesTableMotion::proxyRowOf(int profileId) const {
    if (m_model == nullptr || profileId < 0) return -1;
    const int source = m_model->indexOfProfile(profileId);
    if (source < 0) return -1;
    return m_proxy ? m_proxy->toProxyRow(source) : source;
}

int ProfilesTableMotion::idAtRow(int row) const {
    if (m_model == nullptr || row < 0) return -1;
    return m_model->profileIdAt(m_proxy ? m_proxy->toSourceRow(row) : row);
}

bool ProfilesTableMotion::visibleRows(int *first, int *last) const {
    const QAbstractItemModel *rows = m_view->model();
    const int height = m_view->viewport()->height();
    if (rows == nullptr || rows->rowCount() == 0 || height <= 0) return false;
    *first = m_view->rowAt(0);
    if (*first < 0) return false;
    *last = m_view->rowAt(height - 1);
    if (*last < 0) *last = rows->rowCount() - 1;
    return true;
}

int ProfilesTableMotion::lineHeight() const {
    return m_view->verticalHeader()->defaultSectionSize();
}

bool ProfilesTableMotion::lineOnScreen(qreal top) const {
    return top > kNoPos / 2 && top + lineHeight() > 0 && top < m_view->viewport()->height();
}

QRect ProfilesTableMotion::spanRect(qreal from, qreal to) const {
    if (from <= kNoPos / 2) from = to;
    if (to <= kNoPos / 2) to = from;
    if (from <= kNoPos / 2) return {};
    const QWidget *viewport = m_view->viewport();
    const qreal top = std::min(from, to);
    const qreal bottom = std::max(from, to) + lineHeight();
    return QRectF(0, top, viewport->width(), bottom - top).toAlignedRect() & viewport->rect();
}

QRect ProfilesTableMotion::cellRect(int row, int column) const {
    return {m_view->columnViewportPosition(column), m_view->rowViewportPosition(row), m_view->columnWidth(column), m_view->rowHeight(row)};
}

QRect ProfilesTableMotion::rowSpanRect(int row) const {
    if (row < 0) return {};
    const QHeaderView *header = m_view->horizontalHeader();
    int left = INT_MAX, right = INT_MIN;
    for (int column = 0; column < header->count(); ++column) {
        if (header->isSectionHidden(column)) continue;
        const int x = m_view->columnViewportPosition(column);
        left = std::min(left, x);
        right = std::max(right, x + m_view->columnWidth(column));
    }
    if (left >= right) return {};
    return QRect(left, m_view->rowViewportPosition(row), right - left, m_view->rowHeight(row)) & m_view->viewport()->rect();
}

QRect ProfilesTableMotion::spinnerRect(int row) const {
    const QPointF center = spinnerCenter(cellRect(row, m_testColumn), m_refined);
    constexpr int reach = kSpinnerRadius + 2;
    return {qFloor(center.x()) - reach, qFloor(center.y()) - reach, 2 * reach + 2, 2 * reach + 2};
}

void ProfilesTableMotion::dirtySpan(qreal from, qreal to, bool header) {
    const QRect span = spanRect(from, to);
    if (span.isEmpty()) return;
    m_view->viewport()->update(span);
    if (header) m_view->verticalHeader()->viewport()->update(QRect(0, span.y(), m_view->verticalHeader()->width(), span.height()));
}

void ProfilesTableMotion::dirtyProfile(int profileId, bool cells, bool header) {
    const int row = proxyRowOf(profileId);
    if (row < 0) return;
    const int top = m_view->rowViewportPosition(row);
    const int height = m_view->rowHeight(row);
    if (top + height <= 0 || top >= m_view->viewport()->height()) return;
    if (cells) m_view->viewport()->update(QRect(0, top, m_view->viewport()->width(), height));
    if (header) m_view->verticalHeader()->viewport()->update(QRect(0, top, m_view->verticalHeader()->width(), height));
}

void ProfilesTableMotion::repaintAll() {
    m_view->viewport()->update();
    m_view->verticalHeader()->viewport()->update();
}

// ---- running row

void ProfilesTableMotion::startDispatched(int profileId) {
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, profileId] { startDispatched(profileId); }, Qt::QueuedConnection);
        return;
    }
    m_dispatchedId = profileId;
    if (m_connecting) sync(m_runningId, true);
}

void ProfilesTableMotion::sync(int runningId, bool connecting) {
    const int connectingId = connecting ? m_dispatchedId : -1;
    // A start that ended no longer names the next one.
    if (!connecting && m_connecting) m_dispatchedId = -1;
    m_connecting = connecting;
    if (runningId == m_runningId && connectingId == m_connectingId) return;

    const int oldRunning = m_runningId;
    const int oldConnecting = m_connectingId;
    m_runningId = runningId;
    m_connectingId = connectingId;
    const bool animate = canAnimate();

    const bool shown = connectingId >= 0 && MotionPrefs::enabled();
    if (shown != m_connectingShown || oldConnecting != connectingId) {
        dirtyProfile(oldConnecting, false, true);
        dirtyProfile(connectingId, false, true);
        m_connectingShown = shown;
    }
    const bool glided = updateBand(animate);
    QSet<int> touched{oldRunning, runningId, oldConnecting, connectingId};
    for (auto it = m_looks.cbegin(); it != m_looks.cend(); ++it) touched.insert(it.key());
    touched.remove(-1);
    for (const int id : std::as_const(touched)) updateLook(id, oldRunning, animate, glided);
    ensureClock();
}

qreal ProfilesTableMotion::lookTarget(int profileId) const {
    // Switching away dims the old row at once; the new one takes the look only once it runs.
    return profileId == m_runningId && (m_connectingId < 0 || m_connectingId == profileId) ? 1 : 0;
}

void ProfilesTableMotion::updateLook(int profileId, int oldRunning, bool animate, bool glided) {
    const qint64 t = now();
    const qreal target = lookTarget(profileId);
    const qreal model = profileId == m_runningId ? 1 : 0;
    const auto it = m_looks.find(profileId);
    const bool had = it != m_looks.end();
    // Without an entry the row showed what the model did before this change.
    const qreal shown = had ? it->valueAt(t) : (profileId == oldRunning ? 1 : 0);
    if (!animate) {
        if (had) m_looks.erase(it);
        if (shown != model) dirtyProfile(profileId, !m_refined, true);
        return;
    }
    if (had && it->to == target) {
        if (target == model && !it->runningAt(t)) m_looks.erase(it);
        return;
    }
    if (!had && shown == target && target == model) return;

    Anim next;
    if (shown == target) {
        next = held(target);
    } else if (!m_refined) {
        next = anim(shown, target, kClassicLookMs, Curve::InOutCubic);
    } else if (target > shown) {
        next = anim(shown, target, kCheckDrawMs, Curve::OutCubic, glided ? kCheckAfterGlideMs : kCheckAfterFadeMs);
    } else {
        next = anim(shown, target, kCheckUndrawMs, Curve::OutCubic);
    }
    if (next.to == model && !next.runningAt(t)) {
        if (had) m_looks.erase(it);
    } else {
        m_looks.insert(profileId, next);
    }
    dirtyProfile(profileId, !m_refined, true);
}

qreal ProfilesTableMotion::runningLook(int profileId, bool modelRunning) const {
    if (const auto it = m_looks.constFind(profileId); it != m_looks.cend()) return it->valueAt(now());
    return modelRunning ? 1 : 0;
}

qreal ProfilesTableMotion::classicLook(int profileId) const {
    if (m_refined || m_looks.isEmpty()) return -1;
    const auto it = m_looks.constFind(profileId);
    return it != m_looks.cend() ? it->valueAt(now()) : -1;
}

qreal ProfilesTableMotion::bandTargetOpacity() const {
    if (m_runningId < 0) return 0;
    return m_connectingId >= 0 && m_connectingId != m_runningId ? kBandDimmed : 1;
}

QColor ProfilesTableMotion::bandColor(bool dark, qreal opacity) const {
    const ThemeTokens &tokens = themeManager()->tokens;
    if (tokens.runningRow.isValid()) return withAlpha(tokens.runningRow, tokens.runningRow.alphaF() * opacity);
    return withAlpha(tokens.accent, (dark ? 0.17 : 0.13) * opacity);
}

int ProfilesTableMotion::bandRow() const {
    if (!m_bandRowValid) {
        m_bandRow = proxyRowOf(m_bandId);
        m_bandRowValid = true;
    }
    return m_bandRow;
}

qreal ProfilesTableMotion::bandTop(qint64 t) const {
    if (m_bandId < 0) return kNoPos;
    if (m_bandGliding) return m_bandFromY + (m_bandToY - m_bandFromY) * m_bandGlide.valueAt(t);
    const int row = bandRow();
    return row >= 0 ? m_view->rowViewportPosition(row) : kNoPos;
}

bool ProfilesTableMotion::updateBand(bool animate) {
    if (!m_refined) return false;
    const qint64 t = now();
    const qreal target = bandTargetOpacity();
    const qreal opacity = m_bandId >= 0 ? m_bandOpacity.valueAt(t) : 0;
    const qreal fromTop = bandTop(t);
    dirtySpan(m_bandGliding ? m_bandPaintedY : fromTop, fromTop, true);
    bool glided = false;
    if (!animate) {
        m_bandGliding = false;
        m_bandId = target > 0 ? m_runningId : -1;
        m_bandRowValid = false;
        m_bandOpacity = held(target);
    } else if (m_runningId < 0) {
        // Stopped: it fades where it is.
        m_bandOpacity = anim(opacity, 0, kBandFadeMs, Curve::OutCubic);
    } else if (m_runningId == m_bandId) {
        m_bandOpacity = anim(opacity, target, opacity > 0 ? kBandDimMs : kBandFadeMs, Curve::OutCubic);
    } else {
        m_bandId = m_runningId;
        m_bandRowValid = false;
        const int row = bandRow();
        const qreal toTop = row >= 0 ? m_view->rowViewportPosition(row) : kNoPos;
        if (opacity > 0 && lineOnScreen(fromTop) && lineOnScreen(toTop)) {
            m_bandFromY = fromTop;
            m_bandToY = toTop;
            m_bandGlide = anim(0, 1, kBandGlideMs, Curve::OutCubic);
            m_bandGliding = true;
            m_bandOpacity = anim(opacity, target, kBandGlideMs, Curve::OutCubic);
            glided = true;
        } else {
            m_bandGliding = false;
            m_bandOpacity = anim(0, target, kBandFadeMs, Curve::OutCubic);
        }
    }
    m_bandPaintedY = bandTop(t);
    dirtySpan(m_bandPaintedY, m_bandPaintedY, true);
    return glided;
}

// ---- selection and hover

int ProfilesTableMotion::singleSelectedRow() const {
    const QItemSelectionModel *selection = m_view->selectionModel();
    if (selection == nullptr) return -1;
    const QItemSelection ranges = selection->selection();
    if (ranges.size() != 1) return -1;
    return ranges.constFirst().top() == ranges.constFirst().bottom() ? ranges.constFirst().top() : -1;
}

qreal ProfilesTableMotion::selectionTop(qint64 t) const {
    return m_selFromY + (m_selToY - m_selFromY) * m_selGlide.valueAt(t);
}

void ProfilesTableMotion::selectionChanged() {
    const int row = singleSelectedRow();
    const int old = m_selRow;
    m_selRow = row;
    if (!ownsSelection() || row == old) return;
    const qint64 t = now();
    const qreal from = m_selGliding ? selectionTop(t) : old >= 0 ? m_view->rowViewportPosition(old) : kNoPos;
    if (m_selGliding) {
        dirtySpan(m_selPaintedY, from, false);
        m_selGliding = false;
    }
    if (row < 0 || !lineOnScreen(from) || !canAnimate()) return;
    const qreal to = m_view->rowViewportPosition(row);
    if (!lineOnScreen(to)) return;
    m_selFromY = from;
    m_selToY = to;
    m_selGlide = anim(0, 1, kSelectionGlideMs, Curve::OutCubic);
    m_selGliding = true;
    m_selPaintedY = from;
    dirtySpan(from, from, false);
    dirtySpan(to, to, false);
    ensureClock();
}

void ProfilesTableMotion::setHoverRow(int row, bool fade) {
    if (row == m_hoverRow) return;
    const qint64 t = now();
    const bool animate = fade && canAnimate();
    if (m_hoverRow >= 0) {
        const auto it = m_hover.constFind(m_hoverRow);
        const qreal value = it != m_hover.cend() ? it->valueAt(t) : 0;
        if (animate && value > 0) {
            m_hover.insert(m_hoverRow, anim(value, 0, qMax(1, qRound(kHoverOutMs * value)), Curve::OutCubic));
        } else {
            m_hover.remove(m_hoverRow);
        }
        dirtySpan(m_view->rowViewportPosition(m_hoverRow), m_view->rowViewportPosition(m_hoverRow), false);
    }
    m_hoverRow = row;
    if (row >= 0) {
        const auto it = m_hover.constFind(row);
        const qreal value = it != m_hover.cend() ? it->valueAt(t) : 0;
        m_hover.insert(row, animate ? anim(value, 1, qMax(1, qRound(kHoverInMs * (1 - value))), Curve::OutCubic) : held(1));
        dirtySpan(m_view->rowViewportPosition(row), m_view->rowViewportPosition(row), false);
    }
    ensureClock();
}

void ProfilesTableMotion::takeFrame() {
    m_frame.t = frameTime();
    m_frame.dark = isDark(m_view->palette());
    m_frame.bandTop = kNoPos;
    if (m_bandId >= 0) {
        if (const qreal opacity = m_bandOpacity.valueAt(m_frame.t); opacity > 0) {
            m_frame.bandTop = bandTop(m_frame.t);
            m_frame.band = bandColor(m_frame.dark, opacity);
        }
    }
    m_frame.selTop = m_selGliding ? selectionTop(m_frame.t) : kNoPos;
}

void ProfilesTableMotion::stopGlides() {
    if (!m_bandGliding && !m_selGliding) return;
    m_bandGliding = false;
    m_selGliding = false;
    repaintAll();
}

void ProfilesTableMotion::scrolled() {
    if (m_glideState == GlideState::Running) cancelGlide();
    stopGlides();
    // The rows moved under a still pointer.
    if (m_hoverInside && ownsSelection()) setHoverRow(m_view->rowAt(m_hoverPos.y()), false);
}

void ProfilesTableMotion::columnsChanged() {
    if (m_glideState == GlideState::Running) cancelGlide();
}

void ProfilesTableMotion::rowsChanged() {
    m_bandRowValid = false;
    if (!m_inReorder) cancelGlide();
    stopGlides();
    // A reset clears the selection without selectionChanged.
    m_selRow = singleSelectedRow();
    m_hover.clear();
    m_hoverRow = -1;
    if (m_hoverInside && ownsSelection()) setHoverRow(m_view->rowAt(m_hoverPos.y()), false);
}

bool ProfilesTableMotion::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_watchedWindow) {
        if (event->type() == QEvent::WindowStateChange) {
            if (canRun()) ensureClock();
            else snap();
        }
        return false;
    }
    if (watched != m_view->viewport()) return false;
    switch (event->type()) {
    case QEvent::Paint:
        if (m_refined) takeFrame();
        break;
    case QEvent::MouseMove:
    case QEvent::HoverMove:
        if (ownsSelection()) {
            m_hoverPos = event->type() == QEvent::MouseMove ? static_cast<QMouseEvent *>(event)->position().toPoint()
                                                            : static_cast<QHoverEvent *>(event)->position().toPoint();
            m_hoverInside = true;
            setHoverRow(m_view->rowAt(m_hoverPos.y()), true);
        }
        break;
    case QEvent::Leave:
    case QEvent::HoverLeave:
        m_hoverInside = false;
        setHoverRow(-1, true);
        break;
    case QEvent::Resize:
    case QEvent::Move:
        cancelGlide();
        stopGlides();
        placeProgressLine();
        break;
    case QEvent::Show:
        watchWindow();
        ensureClock();
        break;
    case QEvent::Hide:
        snap();
        break;
    default:
        break;
    }
    return false;
}

// ---- tests

void ProfilesTableMotion::beginTests(int column, const QList<int> &profileIds) {
    const qint64 t = now();
    QWidget *viewport = m_view->viewport();
    const auto repaintColumn = [&](int col) {
        if (col >= 0) viewport->update(QRect(m_view->columnViewportPosition(col), 0, m_view->columnWidth(col), viewport->height()));
    };
    if (m_spinners) repaintColumn(m_testColumn);
    if (!m_flashes.isEmpty()) repaintColumn(m_flashColumn);
    m_flashes.clear();
    m_testColumn = column;
    m_pending = QSet<int>(profileIds.cbegin(), profileIds.cend());
    m_testTotal = static_cast<int>(m_pending.size());
    m_testDone = 0;
    m_spinners = !m_pending.isEmpty() && MotionPrefs::enabled();
    if (m_spinners) repaintColumn(column);
    if (m_refined && m_testTotal > 0) {
        if (!m_progressLine) m_progressLine = new ProfilesTableProgressLine(this, m_view);
        placeProgressLine();
        const qreal opacity = m_progressLine->isVisible() ? m_progressOpacity.valueAt(t) : 0;
        m_progress = held(0);
        m_progressOpacity = canAnimate() ? anim(opacity, 1, kProgressInMs, Curve::OutCubic) : held(1);
        m_progressLine->show();
        m_progressLine->raise();
        repaintProgress(t, true);
    }
    ensureClock();
}

void ProfilesTableMotion::testsApplied(const QList<int> &profileIds) {
    if (m_pending.isEmpty()) return;
    const qint64 t = now();
    const bool animate = canAnimate();
    int done = 0;
    for (const int id : profileIds) {
        if (!m_pending.remove(id)) continue;
        ++done;
        if (animate) m_flashes.insert(id, t);
    }
    if (done == 0) return;
    m_testDone += done;
    m_flashColumn = m_testColumn;
    if (m_pending.isEmpty()) m_spinners = false;
    if (m_progressLine && m_progressLine->isVisible() && m_testTotal > 0) {
        const qreal ratio = std::min<qreal>(1, qreal(m_testDone) / m_testTotal);
        m_progress = animate ? anim(m_progress.valueAt(t), ratio, kProgressMoveMs, Curve::OutCubic) : held(ratio);
        if (!animate) repaintProgress(t, false);
    }
    ensureClock();
}

void ProfilesTableMotion::endTests() {
    if (m_spinners && m_testColumn >= 0) {
        QWidget *viewport = m_view->viewport();
        viewport->update(QRect(m_view->columnViewportPosition(m_testColumn), 0, m_view->columnWidth(m_testColumn), viewport->height()));
    }
    m_pending.clear();
    m_spinners = false;
    if (m_progressLine && m_progressLine->isVisible()) {
        if (canAnimate()) {
            m_progressOpacity = anim(m_progressOpacity.valueAt(now()), 0, kProgressOutMs, Curve::OutCubic);
        } else {
            m_progressOpacity = held(0);
            m_progressLine->hide();
        }
    }
    ensureClock();
}

ProfilesTableMotion::CellState ProfilesTableMotion::cellState(int profileId, int column) const {
    CellState state;
    state.look = classicLook(profileId);
    if (m_spinners && column == m_testColumn && m_pending.contains(profileId)) {
        state.pending = true;
    } else if (column == m_flashColumn && !m_flashes.isEmpty()) {
        if (const auto it = m_flashes.constFind(profileId); it != m_flashes.cend()) {
            const qreal reveal = qreal(now() - *it) / kFlashMs;
            if (reveal < 1) state.flash = std::max<qreal>(0, reveal);
        }
    }
    return state;
}

qreal ProfilesTableMotion::spinnerAngle() const {
    return qreal(now() % kSpinnerTurnMs) * 360 / kSpinnerTurnMs;
}

void ProfilesTableMotion::placeProgressLine() {
    if (!m_progressLine) return;
    const QRect viewport = m_view->viewport()->geometry();
    const QRect line(viewport.x(), viewport.y() - 2, viewport.width(), 2);
    if (m_progressLine->geometry() == line) return;
    // A moved or resized widget is repainted whole.
    m_progressLine->setGeometry(line);
    m_progressLine->raise();
    m_progressPaintedWidth = line.width() * std::clamp<qreal>(m_progress.valueAt(frameTime()), 0, 1);
}

void ProfilesTableMotion::repaintProgress(qint64 t, bool whole) {
    if (!m_progressLine || !m_progressLine->isVisible()) return;
    const qreal width = m_progressLine->width() * std::clamp<qreal>(m_progress.valueAt(t), 0, 1);
    if (whole) {
        m_progressLine->update();
    } else {
        // It sits over the header's bottom edge, so each repaint also repaints the header under it.
        const int left = qFloor(std::min(width, m_progressPaintedWidth));
        const int right = qCeil(std::max(width, m_progressPaintedWidth));
        if (right > left) m_progressLine->update(QRect(left, 0, right - left + 1, m_progressLine->height()));
    }
    m_progressPaintedWidth = width;
}

// ---- locate

void ProfilesTableMotion::locate(int profileId) {
    if (m_locateId >= 0) m_view->viewport()->update(m_locatePainted);
    m_locateId = -1;
    m_locatePainted = {};
    const int row = proxyRowOf(profileId);
    if (row < 0 || !canAnimate()) return;
    m_locateId = profileId;
    m_locateStart = now();
    m_locatePainted = rowSpanRect(row);
    m_view->viewport()->update(m_locatePainted);
    ensureClock();
}

qreal ProfilesTableMotion::locateLevel(qint64 t) const {
    const qint64 elapsed = t - m_locateStart;
    if (m_locateId < 0 || elapsed < 0 || elapsed >= kLocateMs) return 0;
    if (elapsed < kLocateRiseMs) {
        const qreal u = 1 - qreal(elapsed) / kLocateRiseMs;
        return 1 - u * u * u;
    }
    const qint64 falling = elapsed - kLocateRiseMs - kLocateHoldMs;
    if (falling <= 0) return 1;
    const qreal u = qreal(falling) / kLocateFallMs;
    return 1 - u * u * (3 - 2 * u);
}

// ---- painting

void ProfilesTableMotion::paintBands(QPainter *painter, const QStyleOptionViewItem &option, int row) const {
    const QRectF cell(option.rect);
    const auto fillLine = [&](qreal top, const QColor &color) {
        const QRectF part = QRectF(cell.left(), top, cell.width(), lineHeight()).intersected(cell);
        if (!part.isEmpty()) painter->fillRect(part, color);
    };
    // Positions are the viewport's; render() into the glide snapshots paints through it as well.
    const bool onViewport = painter->device() == m_view->viewport();
    const bool dark = onViewport ? m_frame.dark : isDark(option.palette);
    if (onViewport) {
        if (m_frame.bandTop > kNoPos / 2) fillLine(m_frame.bandTop, m_frame.band);
    } else if (m_bandId >= 0 && row == bandRow()) {
        if (const qreal opacity = m_bandOpacity.valueAt(frameTime()); opacity > 0) painter->fillRect(option.rect, bandColor(dark, opacity));
    }
    if (!ownsSelection()) return;
    const bool gliding = onViewport && m_frame.selTop > kNoPos / 2;
    const auto it = onViewport ? m_hover.constFind(row) : m_hover.cend();
    if (!gliding && !(option.state & QStyle::State_Selected) && it == m_hover.cend()) return;
    const QPalette::ColorGroup group = !(option.state & QStyle::State_Enabled) ? QPalette::Disabled
                                       : option.state & QStyle::State_Active   ? QPalette::Active
                                                                               : QPalette::Inactive;
    const QColor selection = SoftSelectionFill(option);
    if (gliding) {
        fillLine(m_frame.selTop, selection);
    } else if (option.state & QStyle::State_Selected) {
        painter->fillRect(option.rect, selection);
    }
    if (it != m_hover.cend()) {
        if (const qreal hover = it->valueAt(m_frame.t); hover > 0) {
            painter->fillRect(option.rect, withAlpha(option.palette.color(group, QPalette::Text), (dark ? 0.07 : 0.05) * hover));
        }
    }
}

void ProfilesTableMotion::paintRail(QPainter *painter, const QRect &section) const {
    if (m_bandId < 0) return;
    const qint64 t = frameTime();
    const qreal opacity = m_bandOpacity.valueAt(t);
    const qreal top = opacity > 0 ? bandTop(t) : kNoPos;
    if (top <= kNoPos / 2) return;
    const QRectF rail(section.right() - 4, top + 4, 3, lineHeight() - 8);
    if (!rail.intersects(QRectF(section))) return;
    painter->save();
    painter->setClipRect(section, Qt::IntersectClip);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(withAlpha(themeManager()->tokens.accent, opacity));
    painter->drawRoundedRect(rail, 1.5, 1.5);
    painter->restore();
}

void ProfilesTableMotion::paintLocate(QPainter *painter) const {
    const qreal level = locateLevel(frameTime());
    if (level <= 0) return;
    const QRect row = rowSpanRect(proxyRowOf(m_locateId));
    if (row.isEmpty()) return;
    const ThemeTokens &tokens = themeManager()->tokens;
    // A stylesheet theme's accent can be the grey of its own selection fill.
    const QColor tint = tokens.runningMark.isValid() ? tokens.runningMark : tokens.accent;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(withAlpha(tint, 0.85 * level), 1));
    painter->setBrush(withAlpha(tint, (isDark(m_view->palette()) ? 0.22 : 0.16) * level));
    painter->drawRoundedRect(QRectF(row).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
    painter->restore();
}

void ProfilesTableMotion::paintProgress(QPainter *painter, const QRect &rect) const {
    const qint64 t = frameTime();
    const qreal opacity = m_progressOpacity.valueAt(t);
    const qreal width = rect.width() * std::clamp<qreal>(m_progress.valueAt(t), 0, 1);
    if (opacity <= 0 || width <= 0) return;
    painter->fillRect(QRectF(rect.left(), rect.top(), width, rect.height()), withAlpha(themeManager()->tokens.accent, opacity));
}

void ProfilesTableMotion::paintGlide(QPainter *painter, const QRect &rect) const {
    if (m_glideState != GlideState::Running) {
        if (m_glideBefore.isNull()) painter->fillRect(rect, m_view->viewport()->palette().color(QPalette::Base));
        else painter->drawImage(QPointF(0, 0), m_glideBefore);
        return;
    }
    const qint64 elapsed = now() - m_glideStart;
    qreal moved = 1;
    if (elapsed < kGlideMoveMs) {
        const qreal u = 1 - qreal(elapsed) / kGlideMoveMs;
        moved = 1 - u * u * u;
        painter->fillRect(rect, m_glideBase);
        // Each slot keeps its own stripe, so a row in flight leaves no hole.
        for (const auto &[slot, color] : m_glideSlots) painter->fillRect(slot, color);
    } else {
        // The rows sit in their slots and fade into the sorted table's snapshot.
        painter->drawImage(QPointF(0, 0), m_glideAfter);
        painter->setOpacity(1 - qreal(elapsed - kGlideMoveMs) / (kGlideTotalMs - kGlideMoveMs));
    }
    const qreal dpr = m_glideBefore.devicePixelRatio();
    for (const GlideStrip &strip : m_glideStrips) {
        const QImage &source = strip.fromAfter ? m_glideAfter : m_glideBefore;
        const int sourceTop = std::clamp(qRound(strip.srcY * dpr), 0, source.height());
        const int sourceBottom = std::clamp(qRound((strip.srcY + strip.height) * dpr), 0, source.height());
        if (sourceBottom <= sourceTop) continue;
        const qreal top = strip.fromY + (strip.toY - strip.fromY) * moved + (sourceTop / dpr - strip.srcY);
        const qreal y = std::round(top * dpr) / dpr;
        const qreal height = (sourceBottom - sourceTop) / dpr;
        if (y >= rect.bottom() + 1 || y + height <= rect.top()) continue;
        painter->drawImage(QRectF(0, y, source.width() / dpr, height), source, QRectF(0, sourceTop, source.width(), sourceBottom - sourceTop));
    }
}

QPointF ProfilesTableMotion::spinnerCenter(const QRect &cell, bool refined) {
    const qreal x = refined ? cell.right() - 8 - kSpinnerRadius : cell.left() + 7 + kSpinnerRadius;
    return {x, cell.center().y() + 0.5};
}

void ProfilesTableMotion::paintSpinner(QPainter *painter, const QPointF &center, qreal angle, const QColor &color) {
    const QRectF box(center.x() - kSpinnerRadius, center.y() - kSpinnerRadius, 2 * kSpinnerRadius, 2 * kSpinnerRadius);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(withAlpha(color, color.alphaF() * 0.22), 1.6));
    painter->drawEllipse(box);
    QPen arc(color, 1.6);
    arc.setCapStyle(Qt::RoundCap);
    painter->setPen(arc);
    painter->drawArc(box, qRound(-angle * 16), 110 * 16);
    painter->restore();
}

void ProfilesTableMotion::paintCheck(QPainter *painter, const QRectF &box, qreal progress, const QColor &color) {
    if (progress <= 0.001) return;
    const QPointF a(box.left(), box.top() + box.height() * 0.55);
    const QPointF b(box.left() + box.width() * 0.36, box.bottom());
    const QPointF c(box.right(), box.top());
    const qreal first = QLineF(a, b).length();
    const qreal second = QLineF(b, c).length();
    const qreal drawn = std::min<qreal>(progress, 1) * (first + second);
    QPainterPath path(a);
    path.lineTo(drawn < first ? a + (b - a) * (drawn / first) : b);
    if (drawn > first) path.lineTo(b + (c - b) * ((drawn - first) / second));
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    QPen pen(color, 1.8);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path);
    painter->restore();
}

QColor ProfilesTableMotion::mixed(const QColor &from, const QColor &to, qreal t) {
    if (t <= 0) return from;
    if (t >= 1) return to;
    const QColor a = from.toRgb();
    const QColor b = to.toRgb();
    const float u = float(t);
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * u, a.greenF() + (b.greenF() - a.greenF()) * u,
                            a.blueF() + (b.blueF() - a.blueF()) * u, a.alphaF() + (b.alphaF() - a.alphaF()) * u);
}

QColor ProfilesTableMotion::withAlpha(const QColor &color, qreal alpha) {
    QColor result = color;
    result.setAlphaF(float(std::clamp<qreal>(alpha, 0, 1)));
    return result;
}

bool ProfilesTableMotion::isDark(const QPalette &palette) {
    return palette.color(QPalette::Base).lightnessF() < 0.5;
}

// ---- reorder glide

void ProfilesTableMotion::notePaint(const QRegion &region, qint64 nsecs) {
    qint64 area = 0;
    for (const QRect &rect : region) area += qint64(rect.width()) * rect.height();
    const QSize size = m_view->viewport()->size();
    // A few rows say little about what the whole table costs.
    if (area <= 0 || area * 2 < qint64(size.width()) * size.height()) return;
    m_paintCosts[m_paintCostNext] = qreal(nsecs) / area;
    m_paintCostNext = (m_paintCostNext + 1) % int(m_paintCosts.size());
    m_paintCostCount = std::min(m_paintCostCount + 1, int(m_paintCosts.size()));
}

bool ProfilesTableMotion::glideAffordable() const {
    if (m_paintCostCount == 0) return true;
    // The middle of the last three: one paint slowed by a busy moment, or one of a near-empty table, does not decide.
    auto costs = m_paintCosts;
    std::sort(costs.begin(), costs.begin() + m_paintCostCount);
    const QSize size = m_view->viewport()->size();
    return costs[(m_paintCostCount - 1) / 2] * size.width() * size.height() <= kGlideMaxPaintNs;
}

void ProfilesTableMotion::beforeReorder() {
    m_inReorder = true;
    // A second reset before the glide starts: the table under the first snapshot was never shown.
    if (m_glideState == GlideState::Armed) return;
    cancelGlide();
    if (m_model == nullptr || !canAnimate()) return;
    QWidget *viewport = m_view->viewport();
    const qreal dpr = viewport->devicePixelRatioF();
    const QSize device(qCeil(viewport->width() * dpr), qCeil(viewport->height() * dpr));
    if (device.isEmpty() || qint64(device.width()) * device.height() > kGlideMaxPixels || !glideAffordable()) return;
    int first = 0, last = -1;
    if (!visibleRows(&first, &last)) return;

    m_glideRows.clear();
    m_glideMarkedY.clear();
    const QItemSelectionModel *selection = m_view->selectionModel();
    for (int row = first; row <= last; ++row) {
        const int id = idAtRow(row);
        const int y = m_view->rowViewportPosition(row);
        m_glideRows.append({id, y});
        const bool pinned = m_model->isPinnedRow(m_proxy ? m_proxy->toSourceRow(row) : row);
        if (pinned || id == m_runningId || id == m_bandId || (selection && selection->isRowSelected(row))) m_glideMarkedY.append(y);
    }
    m_glideOldIds = m_model->profileIds();
    m_glideOldFirst = m_proxy ? m_proxy->toSourceRow(first) : first;
    m_glideBefore = QImage(device, QImage::Format_RGB32);
    m_glideBefore.setDevicePixelRatio(dpr);
    viewport->render(&m_glideBefore, QPoint(), QRegion(), QWidget::DrawWindowBackground);

    if (!m_glideOverlay) m_glideOverlay = new ProfilesTableGlideOverlay(this, m_view);
    m_glideOverlay->setGeometry(viewport->geometry());
    m_glideOverlay->show();
    m_glideOverlay->raise();
    m_glideState = GlideState::Armed;
}

void ProfilesTableMotion::afterReorder() {
    m_inReorder = false;
    m_bandRowValid = false;
    if (m_glideState != GlideState::Armed) return;
    const quint64 serial = ++m_glideSerial;
    // Next turn: the reset is followed by the selection restore and its scroll.
    QTimer::singleShot(0, this, [this, serial] {
        if (serial == m_glideSerial && m_glideState == GlideState::Armed) startGlide();
    });
}

void ProfilesTableMotion::startGlide() {
    QWidget *viewport = m_view->viewport();
    const qreal dpr = m_glideBefore.devicePixelRatio();
    // Asked again: the snapshot just taken was itself a timed paint.
    if (!canAnimate() || !m_glideOverlay || !glideAffordable() || QSize(qCeil(viewport->width() * dpr), qCeil(viewport->height() * dpr)) != m_glideBefore.size()) {
        cancelGlide();
        return;
    }
    const int height = viewport->height();
    const int rowHeight = lineHeight();
    m_glideStrips.clear();
    QSet<int> placed;
    QList<GlideStrip> leavingUp, leavingDown;
    bool moved = false;
    for (const auto &[id, fromY] : std::as_const(m_glideRows)) {
        const int row = proxyRowOf(id);
        if (row < 0) continue;
        placed.insert(id);
        const int toY = m_view->rowViewportPosition(row);
        moved |= toY != fromY;
        // A row cut by the edge before but whole after travels as it will look.
        const bool wholeBefore = fromY >= 0 && fromY + rowHeight <= height;
        const bool wholeAfter = toY >= 0 && toY + rowHeight <= height;
        const bool fromAfter = !wholeBefore && wholeAfter;
        const GlideStrip strip{fromY, toY, fromAfter ? toY : fromY, rowHeight, fromAfter};
        if (toY + rowHeight <= 0) leavingUp.append(strip);
        else if (toY >= height) leavingDown.append(strip);
        else m_glideStrips.append(strip);
    }
    // Rows leaving or entering the screen queue at its edge, so a far move takes no longer than a near one. Each queue
    // keeps the order the rows show in, so a group slides as one block and no two paths cross.
    std::sort(leavingUp.begin(), leavingUp.end(), [](const GlideStrip &a, const GlideStrip &b) { return a.fromY > b.fromY; });
    for (qsizetype i = 0; i < leavingUp.size(); ++i) {
        leavingUp[i].toY = -int(i + 1) * rowHeight;
        m_glideStrips.append(leavingUp[i]);
    }
    std::sort(leavingDown.begin(), leavingDown.end(), [](const GlideStrip &a, const GlideStrip &b) { return a.fromY < b.fromY; });
    for (qsizetype i = 0; i < leavingDown.size(); ++i) {
        leavingDown[i].toY = height + int(i) * rowHeight;
        m_glideStrips.append(leavingDown[i]);
    }

    int first = 0, last = -1;
    const bool anyRows = visibleRows(&first, &last);
    if (anyRows) {
        // Rows run top to bottom, so each queue is already in on-screen order.
        QList<GlideStrip> enteringDown, enteringUp;
        for (int row = first; row <= last; ++row) {
            const int id = idAtRow(row);
            if (id < 0 || placed.contains(id)) continue;
            const int toY = m_view->rowViewportPosition(row);
            const qsizetype old = m_glideOldIds.indexOf(id);
            const GlideStrip strip{0, toY, toY, rowHeight, true};
            // From above the old screen, or from below it (also a row that was filtered out).
            if (old >= 0 && old < m_glideOldFirst) enteringDown.append(strip);
            else enteringUp.append(strip);
            moved = true;
        }
        for (qsizetype i = 0; i < enteringDown.size(); ++i) {
            enteringDown[i].fromY = -int(enteringDown.size() - i) * rowHeight;
            m_glideStrips.append(enteringDown[i]);
        }
        for (qsizetype i = 0; i < enteringUp.size(); ++i) {
            enteringUp[i].fromY = height + int(i) * rowHeight;
            m_glideStrips.append(enteringUp[i]);
        }
    }
    m_glideRows.clear();
    m_glideOldIds.clear();
    if (!moved) {
        cancelGlide();
        return;
    }

    m_glideAfter = QImage(m_glideBefore.size(), m_glideBefore.format());
    m_glideAfter.setDevicePixelRatio(m_glideBefore.devicePixelRatio());
    viewport->render(&m_glideAfter, QPoint(), QRegion(), QWidget::DrawWindowBackground);

    m_glideBase = viewport->palette().color(QPalette::Base);
    // A slot shows the stripe the old table had there; under a selected, running or pinned row, a same-parity
    // neighbour's, or that colour would stay behind as the row flies off.
    const auto slotColor = [&](int top) {
        for (const int step : {0, 2, -2, 4, -4}) {
            const int y = top + step * rowHeight;
            const QPoint pixel(qRound(3 * dpr), qRound((y + 3) * dpr));
            if (!m_glideMarkedY.contains(y) && m_glideBefore.rect().contains(pixel)) return m_glideBefore.pixelColor(pixel);
        }
        return m_glideBase;
    };
    m_glideSlots.clear();
    for (int row = first; anyRows && row <= last; ++row) {
        const int top = m_view->rowViewportPosition(row);
        m_glideSlots.append({QRect(0, top, viewport->width(), rowHeight), slotColor(top)});
    }
    m_glideMarkedY.clear();
    // The rows that travel farthest are drawn last, on top.
    std::stable_sort(m_glideStrips.begin(), m_glideStrips.end(), [](const GlideStrip &a, const GlideStrip &b) {
        return std::abs(a.toY - a.fromY) < std::abs(b.toY - b.fromY);
    });
    m_glideState = GlideState::Running;
    m_glideStart = now();
    m_glideOverlay->setGeometry(viewport->geometry());
    m_glideOverlay->raise();
    m_glideOverlay->update();
    ensureClock();
}

void ProfilesTableMotion::cancelGlide() {
    if (m_glideState == GlideState::Idle) return;
    m_glideState = GlideState::Idle;
    ++m_glideSerial;
    if (m_glideOverlay) m_glideOverlay->hide();
    m_glideBefore = QImage();
    m_glideAfter = QImage();
    m_glideRows.clear();
    m_glideMarkedY.clear();
    m_glideOldIds.clear();
    m_glideStrips.clear();
    m_glideSlots.clear();
}
