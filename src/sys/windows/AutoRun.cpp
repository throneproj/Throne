#include "include/sys/AutoRun.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <vector>
#include "include/global/Configs.hpp"
#include "include/global/Logger.hpp"
#include "include/sys/CoreElevation.hpp"
#include "include/sys/windows/guihelper.h"

#include "3rdparty/WinCommander.hpp"

#include <windows.h>
#include <sddl.h>
#include "include/sys/windows/TaskSchedulerCom.h"

static QString hresultText(HRESULT hr) {
    LPWSTR text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, DWORD(hr), 0,
                   reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    const QString message = text ? QString::fromWCharArray(text).trimmed() : QString();
    LocalFree(text);
    return QString("%1 (0x%2)").arg(message, QString::number(quint32(hr), 16).toUpper()).trimmed();
}

static QString autoRunUserSid() {
    static const QString sid = [] {
        QString result;
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return result;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<BYTE> buffer(size);
        LPWSTR text = nullptr;
        if (size > 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)
            && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid, &text)) {
            result = QString::fromWCharArray(text);
            LocalFree(text);
        }
        CloseHandle(token);
        return result;
    }();
    return sid;
}

static QString autoRunUserName() {
    return qEnvironmentVariable("USERDOMAIN") + "\\" + qEnvironmentVariable("USERNAME");
}

static QString autoRunTaskName(const QString &seed) {
    const QByteArray hash = QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Md5).toHex().left(8);
    return "Throne AutoRun " + QString::fromLatin1(hash);
}

static QString autoRunExeKey(const QString &exePath = QCoreApplication::applicationFilePath()) {
    return QDir::cleanPath(exePath).toLower();
}

// Older builds registered one task for any user's logon, named after the executable alone.
static QString legacyTaskName(const QString &exePath = QCoreApplication::applicationFilePath()) {
    return autoRunTaskName(autoRunExeKey(exePath));
}

static QString userTaskName(const QString &exePath = QCoreApplication::applicationFilePath()) {
    return autoRunTaskName(autoRunExeKey(exePath) + "|" + autoRunUserSid());
}

// With a current core elevation grant Throne itself starts as a standard user.
static bool autoRunElevated() {
    return Windows_IsInAdmin() && !Configs::dataManager->settingsRepo->disable_run_admin
        && Sys::CoreElevation::CurrentStatus() != Sys::CoreElevation::Status::Granted;
}

static QString autoRunTaskXml(bool elevated, const QString &arguments, const QString &exePath = QCoreApplication::applicationFilePath()) {
    const QString runLevel = elevated ? QStringLiteral("HighestAvailable") : QStringLiteral("LeastPrivilege");
    const QString command = QDir::toNativeSeparators(exePath);
    return QString(
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n"
        "<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n"
        "  <RegistrationInfo>\n"
        "    <Author>%1</Author>\n"
        "    <Version>2</Version>\n"
        "  </RegistrationInfo>\n"
        "  <Triggers>\n"
        "    <LogonTrigger>\n"
        "      <Enabled>true</Enabled>\n"
        "      <UserId>%2</UserId>\n"
        "    </LogonTrigger>\n"
        "  </Triggers>\n"
        "  <Principals>\n"
        "    <Principal id=\"Author\">\n"
        "      <UserId>%2</UserId>\n"
        "      <LogonType>InteractiveToken</LogonType>\n"
        "      <RunLevel>%3</RunLevel>\n"
        "    </Principal>\n"
        "  </Principals>\n"
        "  <Settings>\n"
        "    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n"
        "    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n"
        "    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n"
        "    <AllowHardTerminate>false</AllowHardTerminate>\n"
        "    <StartWhenAvailable>false</StartWhenAvailable>\n"
        "    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\n"
        "    <IdleSettings>\n"
        "      <StopOnIdleEnd>true</StopOnIdleEnd>\n"
        "      <RestartOnIdle>false</RestartOnIdle>\n"
        "    </IdleSettings>\n"
        "    <AllowStartOnDemand>true</AllowStartOnDemand>\n"
        "    <Enabled>true</Enabled>\n"
        "    <Hidden>false</Hidden>\n"
        "    <RunOnlyIfIdle>false</RunOnlyIfIdle>\n"
        "    <WakeToRun>false</WakeToRun>\n"
        "    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n"
        // Task Scheduler's default of 7 is BELOW_NORMAL_PRIORITY_CLASS, which the core process inherits from us; 4-6 are the interactive band.
        "    <Priority>5</Priority>\n"
        "  </Settings>\n"
        "  <Actions Context=\"Author\">\n"
        "    <Exec>\n"
        "      <Command>\"%4\"</Command>\n"
        "      <Arguments>%5</Arguments>\n"
        "    </Exec>\n"
        "  </Actions>\n"
        "</Task>"
    ).arg(autoRunUserName().toHtmlEscaped(), autoRunUserSid(), runLevel, command.toHtmlEscaped(), arguments.toHtmlEscaped());
}

