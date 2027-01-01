#include "include/ui/utils/ProfilesTableMotion.h"

#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/MotionPrefs.h"
#include "include/ui/utils/ProfilesFilterProxyModel.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ProfilesTableView.h"

#include <QCursor>
#include <QEvent>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QScrollBar>
#include <QThread>
#include <QtMath>

#include <algorithm>
#include <climits>
#include <cmath>
#include <utility>

namespace {
    constexpr int kFastFrameMs = 16;
    constexpr int kSlowFrameMs = 40;
    constexpr int kLookFadeMs = 260;
    constexpr int kSpinnerTurnMs = 900;
    constexpr int kHoverInMs = 80;
    constexpr int kHoverOutMs = 130;
    constexpr int kSelectMs = 90;
    constexpr int kSelectRestoreMs = 60;
    constexpr int kLightGlideMs = 260;
    constexpr int kLightFadeMs = 200;
    constexpr int kLightBusyMs = 240;
    constexpr int kFlashMs = 700;
    constexpr int kLocateRiseMs = 120;
    constexpr int kLocateHoldMs = 280;
    constexpr int kLocateFallMs = 700;
    constexpr int kLocateMs = kLocateRiseMs + kLocateHoldMs + kLocateFallMs;
    constexpr int kGlideMoveMs = 340;
    constexpr int kGlideTotalMs = 430;
    // Per snapshot, in device pixels; the glide holds two for its 430 ms.
    constexpr qint64 kGlideMaxPixels = 6'000'000;
    // The glide paints the table twice more, so it is skipped where one paint already overruns a 60 Hz frame.
    constexpr qreal kGlideMaxPaintNs = 16'000'000;

    // How far `widget` stands from a whole pixel of the screen, which happens on fractional scales.
    QPointF pixelPhase(const QWidget *widget) {
        const QPointF at = QPointF(widget->mapTo(widget->window(), QPoint())) * widget->devicePixelRatioF();
        return at - at.toPoint();
    }

    // What `widget` shows, rounded to the same pixels as on the screen.
    QImage pictureOf(QWidget *widget) {
        const qreal dpr = widget->devicePixelRatioF();
        QImage picture(qCeil(widget->width() * dpr), qCeil(widget->height() * dpr), QImage::Format_RGB32);
        picture.setDevicePixelRatio(dpr);
        QPainter painter(&picture);
        painter.translate(pixelPhase(widget) / dpr);
        widget->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
        return picture;
    }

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
}

qreal ProfilesTableMotion::Anim::valueAt(qint64 now) const {
    if (duration <= 0) return to;
    if (now <= start) return from;
    if (now >= start + duration) return to;
    qreal t = qreal(now - start) / duration;
    switch (curve) {
    case Curve::Linear: break;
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
    return start < now && start + duration > since;
}

ProfilesTableMotion::ProfilesTableMotion(ProfilesTableView *view)
    : QObject(view), m_view(view) {
    m_clock.start();
    connect(&m_timer, &QTimer::timeout, this, &ProfilesTableMotion::tick);
    view->viewport()->installEventFilter(this);
    connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this, &ProfilesTableMotion::viewMoved);
    connect(view->horizontalScrollBar(), &QScrollBar::valueChanged, this, &ProfilesTableMotion::viewMoved);
    connect(themeManager(), &ThemeManager::themeChanged, this, &ProfilesTableMotion::snap);
}

ProfilesTableMotion::~ProfilesTableMotion() {
    delete m_glideOverlay.data();
}

ProfilesTableMotion::Anim ProfilesTableMotion::anim(qreal from, qreal to, int duration, Curve curve) const {
    if (from == to || duration <= 0) return held(to);
    return Anim{now(), duration, from, to, curve};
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
    connect(m_view->horizontalHeader(), &QHeaderView::sectionResized, this, &ProfilesTableMotion::viewMoved, Qt::UniqueConnection);
    connect(m_view->horizontalHeader(), &QHeaderView::sectionMoved, this, &ProfilesTableMotion::viewMoved, Qt::UniqueConnection);
    m_view->verticalHeader()->viewport()->installEventFilter(this);
    watchWindow();
    rowsChanged();
}

