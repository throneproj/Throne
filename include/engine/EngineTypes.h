#pragma once

#include <memory>
#include <QFlags>
#include <QList>
#include <QStringList>
#include <QtGlobal>

namespace Engine {
    enum class ConnectionState {
        Idle,
        Connecting,
        Running,
        Stopping,
    };

    enum class StartOutcome {
        Started,
        Exiting,
        NotFound,
        GroupUnavailable,
        KillSwitchInactive,
        Superseded,
        CoreUnavailable,
        BuildFailed,
        Busy,
        ExtraCoreBlocked,
        GeoAssetsMissing,
        StrictRouteUnavailable,
        TunFailed,
        StartFailed,
    };

    struct StartRequest {
        int profileId = -1;
        // Unattended callers get every failure through startFinished and the log, never a dialog.
        bool interactive = true;
        quint64 serial = 0;
    };

    struct StopOptions {
        bool crash = false;
        bool block = false;
        bool manual = false;
        bool interactive = true;
        // 0: the channel default (30 s).
        int rpcTimeoutMs = 0;
        // Skip StopTests in the stop.
        bool skipTests = false;
        // A start's own stop of the previous profile: pending starts stay valid.
        bool keepIntent = false;
        // Meant for these profiles only, so another one that runs by then stays up; empty = whatever runs.
        QList<int> onlyIds;
    };

    struct ModeChange {
        bool save = true;
        // Unattended callers get no dialog or elevation prompt, and their restart is an unattended StartRequest carrying restartSerial.
        bool interactive = true;
        bool restart = true;
        quint64 restartSerial = 0;
    };

    // Why the running profile should restart to apply a change; the view translates it.
    enum class RestartReason {
        Settings,
        Routing,
        Profile,
        Group,
    };

    enum class ExitReason {
        None,
        RunUpdater,
        Restart,
        RestartWithTun,
        RestartElevated,
    };

    // Bytes per second.
    struct LiveRates {
        qint64 proxyUp = 0;
        qint64 proxyDown = 0;
        qint64 directUp = 0;
        qint64 directDown = 0;
    };

    enum class TestKind {
        Latency,
        Ip,
        Speed,
        Service,
    };

    // A test job can finish without replacing a profile's last saved measurements.
    struct TestSkip {
        int profileId;
        TestKind kind;
        QString reason;
    };

    using TestSkips = std::shared_ptr<QList<TestSkip>>;

    struct CompoundPlan {
        bool url = true;
        bool removeUnavailable = false;
        bool services = false;
        bool speed = true;
        // A profile passes the service step only if it reaches every one of these.
        QStringList serviceIds;
    };

    // The topics of the Throne API's GET /v1/events, in the order it lists them.
    enum class ChangeTopic {
        Status = 0x1,
        Groups = 0x2,
        Profiles = 0x4,
        Tests = 0x8,
        Settings = 0x10,
    };
    Q_DECLARE_FLAGS(ChangeTopics, ChangeTopic)
    Q_DECLARE_OPERATORS_FOR_FLAGS(ChangeTopics)
} // namespace Engine