template <typename T>
static QString taskText(T *part, HRESULT (STDMETHODCALLTYPE T::*get)(BSTR *)) {
    BSTR text = nullptr;
    if (FAILED((part->*get)(&text))) return {};
    const QString result = QString::fromWCharArray(text, SysStringLen(text));
    SysFreeString(text);
    return result;
}

// Empty when the user pointed the task at another program, whose arguments are not ours.
static TaskPtr<IExecAction> ownTaskAction(ITaskDefinition *definition, const QString &exePath) {
    TaskPtr<IActionCollection> actions;
    TaskPtr<IAction> action;
    TaskPtr<IExecAction> exec;
    if (FAILED(definition->get_Actions(actions.put())) || FAILED(actions->get_Item(1, action.put()))
        || FAILED(action->QueryInterface(IID_PPV_ARGS(exec.put())))
        || autoRunExeKey(taskText(exec.get(), &IExecAction::get_Path).remove('"')) != autoRunExeKey(exePath)) return {};
    return exec;
}

static QString withTray(const QString &arguments) {
    return arguments.split(' ').contains("-tray") ? arguments : ("-tray " + arguments).trimmed();
}

// The task's own arguments: one start with another data folder must not redirect autostart.
static QString keptArguments(IRegisteredTask *task, const QString &exePath = QCoreApplication::applicationFilePath()) {
    TaskPtr<ITaskDefinition> definition;
    if (FAILED(task->get_Definition(definition.put()))) return withTray({});
    const auto action = ownTaskAction(definition.get(), exePath);
    return withTray(action ? taskText(action.get(), &IExecAction::get_Arguments) : QString());
}

static bool taskStartsAtLogon(IRegisteredTask *task) {
    VARIANT_BOOL enabled = VARIANT_FALSE;
    TaskPtr<ITaskDefinition> definition;
    TaskPtr<ITriggerCollection> triggers;
    LONG count = 0;
    if (FAILED(task->get_Enabled(&enabled)) || !enabled || FAILED(task->get_Definition(definition.put()))
        || FAILED(definition->get_Triggers(triggers.put())) || FAILED(triggers->get_Count(&count))) return false;
    for (LONG i = 1; i <= count; ++i) {
        TaskPtr<ITrigger> trigger;
        TASK_TRIGGER_TYPE2 type = TASK_TRIGGER_EVENT;
        VARIANT_BOOL triggerEnabled = VARIANT_FALSE;
        if (SUCCEEDED(triggers->get_Item(i, trigger.put())) && SUCCEEDED(trigger->get_Type(&type)) && type == TASK_TRIGGER_LOGON
            && SUCCEEDED(trigger->get_Enabled(&triggerEnabled)) && triggerEnabled) return true;
    }
    return false;
}

// Changes only what is outdated: a delay, a condition or another program set in Task Scheduler stays.
static HRESULT refreshTask(const TaskRoot &root, const QString &name, IRegisteredTask *task, bool elevated,
                           const QString &exePath = QCoreApplication::applicationFilePath()) {
    TaskPtr<ITaskDefinition> definition;
    TaskPtr<IRegistrationInfo> info;
    TaskPtr<IPrincipal> principal;
    TaskPtr<ITaskSettings> settings;
    TASK_RUNLEVEL_TYPE runLevel = TASK_RUNLEVEL_LUA;
    int priority = 7;
    if (FAILED(task->get_Definition(definition.put())) || FAILED(definition->get_RegistrationInfo(info.put()))
        || FAILED(definition->get_Principal(principal.put())) || FAILED(definition->get_Settings(settings.put()))
        || FAILED(principal->get_RunLevel(&runLevel)) || FAILED(settings->get_Priority(&priority))) return S_OK;

    const auto wantedLevel = elevated ? TASK_RUNLEVEL_HIGHEST : TASK_RUNLEVEL_LUA;
    // Older tasks carry priority 7, and a missing element means the same; a deliberate bump to a higher priority is left alone.
    const bool lowPriority = priority > 6;
    // Builds that passed no -tray wrote no version either; from then on a -tray taken out by hand is respected.
    const bool marked = !taskText(info.get(), &IRegistrationInfo::get_Version).isEmpty();
    const auto action = ownTaskAction(definition.get(), exePath);
    const QString arguments = action ? taskText(action.get(), &IExecAction::get_Arguments) : QString();
    const bool opensWindow = !marked && action && withTray(arguments) != arguments;
    if (runLevel == wantedLevel && !lowPriority && !opensWindow) return S_OK;

    principal->put_RunLevel(wantedLevel);
    if (lowPriority) settings->put_Priority(5);
    if (opensWindow) action->put_Arguments(TaskBstr(withTray(arguments)));
    info->put_Version(TaskBstr("2"));
    return root.put(name, definition.get());
}

static QString taskAuthor(IRegisteredTask *task) {
    TaskPtr<ITaskDefinition> definition;
    TaskPtr<IRegistrationInfo> info;
    if (FAILED(task->get_Definition(definition.put())) || FAILED(definition->get_RegistrationInfo(info.put()))) return {};
    return taskText(info.get(), &IRegistrationInfo::get_Author);
}