void ProfilesTableMotion::snap() {
    const bool enabled = MotionPrefs::enabled();
    cancelGlide();
    m_looks.clear();
    m_flashes.clear();
    m_hoverFades.clear();
    m_selectFades.clear();
    m_hoverRow = -1;
    moveLight(false);
    m_locateId = -1;
    m_spinners = enabled && !m_pending.isEmpty();
    m_connectingShown = enabled && m_connectingId >= 0;
    repaintAll();
    ensureClock();
}

void ProfilesTableMotion::watchWindow() {
    QWidget *window = m_view->window();
    if (window == m_watchedWindow) return;
    if (m_watchedWindow) m_watchedWindow->removeEventFilter(this);
    m_watchedWindow = window;
    if (window != nullptr && window != m_view) window->installEventFilter(this);
}

// ---- clock

void ProfilesTableMotion::ensureClock() {
    int interval = 0;
    if (canRun()) {
        const qint64 t = now();
        const auto running = [t](const Anim &a) { return a.runningAt(t); };
        const bool fast = m_glideState == GlideState::Running || m_locateId >= 0 || !m_hoverFades.isEmpty() || !m_selectFades.isEmpty()
                          || running(m_lightGlide) || running(m_lightAlpha) || running(m_lightBusy)
                          || std::any_of(m_looks.cbegin(), m_looks.cend(), running);
        const bool slow = m_spinners || m_connectingShown || !m_flashes.isEmpty();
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
    const auto addRow = [&](int row, bool toCells, bool toHeader, int beside = 0) {
        if (row < 0) return;
        const int top = m_view->rowViewportPosition(row) - beside;
        const int height = m_view->rowHeight(row) + 2 * beside;
        if (toCells) cells += QRect(0, top, viewportWidth, height);
        if (toHeader) header += QRect(0, top, headerWidth, height);
    };

    for (auto it = m_looks.begin(); it != m_looks.end();) {
        if (it->changedBetween(since, t)) addRow(proxyRowOf(it.key()), true, true, ThronePaint::kFillReach);
        if (!it->runningAt(t) && it->to == (it.key() == m_runningId ? 1 : 0)) {
            it = m_looks.erase(it);
        } else {
            ++it;
        }
    }

    for (auto *fades : {&m_hoverFades, &m_selectFades}) {
        for (auto it = fades->begin(); it != fades->end();) {
            addRow(it.key(), true, true, fades == &m_selectFades ? ThronePaint::kFillReach : 0);
            if (it->runningAt(t)) ++it;
            else it = fades->erase(it);
        }
    }

    if (m_lightGlide.changedBetween(since, t) || m_lightAlpha.changedBetween(since, t) || m_lightBusy.changedBetween(since, t)) {
        const auto [first, last] = std::minmax({lightRow(since), lightRow(t)});
        const int rows = m_view->model()->rowCount();
        for (int row = qFloor(first); row <= std::min(qCeil(last), rows - 1); ++row) addRow(row, false, true);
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
        if (m_connectingShown) addRow(proxyRowOf(m_connectingId), false, true);
    }

    if (m_locateId >= 0) {
        // The row may have scrolled or moved since the last frame: clear where it was drawn, draw where it is.
        repaintLocate();
        m_locatePainted = rowSpanRect(proxyRowOf(m_locateId));
        repaintLocate();
        if (t - m_locateStart >= kLocateMs) {
            m_locateId = -1;
            m_locatePainted = {};
        }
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

QRect ProfilesTableMotion::cellRect(int row, int column) const {
    return {m_view->columnViewportPosition(column), m_view->rowViewportPosition(row), m_view->columnWidth(column), lineHeight()};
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

// A row with its number, in the coordinates of one of its two parts.
QRectF ProfilesTableMotion::lookSpan(int top, bool numbers) const {
    const int numbersWidth = m_view->verticalHeader()->width(), cellsWidth = m_view->viewport()->width();
    const bool leftPart = numbers != m_view->isRightToLeft();
    return QRectF(leftPart ? 0 : numbers ? -cellsWidth : -numbersWidth, top, numbersWidth + cellsWidth, lineHeight());
}

Qt::Edges ProfilesTableMotion::openSide() const {
    if (!m_view->verticalScrollBar()->isVisible()) return {};
    return m_view->isRightToLeft() ? Qt::LeftEdge : Qt::RightEdge;
}

QRect ProfilesTableMotion::spinnerRect(int row) const {
    const QPointF center = spinnerCenter(cellRect(row, m_testColumn));
    constexpr int reach = kSpinnerRadius + 3;
    return {qFloor(center.x()) - reach, qFloor(center.y()) - reach, 2 * reach + 2, 2 * reach + 2};
}

void ProfilesTableMotion::dirtyRow(int row, bool cells, bool header, int beside) {
    if (row < 0) return;
    const int top = m_view->rowViewportPosition(row) - beside;
    const int height = m_view->rowHeight(row) + 2 * beside;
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
    QSet<int> touched{oldRunning, runningId, oldConnecting, connectingId};
    for (auto it = m_looks.cbegin(); it != m_looks.cend(); ++it) touched.insert(it.key());
    touched.remove(-1);
    for (const int id : std::as_const(touched)) updateLook(id, oldRunning, animate);
    moveLight(animate);
    ensureClock();
}

qreal ProfilesTableMotion::lookTarget(int profileId) const {
    // Switching away dims the old row at once; the new one takes the look only once it runs.
    return profileId == m_runningId && (m_connectingId < 0 || m_connectingId == profileId) ? 1 : 0;
}

void ProfilesTableMotion::updateLook(int profileId, int oldRunning, bool animate) {
    const qint64 t = now();
    const qreal target = lookTarget(profileId);
    const qreal model = profileId == m_runningId ? 1 : 0;
    const auto it = m_looks.find(profileId);
    const bool had = it != m_looks.end();
    // Without an entry the row showed what the model did before this change.
    const qreal shown = had ? it->valueAt(t) : (profileId == oldRunning ? 1 : 0);
    if (!animate) {
        if (had) m_looks.erase(it);
        if (shown != model) dirtyProfile(profileId, true, true, ThronePaint::kFillReach);
        return;
    }
    if (had && it->to == target) {
        if (target == model && !it->runningAt(t)) m_looks.erase(it);
        return;
    }
    if (!had && shown == target && target == model) return;

    const Anim next = anim(shown, target, kLookFadeMs, Curve::InOutCubic);
    if (next.to == model && !next.runningAt(t)) {
        if (had) m_looks.erase(it);
    } else {
        m_looks.insert(profileId, next);
    }
    dirtyProfile(profileId, true, true, ThronePaint::kFillReach);
}

qreal ProfilesTableMotion::runningLook(int profileId, bool modelRunning) const {
    if (const auto it = m_looks.constFind(profileId); it != m_looks.cend()) return it->valueAt(frameTime());
    return modelRunning ? 1 : 0;
}

qreal ProfilesTableMotion::fadingLook(int profileId) const {
    if (m_looks.isEmpty()) return -1;
    const auto it = m_looks.constFind(profileId);
    return it != m_looks.cend() ? it->valueAt(frameTime()) : -1;
}

// ---- rows and the light

void ProfilesTableMotion::hoverRow(int row) {
    if (row == m_hoverRow) return;
    fadeRow(m_hoverFades, m_hoverRow, false, kHoverOutMs);
    fadeRow(m_hoverFades, row, true, kHoverInMs);
    m_hoverRow = row;
    ensureClock();
}

void ProfilesTableMotion::selectionMoved(const QItemSelection &selected, const QItemSelection &deselected) {
    int first = 0, last = -1;
    if (themeManager()->look() == nullptr || !visibleRows(&first, &last)) return;
    // Restoring the selection after a reset is not a change to show.
    const int duration = now() - m_rowsChangedAt < kSelectRestoreMs ? 0 : kSelectMs;
    const auto fade = [&](const QItemSelection &ranges, bool on) {
        for (const QItemSelectionRange &range : ranges) {
            // The rows right outside the screen have a say in the first and the last one on it.
            for (int row = std::max(first - 1, range.top()); row <= std::min(last + 1, range.bottom()); ++row) fadeRow(m_selectFades, row, on, duration);
        }
    };
    fade(selected, true);
    fade(deselected, false);
    ensureClock();
}

// By row, not by profile: a row that comes to show another profile keeps its place under the pointer.
void ProfilesTableMotion::fadeRow(QHash<int, Anim> &fades, int row, bool on, int duration) {
    if (row < 0) return;
    const Anim fade = anim(rowLevel(fades, row, !on), on ? 1 : 0, canAnimate() ? duration : 0, Curve::Linear);
    if (fade.runningAt(now())) fades.insert(row, fade);
    else fades.remove(row);
    dirtyRow(row, true, true, &fades == &m_selectFades ? ThronePaint::kFillReach : 0);
}

qreal ProfilesTableMotion::rowLevel(const QHash<int, Anim> &fades, int row, bool on) const {
    const auto it = fades.constFind(row);
    return it != fades.cend() ? it->valueAt(frameTime()) : on ? 1 : 0;
}

bool ProfilesTableMotion::isSelected(int row) const {
    return row >= 0 && m_view->selectionModel() != nullptr && m_view->selectionModel()->isRowSelected(row);
}

void ProfilesTableMotion::moveLight(bool animate) {
    const int id = m_connectingId >= 0 ? m_connectingId : m_runningId;
    const qint64 t = now();
    animate = animate && themeManager()->look() != nullptr;
    const int fadeMs = animate ? kLightFadeMs : 0;
    qreal alpha = m_lightAlpha.valueAt(t);
    if (id < 0) {
        // It fades out as it is: an arc that closed now would look like a start that worked.
        m_lightBusy = held(m_lightBusy.valueAt(t));
        m_lightAlpha = anim(alpha, 0, fadeMs, Curve::Linear);
        return;
    }
    if (id != m_lightId) {
        m_lightFrom = alpha > 0 ? lightRow(t) : -1;
        m_lightId = id;
        const bool glides = animate && m_lightFrom >= 0 && proxyRowOf(id) >= 0;
        m_lightGlide = glides ? anim(0, 1, kLightGlideMs, Curve::InOutCubic) : held(1);
        if (!glides) alpha = 0;
    } else if (!animate) {
        m_lightGlide = held(1);
    }
    const qreal busy = m_connectingId >= 0 ? 1 : 0;
    m_lightBusy = anim(alpha > 0 ? m_lightBusy.valueAt(t) : busy, busy, animate ? kLightBusyMs : 0, Curve::InOutCubic);
    m_lightAlpha = anim(alpha, 1, fadeMs, Curve::Linear);
}

// Between two rows on its way; -1 while its profile is not in the table.
qreal ProfilesTableMotion::lightRow(qint64 t) const {
    const int row = proxyRowOf(m_lightId);
    return row < 0 ? -1 : m_lightFrom + (row - m_lightFrom) * m_lightGlide.valueAt(t);
}

// ---- view

void ProfilesTableMotion::viewMoved() {
    if (m_glideState == GlideState::Running) cancelGlide();
    if (m_hoverRow >= 0) hoverRow(m_view->rowAt(m_view->viewport()->mapFromGlobal(QCursor::pos()).y()));
}

void ProfilesTableMotion::rowsChanged() {
    if (!m_inReorder) cancelGlide();
    m_rowsChangedAt = now();
    m_hoverFades.clear();
    m_selectFades.clear();
    m_lightGlide = held(1);
}

bool ProfilesTableMotion::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_watchedWindow) {
        if (event->type() == QEvent::WindowStateChange) {
            if (canRun()) ensureClock();
            else snap();
        }
        return false;
    }
    if (themeManager()->look() != nullptr) {
        if (event->type() == QEvent::MouseMove) hoverRow(m_view->rowAt(static_cast<QMouseEvent *>(event)->position().toPoint().y()));
        else if (event->type() == QEvent::Leave) hoverRow(-1);
    }
    if (watched != m_view->viewport()) return false;
    switch (event->type()) {
    case QEvent::Resize:
    case QEvent::Move:
        cancelGlide();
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
    QWidget *viewport = m_view->viewport();
    const auto repaintColumn = [&](int col) {
        if (col >= 0) viewport->update(QRect(m_view->columnViewportPosition(col), 0, m_view->columnWidth(col), viewport->height()));
    };
    if (m_spinners) repaintColumn(m_testColumn);
    if (!m_flashes.isEmpty()) repaintColumn(m_flashColumn);
    m_flashes.clear();
    m_testColumn = column;
    m_pending = QSet<int>(profileIds.cbegin(), profileIds.cend());
    m_spinners = !m_pending.isEmpty() && MotionPrefs::enabled();
    if (m_spinners) repaintColumn(column);
    ensureClock();
}

void ProfilesTableMotion::testsApplied(const QList<int> &profileIds) {
    if (m_pending.isEmpty()) return;
    const qint64 t = now();
    const bool animate = canAnimate();
    bool applied = false;
    for (const int id : profileIds) {
        if (!m_pending.remove(id)) continue;
        applied = true;
        if (animate) m_flashes.insert(id, t);
    }
    if (!applied) return;
    m_flashColumn = m_testColumn;
    if (m_pending.isEmpty()) m_spinners = false;
    ensureClock();
}

void ProfilesTableMotion::endTests() {
    if (m_spinners && m_testColumn >= 0) {
        QWidget *viewport = m_view->viewport();
        viewport->update(QRect(m_view->columnViewportPosition(m_testColumn), 0, m_view->columnWidth(m_testColumn), viewport->height()));
    }
    m_pending.clear();
    m_spinners = false;
    ensureClock();
}

ProfilesTableMotion::CellState ProfilesTableMotion::cellState(int profileId, int column) const {
    CellState state;
    state.look = fadingLook(profileId);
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
    const int turn = themeManager()->look() != nullptr ? 1100 : kSpinnerTurnMs;
    return qreal(now() % turn) * 360 / turn;
}

// ---- locate

void ProfilesTableMotion::locate(int profileId) {
    repaintLocate();
    m_locateId = -1;
    m_locatePainted = {};
    const int row = proxyRowOf(profileId);
    if (row < 0 || !canAnimate()) return;
    m_locateId = profileId;
    m_locateStart = now();
    m_locatePainted = rowSpanRect(row);
    repaintLocate();
    ensureClock();
}

void ProfilesTableMotion::repaintLocate() {
    m_view->viewport()->update(m_locatePainted);
    // A row pulses with its number.
    QHeaderView *numbers = m_view->verticalHeader();
    if (themeManager()->look() != nullptr) numbers->viewport()->update(0, m_locatePainted.top(), numbers->width(), m_locatePainted.height());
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

void ProfilesTableMotion::paintLocate(QPainter *painter) const {
    const qreal level = locateLevel(frameTime());
    if (level <= 0 || themeManager()->look() != nullptr) return;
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

ThroneLook::Row ProfilesTableMotion::lookRow(int row) const {
    const ThroneLook *look = themeManager()->look();
    ThroneLook::Row shown;
    if (look == nullptr || row < 0 || row >= m_view->model()->rowCount()) return shown;
    const int id = idAtRow(row);
    shown.exists = true;
    shown.running = runningLook(id, id >= 0 && id == m_runningId);
    shown.selected = selectedLevel(row);
    shown.hover = rowLevel(m_hoverFades, row, row == m_hoverRow);
    shown.line = ProfilesTableModel::endsPinnedBlock(m_view->model()->index(row, 0)) ? look->pinLine : look->rowLine;
    return shown;
}

QColor ProfilesTableMotion::rowFill(int row) const {
    const ThroneLook *look = themeManager()->look();
    return look != nullptr ? look->rowFill(lookRow(row)) : QColor();
}

void ProfilesTableMotion::paintRow(QPainter *painter, int row, bool numbers) const {
    const ThroneLook *look = themeManager()->look();
    if (look == nullptr) return;
    const QRectF span = lookSpan(m_view->rowViewportPosition(row), numbers);
    ThronePaint::gridRow(painter, *look, span, {lookRow(row - 1), lookRow(row), lookRow(row + 1)}, openSide());
    const QRectF face = ThronePaint::fillFace(painter, span, openSide());
    if (!isSelected(row) && m_view->hasFocus() && m_view->currentIndex().row() == row)
        ThronePaint::strokeRounded(painter, face, ThronePaint::kFillRadius, withAlpha(look->accent, 0.8), 1);
    if (const qreal found = m_locateId >= 0 && idAtRow(row) == m_locateId ? locateLevel(frameTime()) : 0; found > 0) {
        ThronePaint::fillRounded(painter, face, ThronePaint::kFillRadius, withAlpha(look->accent, (look->dark ? 0.22 : 0.16) * found));
        ThronePaint::strokeRounded(painter, face, ThronePaint::kFillRadius, withAlpha(look->accent, 0.85 * found), 1);
    }
}

qreal ProfilesTableMotion::numberOpacity(int row) const {
    const qint64 t = frameTime();
    const qreal light = m_lightAlpha.valueAt(t);
    const qreal at = light > 0 ? lightRow(t) : -1;
    return at < 0 ? 1 : 1 - light * std::clamp<qreal>(1.25 - std::abs(row - at) * 1.25, 0, 1);
}

void ProfilesTableMotion::paintLight(QPainter *painter, qreal centerX) const {
    const ThroneLook *look = themeManager()->look();
    const qint64 t = frameTime();
    const qreal alpha = m_lightAlpha.valueAt(t);
    const qreal at = alpha > 0 ? lightRow(t) : -1;
    if (look == nullptr || at < 0) return;
    constexpr qreal light = 4, arc = 5.5, arcWidth = 1.8, arcSpan = 0.3;
    const int row = qFloor(at);
    const QPointF center(centerX, m_view->rowViewportPosition(row) + (at - row) * m_view->rowHeight(row) + lineHeight() / 2.0);
    const qreal busy = m_lightBusy.valueAt(t);
    const QColor color = mixed(look->runningLight(), look->modeInk(ThroneLook::Mode::Working), busy);
    painter->save();
    painter->setOpacity(alpha);
    if (busy <= 0) {
        ThronePaint::fillRounded(painter, QRectF(center.x() - light, center.y() - light, 2 * light, 2 * light), light, color);
    } else {
        // The arc closes and draws together into the light, and the other way round.
        const qreal outer = light + (arc - light) * busy;
        ThronePaint::ring(painter, center, arc, arcWidth, withAlpha(color, 0.24 * busy));
        ThronePaint::ring(painter, center, outer, outer - (arc - arcWidth) * busy, color, MotionPrefs::enabled() ? spinnerAngle() : 0,
                          1 - (1 - arcSpan) * busy);
    }
    painter->restore();
}

void ProfilesTableMotion::paintGlide(QPainter *painter, const QRect &rect) const {
    if (m_glideState != GlideState::Running) {
        if (m_glideBefore.isNull()) painter->fillRect(rect, m_view->viewport()->palette().color(QPalette::Base));
        else painter->drawImage(QPointF(0, 0), m_glideBefore);
        return;
    }
    const ThroneLook *look = themeManager()->look();
    // The lines stay, and what lies between them travels. Only fills pass over them.
    QPainterPath faces;
    if (look != nullptr) {
        for (const auto &slot : m_glideSlots) faces.addRect(ThronePaint::rowFace(painter, lookSpan(slot.first.top(), false)));
    }
    const qint64 elapsed = now() - m_glideStart;
    qreal moved = 1;
    if (elapsed < kGlideMoveMs) {
        const qreal u = 1 - qreal(elapsed) / kGlideMoveMs;
        moved = 1 - u * u * u;
        if (look != nullptr) {
            painter->fillRect(rect, look->sheet);
            for (const auto &slot : m_glideSlots) {
                const int top = slot.first.top();
                ThronePaint::lineBelow(painter, lookSpan(top, false), look->wash(lookRow(m_view->rowAt(top)).line), openSide());
            }
        } else {
            painter->fillRect(rect, m_glideBase);
            // Each slot keeps its own stripe, so a row in flight leaves no hole.
            for (const auto &[slot, color] : m_glideSlots) painter->fillRect(slot, color);
        }
    } else {
        // The rows sit in their slots and fade into the sorted table's snapshot.
        painter->drawImage(QPointF(0, 0), m_glideAfter);
        painter->setOpacity(1 - qreal(elapsed - kGlideMoveMs) / (kGlideTotalMs - kGlideMoveMs));
    }
    if (look != nullptr) painter->setClipPath(faces);
    const qreal dpr = m_glideBefore.devicePixelRatio(), phase = pixelPhase(m_view->viewport()).y();
    const auto pixelRow = [&](qreal y) { return ThronePaint::wholePixel(y * dpr + phase); };
    const int line = look != nullptr ? ThronePaint::rowLine(dpr) : 0;
    for (const GlideStrip &strip : m_glideStrips) {
        const QImage &source = strip.fromAfter ? m_glideAfter : m_glideBefore;
        const int rowTop = pixelRow(strip.srcY);
        const int sourceTop = std::clamp(rowTop - (strip.filled ? line : 0), 0, source.height());
        const int sourceBottom = std::clamp(pixelRow(strip.srcY + strip.height) - (strip.filled ? 0 : line), 0, source.height());
        if (sourceBottom <= sourceTop) continue;
        const qreal top = strip.fromY + (strip.toY - strip.fromY) * moved;
        const qreal y = (pixelRow(top) + sourceTop - rowTop) / dpr;
        const qreal height = (sourceBottom - sourceTop) / dpr;
        if (y >= rect.bottom() + 1 || y + height <= rect.top()) continue;
        if (look != nullptr) painter->setClipping(!strip.filled);
        painter->drawImage(QRectF(0, y, source.width() / dpr, height), source, QRectF(0, sourceTop, source.width(), sourceBottom - sourceTop));
    }
}

QPointF ProfilesTableMotion::spinnerCenter(const QRect &cell) {
    return QPointF(cell.left() + 7 + kSpinnerRadius, cell.center().y() + 0.5);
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
        if (pinned || id == m_runningId || (selection && selection->isRowSelected(row))) m_glideMarkedY.append(y);
    }
    m_glideOldIds = m_model->profileIds();
    m_glideOldFirst = m_proxy ? m_proxy->toSourceRow(first) : first;
    m_glideBefore = pictureOf(viewport);

    if (!m_glideOverlay) m_glideOverlay = new ProfilesTableGlideOverlay(this, m_view);
    m_glideOverlay->setGeometry(viewport->geometry());
    m_glideOverlay->show();
    m_glideOverlay->raise();
    m_glideState = GlideState::Armed;
}

void ProfilesTableMotion::afterReorder() {
    m_inReorder = false;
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
    const auto filled = [this](int row) {
        const ThroneLook::Row shown = lookRow(row);
        return shown.running > 0 || shown.selected > 0;
    };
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
        const GlideStrip strip{fromY, toY, fromAfter ? toY : fromY, rowHeight, fromAfter, filled(row)};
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
            const GlideStrip strip{0, toY, toY, rowHeight, true, filled(row)};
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

    m_glideAfter = pictureOf(viewport);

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
    // The rows that travel farthest are drawn last, on top, and filled ones after all others.
    std::stable_sort(m_glideStrips.begin(), m_glideStrips.end(), [](const GlideStrip &a, const GlideStrip &b) {
        return std::pair(a.filled, std::abs(a.toY - a.fromY)) < std::pair(b.filled, std::abs(b.toY - b.fromY));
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
