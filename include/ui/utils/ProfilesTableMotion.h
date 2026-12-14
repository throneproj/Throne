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

#include <array>

class QPainter;
class QPalette;
class QPointF;
class QRectF;
class QRegion;
class QStyleOptionViewItem;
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

    void setModels(ProfilesTableModel *model, ProfilesFilterProxyModel *proxy);
    void setRefined(bool refined);
    // Lands every transition and rereads the Animations setting.
    void snap();
    void viewGeometryChanged();
    // From the view's paintEvent: how long the table took to paint region.
    void notePaint(const QRegion &region, qint64 nsecs);

    bool refined() const { return m_refined; }
    // Refined on a Qt style: selection and hover are painted here. Stylesheet themes keep their own.
    bool ownsSelection() const;
    // False in Classic while nothing animates: the delegate and the header then paint exactly as before.
    bool paintsCells() const { return m_refined || !m_looks.isEmpty() || m_spinners || !m_flashes.isEmpty(); }
    // Whether cellState() can differ from a default CellState.
    bool cellsMoving() const { return (!m_refined && !m_looks.isEmpty()) || m_spinners || !m_flashes.isEmpty(); }
    bool classicFading() const { return !m_refined && !m_looks.isEmpty(); }
    bool paintsHeader() const { return m_refined || !m_looks.isEmpty() || m_connectingShown; }

    struct CellState {
        qreal look = -1;   // Classic running look while it differs from the model's, else -1
        qreal flash = -1;  // result reveal 0..1, else -1
        bool pending = false;
    };
    CellState cellState(int profileId, int column) const;
    // Classic only: the running look while it differs from the model's, else -1.
    qreal classicLook(int profileId) const;
    // The running band, the selection band and the hover wash under a cell's content. option: as the view passed it;
    // a cell painted anywhere but the viewport, like a drag pixmap, gets only its own row's band and selection.
    void paintBands(QPainter *painter, const QStyleOptionViewItem &option, int row) const;
    void paintRail(QPainter *painter, const QRect &section) const;
    // 0..1; modelRunning: what the model shows for the profile.
    qreal runningLook(int profileId, bool modelRunning) const;
    bool isConnecting(int profileId) const { return m_connectingShown && profileId >= 0 && profileId == m_connectingId; }
    qreal spinnerAngle() const;
    void paintProgress(QPainter *painter, const QRect &rect) const;
    void paintGlide(QPainter *painter, const QRect &rect) const;

    static QPointF spinnerCenter(const QRect &cell, bool refined);
    static void paintSpinner(QPainter *painter, const QPointF &center, qreal angle, const QColor &color);
    static void paintCheck(QPainter *painter, const QRectF &box, qreal progress, const QColor &color);
    static QColor mixed(const QColor &from, const QColor &to, qreal t);
    static QColor withAlpha(const QColor &color, qreal alpha);
    static bool isDark(const QPalette &palette);
    static constexpr int kSpinnerRadius = 5;
    static constexpr QColor kConnectingColor{0xFF, 0xB3, 0x2C};

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Curve : quint8 { Linear, OutCubic, InOutCubic };
    struct Anim {
        qint64 start = 0;
        int delay = 0;
        int duration = 0;
        qreal from = 0;
        qreal to = 0;
        Curve curve = Curve::Linear;
        qreal valueAt(qint64 now) const;
        bool runningAt(qint64 now) const { return duration > 0 && now < start + delay + duration; }
        bool changedBetween(qint64 since, qint64 now) const;
    };
    struct GlideStrip {
        int fromY = 0;
        int toY = 0;
        int srcY = 0;
        int height = 0;
        bool fromAfter = false;
    };
    enum class GlideState : quint8 { Idle, Armed, Running };
    static constexpr qreal kNoPos = -1e9;

    qint64 now() const { return m_clock.elapsed(); }
    // What moving things are painted at: the last tick's time, so a paint matches the region that tick dirtied.
    qint64 frameTime() const { return m_timer.isActive() ? m_lastTick : now(); }
    Anim anim(qreal from, qreal to, int duration, Curve curve, int delay = 0) const;
    static Anim held(qreal value);
    bool canRun() const;
    bool canAnimate() const;
    void ensureClock();
    void tick();
    void watchWindow();
    void updateTracking();

    int proxyRowOf(int profileId) const;
    int idAtRow(int row) const;
    bool visibleRows(int *first, int *last) const;
    int lineHeight() const;
    bool lineOnScreen(qreal top) const;
    // Viewport rect a row-high band covers moving from one top to another; kNoPos ends count as the other.
    QRect spanRect(qreal from, qreal to) const;
    QRect cellRect(int row, int column) const;
    QRect spinnerRect(int row) const;
    QRect rowSpanRect(int row) const;
    qreal locateLevel(qint64 t) const;
    void dirtySpan(qreal from, qreal to, bool header);
    void dirtyProfile(int profileId, bool cells, bool header);
    void repaintAll();

    qreal lookTarget(int profileId) const;
    void updateLook(int profileId, int oldRunning, bool animate, bool glided);
    bool updateBand(bool animate);
    qreal bandTargetOpacity() const;
    QColor bandColor(bool dark, qreal opacity) const;
    int bandRow() const;
    qreal bandTop(qint64 t) const;
    qreal selectionTop(qint64 t) const;
    int singleSelectedRow() const;
    void selectionChanged();
    void setHoverRow(int row, bool fade);
    void scrolled();
    void columnsChanged();
    void rowsChanged();
    void stopGlides();
    // What every cell of one viewport paint shares, taken as the paint event arrives.
    void takeFrame();
    void placeProgressLine();
    // whole: also when its opacity changed; else only what the bar grew or shrank by since the last call.
    void repaintProgress(qint64 t, bool whole);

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
    bool m_refined = false;
    bool m_trackingSet = false;

    int m_dispatchedId = -1;
    int m_runningId = -1;
    bool m_connecting = false;
    int m_connectingId = -1;
    bool m_connectingShown = false;
    QHash<int, Anim> m_looks;

    int m_bandId = -1;
    Anim m_bandOpacity;
    Anim m_bandGlide;
    qreal m_bandFromY = 0;
    qreal m_bandToY = 0;
    qreal m_bandPaintedY = kNoPos;
    bool m_bandGliding = false;
    mutable int m_bandRow = -1;
    mutable bool m_bandRowValid = false;

    struct Frame {
        qint64 t = 0;
        bool dark = false;
        qreal bandTop = kNoPos;  // kNoPos: no band in this paint
        QColor band;
        qreal selTop = kNoPos;   // kNoPos: no selection glide
    };
    Frame m_frame;

    int m_selRow = -1;
    Anim m_selGlide;
    qreal m_selFromY = 0;
    qreal m_selToY = 0;
    qreal m_selPaintedY = kNoPos;
    bool m_selGliding = false;

    int m_hoverRow = -1;
    QPoint m_hoverPos;
    bool m_hoverInside = false;
    QHash<int, Anim> m_hover;

    int m_testColumn = -1;
    QSet<int> m_pending;
    bool m_spinners = false;
    int m_testTotal = 0;
    int m_testDone = 0;
    int m_flashColumn = -1;
    QHash<int, qint64> m_flashes;
    Anim m_progress;
    Anim m_progressOpacity;
    qreal m_progressPaintedWidth = 0;
    QPointer<QWidget> m_progressLine;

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
