#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QRect>
#include <QSet>
#include <QTimer>

#include "include/ui/setting/ThroneLook.hpp"

#include <array>

class QItemSelection;
class QPainter;
class QPalette;
class QPointF;
class QRegion;
class QWidget;
class ProfilesTableView;
class ProfilesTableModel;
class ProfilesFilterProxyModel;

// Animates the profile table's state changes: a start, the running row, URL and exit IP tests, reorders.
// At rest no timer runs, and the paint hooks cost a flag check. While MotionPrefs::enabled() is false, or the window
// is hidden or minimized, every change lands at once.
class ProfilesTableMotion : public QObject {
    Q_OBJECT
public:
    explicit ProfilesTableMotion(ProfilesTableView *view);
    ~ProfilesTableMotion() override;

    // From ConnectionManager::startDispatching: the profile a start was dispatched for.
    void startDispatched(int profileId);

    // Whenever the connection state may have changed; repeated values do nothing.
    // runningId: Engine::Lifecycle::ResumeTargetId(), the row the model marks. connecting: a start is in flight.
    void sync(int runningId, bool connecting);

    // column: ProfilesTableModel::ColLatency or ColExitIP, where the waiting cells show a spinner.
    void beginTests(int column, const QList<int> &profileIds);
    // After these profiles' results were applied; ids no longer waiting are ignored.
    void testsApplied(const QList<int> &profileIds);
    void endTests();

    // A short accent pulse over the row, painted over its content so it shows through any selection.
    void locate(int profileId);
    bool locating() const { return m_locateId >= 0; }
    void paintLocate(QPainter *painter) const;

    // The Throne theme's rows, whose fills fade as they are hovered, selected and run, and a light that takes the running
    // row's number and glides from row to row. `numbers`: the row's part in the number column.
    void selectionMoved(const QItemSelection &selected, const QItemSelection &deselected);
    void paintRow(QPainter *painter, int row, bool numbers) const;
    QColor rowFill(int row) const;
    void paintLight(QPainter *painter, qreal centerX) const;
    qreal numberOpacity(int row) const;

    void setModels(ProfilesTableModel *model, ProfilesFilterProxyModel *proxy);
    // Lands every transition and rereads the Animations setting.
    void snap();
    // From the view's paintEvent: how long the table took to paint region.
    void notePaint(const QRegion &region, qint64 nsecs);

    // False while nothing animates: the delegate and the header then paint exactly as before.
    bool paintsCells() const { return !m_looks.isEmpty() || m_spinners || !m_flashes.isEmpty(); }
    bool looksFading() const { return !m_looks.isEmpty(); }
    bool paintsHeader() const { return !m_looks.isEmpty() || m_connectingShown; }

    struct CellState {
        qreal look = -1;   // running look while it differs from the model's, else -1
        qreal flash = -1;  // result reveal 0..1, else -1
        bool pending = false;
    };
    CellState cellState(int profileId, int column) const;
    // The running look while it differs from the model's, else -1.
    qreal fadingLook(int profileId) const;
    // 0..1; modelRunning: what the model shows for the profile.
    qreal runningLook(int profileId, bool modelRunning) const;
    bool isConnecting(int profileId) const { return m_connectingShown && profileId >= 0 && profileId == m_connectingId; }
    qreal spinnerAngle() const;
    void paintGlide(QPainter *painter, const QRect &rect) const;

    static QPointF spinnerCenter(const QRect &cell);
    static void paintSpinner(QPainter *painter, const QPointF &center, qreal angle, const QColor &color);
    static QColor mixed(const QColor &from, const QColor &to, qreal t);
    static QColor withAlpha(const QColor &color, qreal alpha);
    static bool isDark(const QPalette &palette);
    static constexpr int kSpinnerRadius = 5;
    static constexpr QColor kConnectingColor{0xFF, 0xB3, 0x2C};

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Curve : quint8 { Linear, InOutCubic };
    struct Anim {
        qint64 start = 0;
        int duration = 0;
        qreal from = 0;
        qreal to = 0;
        Curve curve = Curve::Linear;
        qreal valueAt(qint64 now) const;
        bool runningAt(qint64 now) const { return duration > 0 && now < start + duration; }
        bool changedBetween(qint64 since, qint64 now) const;
    };
    struct GlideStrip {
        int fromY = 0;
        int toY = 0;
        int srcY = 0;
        int height = 0;
        bool fromAfter = false;
        bool filled = false; // selected or running, in the Throne theme
    };
    enum class GlideState : quint8 { Idle, Armed, Running };