// A task registered from an elevated process may refuse a plain user; only an explicit disable is worth a UAC prompt.
static QString removeTask(const TaskRoot &root, const QString &name) {
    if (!root.find(name)) return {};
    HRESULT hr = root.remove(name);
    if (hr == E_ACCESSDENIED) {
        wchar_t systemDir[MAX_PATH];
        const UINT length = GetSystemDirectoryW(systemDir, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            const QString schtasks = QString::fromWCharArray(systemDir, length) + "\\schtasks.exe";
            WinCommander::runProcessElevated(schtasks, {"/delete", "/tn", name, "/f"}, "", WinCommander::ShowHide, true);
        }
        if (!root.find(name)) hr = S_OK;
    }
    return SUCCEEDED(hr) ? QString() : hresultText(hr);
}

bool AutoRun_SetEnabled(bool enable, QString *error) {
    const TaskRoot root;
    QString failure;
    if (FAILED(root.status())) {
        failure = hresultText(root.status());
    } else if (enable) {
        const QString arguments = Windows_JoinArguments(QStringList{"-tray"} + Configs::DataDirArguments());
        if (const HRESULT hr = root.put(userTaskName(), autoRunTaskXml(autoRunElevated(), arguments)); FAILED(hr)) failure = hresultText(hr);
    } else {
        failure = removeTask(root, userTaskName());
        if (failure.isEmpty()) failure = removeTask(root, legacyTaskName());
    }
    if (failure.isEmpty()) return true;
    LOG_WARN(QString("autorun: %1 failed: %2").arg(enable ? QStringLiteral("enabling") : QStringLiteral("disabling"), failure));
    if (error) *error = failure;
    return false;
}

bool AutoRun_IsEnabled() {
    const TaskRoot root;
    if (FAILED(root.status())) return false;
    for (const QString &name : {userTaskName(), legacyTaskName()}) {
        const auto task = root.find(name);
        if (task && taskStartsAtLogon(task.get())) return true;
    }
    return false;
}

void AutoRun_FixTaskIfNeeded() {
    const TaskRoot root;
    if (FAILED(root.status())) return;
    const bool elevated = autoRunElevated();
    const QString name = userTaskName();

    // Both tasks would fire at logon, so the per-user replacement is dropped again when the old one refuses deletion.
    const auto legacy = root.find(legacyTaskName());
    if (legacy && taskStartsAtLogon(legacy.get()) && taskAuthor(legacy.get()).compare(autoRunUserName(), Qt::CaseInsensitive) == 0) {
        HRESULT hr = root.put(name, autoRunTaskXml(elevated, keptArguments(legacy.get())));
        if (SUCCEEDED(hr) && FAILED(hr = root.remove(legacyTaskName()))) root.remove(name);
        if (FAILED(hr)) LOG_WARN(QString("autorun: keeping any-user task %1: %2").arg(legacyTaskName(), hresultText(hr)));
        return;
    }

    const auto task = root.find(name);
    if (!task || !taskStartsAtLogon(task.get())) return;
    if (const HRESULT hr = refreshTask(root, name, task.get(), elevated); FAILED(hr)) {
        LOG_WARN(QString("autorun: refreshing %1 failed: %2").arg(name, hresultText(hr)));
    }
}

void AutoRun_SetLeastPrivilege(const QString &exePath) {
    const TaskRoot root;
    if (FAILED(root.status())) return;
    const QString name = userTaskName(exePath);
    if (const auto task = root.find(name)) {
        if (taskStartsAtLogon(task.get())) refreshTask(root, name, task.get(), false, exePath);
        return;
    }
    const QString legacyName = legacyTaskName(exePath);
    const auto legacy = root.find(legacyName);
    if (legacy && taskStartsAtLogon(legacy.get()) && taskAuthor(legacy.get()).compare(autoRunUserName(), Qt::CaseInsensitive) == 0
        && SUCCEEDED(root.put(name, autoRunTaskXml(false, keptArguments(legacy.get(), exePath), exePath))) && FAILED(root.remove(legacyName))) {
        root.remove(name);
    }
}

bool AutoRun_RemoveTask(const QString &exePath) {
    const TaskRoot root;
    if (FAILED(root.status())) return true;
    bool removed = true;
    for (const QString &name : {userTaskName(exePath), legacyTaskName(exePath)}) {
        if (root.find(name) && FAILED(root.remove(name))) removed = false;
    }
    return removed;
}

void AutoRun_MigrateIfNeeded() {
    QSettings run("HKEY_CURRENT_USER\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", QSettings::NativeFormat);
    const QString name = QFileInfo(QCoreApplication::applicationFilePath()).baseName();
    const QString command = "\"" + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) + "\" -tray";
    if (run.value(name).toString() != command) return;
    const TaskRoot root;
    const HRESULT hr = FAILED(root.status()) ? root.status() : root.put(userTaskName(), autoRunTaskXml(autoRunElevated(), "-tray"));
    if (SUCCEEDED(hr)) run.remove(name);
    else LOG_WARN(QString("autorun: replacing the Run key entry failed: %1").arg(hresultText(hr)));
}