    qint64 now() const { return m_clock.elapsed(); }
    // What moving things are painted at: the last tick's time, so a paint matches the region that tick dirtied.
    qint64 frameTime() const { return m_timer.isActive() ? m_lastTick : now(); }
    Anim anim(qreal from, qreal to, int duration, Curve curve) const;
    static Anim held(qreal value);
    bool canRun() const;
    bool canAnimate() const;
    void ensureClock();
    void tick();
    void watchWindow();

    int proxyRowOf(int profileId) const;
    int idAtRow(int row) const;
    bool visibleRows(int *first, int *last) const;
    int lineHeight() const;
    QRect cellRect(int row, int column) const;
    QRect spinnerRect(int row) const;
    QRect rowSpanRect(int row) const;
    ThroneLook::Row lookRow(int row) const;
    QRectF lookSpan(int top, bool numbers) const;
    Qt::Edges openSide() const;
    qreal locateLevel(qint64 t) const;
    void repaintLocate();
    // beside: how far the change reaches into the rows above and below.
    void dirtyRow(int row, bool cells, bool header, int beside = 0);
    void dirtyProfile(int profileId, bool cells, bool header, int beside = 0) { dirtyRow(proxyRowOf(profileId), cells, header, beside); }
    void repaintAll();

    qreal lookTarget(int profileId) const;
    void updateLook(int profileId, int oldRunning, bool animate);
    void viewMoved();
    void rowsChanged();

    void hoverRow(int row);
    void fadeRow(QHash<int, Anim> &fades, int row, bool on, int duration);
    qreal rowLevel(const QHash<int, Anim> &fades, int row, bool on) const;
    bool isSelected(int row) const;
    qreal selectedLevel(int row) const { return rowLevel(m_selectFades, row, isSelected(row)); }
    void moveLight(bool animate);
    qreal lightRow(qint64 t) const;

    void beforeReorder();
    void afterReorder();
    void startGlide();
    void cancelGlide();
    bool glideAffordable() const;

    ProfilesTableView *m_view;
    ProfilesTableModel *m_model = nullptr;
    ProfilesFilterProxyModel *m_proxy = nullptr;
    QPointer<QWidget> m_watchedWindow;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastTick = 0;
    qint64 m_lastSlowTick = 0;

    int m_dispatchedId = -1;
    int m_runningId = -1;
    bool m_connecting = false;
    int m_connectingId = -1;
    bool m_connectingShown = false;
    QHash<int, Anim> m_looks;

    // By view row, while fading.
    QHash<int, Anim> m_hoverFades;
    QHash<int, Anim> m_selectFades;
    int m_hoverRow = -1;
    qint64 m_rowsChangedAt = 0;
    int m_lightId = -1;      // where it is or was last; m_lightAlpha tells whether it shows
    qreal m_lightFrom = 0;   // the row it glides from
    Anim m_lightGlide;
    Anim m_lightAlpha;
    Anim m_lightBusy;        // 1: an arc that turns while connecting

    int m_testColumn = -1;
    QSet<int> m_pending;
    bool m_spinners = false;
    int m_flashColumn = -1;
    QHash<int, qint64> m_flashes;

    int m_locateId = -1;
    qint64 m_locateStart = 0;
    QRect m_locatePainted;

    GlideState m_glideState = GlideState::Idle;
    bool m_inReorder = false;
    quint64 m_glideSerial = 0;
    qint64 m_glideStart = 0;
    // A child of the view over the viewport: the viewport's own children move with every scroll.
    QPointer<QWidget> m_glideOverlay;
    QImage m_glideBefore;
    QImage m_glideAfter;
    QList<QPair<int, int>> m_glideRows;  // profile id, viewport y before the reorder
    QList<int> m_glideMarkedY;           // tops of the rows selected, running or pinned before it
    QList<int> m_glideOldIds;            // the source order before the reorder
    int m_glideOldFirst = -1;            // source row of the first row on screen before
    QList<GlideStrip> m_glideStrips;
    QList<QPair<QRect, QColor>> m_glideSlots;
    QColor m_glideBase;
    std::array<qreal, 3> m_paintCosts{};  // ns per pixel of the last paints that covered most of the table
    int m_paintCostCount = 0;
    int m_paintCostNext = 0;
};
