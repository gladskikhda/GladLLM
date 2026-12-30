#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QtConcurrent/QtConcurrentRun>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <utility>

#include "gladllm/HostInfo.h"
#include "gladllm/HttpClient.h"
#include "gladllm/InstalledState.h"
#include "gladllm/KnownModels.h"
#include "gladllm/LaunchProfile.h"
#include "gladllm/LaunchProfileStore.h"
#include "gladllm/LlamaServerProcess.h"
#include "gladllm/MemoryEstimateReport.h"
#include "gladllm/ModelMemoryEstimator.h"
#include "gladllm/ProcessGuard.h"
#include "gladllm/RuntimeController.h"
#include "gladllm/RuntimeLocator.h"
#include "gladllm/RuntimePaths.h"
#include "gladllm/RuntimeSettings.h"
#include "gladllm/ServerCapabilities.h"
#include "gladllm/ServerDiagnostics.h"
#include "gladllm/ServerLaunchConfig.h"
#include "gladllm/ServerOwner.h"
#include "gladllm/SingleInstanceGuard.h"
#include "gladllm/TaskRegistry.h"

namespace gladllm {

namespace {
constexpr int kModelsRequestTimeoutMs = 10000;  // /v1/models query
constexpr int kProbeTimeoutMs = 120000;         // RuntimeLocator::probeCached (cold Metal cache)
constexpr int kShutdownTimeoutMs = 5000;        // shutdownSync grace
constexpr double kMemoryBudgetFactor = 0.9;
}  // namespace

RuntimeController::RuntimeController(RuntimeSettings &settings, LaunchProfileStore &launchProfiles, const TaskRegistry &tasks, const KnownModels &models, InstalledState *state, QObject *parent)
    : QObject(parent), m_pool(this), m_settings(settings), m_launchProfiles(launchProfiles), m_tasks(tasks), m_models(models), m_installedState(state), m_externalResolver(settings, this),
      m_lastRuntimeRootDir(settings.runtimeRootDir()), m_lastRuntimeModelsDir(settings.runtimeModelsDir()), m_resolveRole(tasks.defaultTask()), m_startedRole(tasks.defaultTask())
{
    m_pool.setMaxConcurrentServers(m_settings.maxConcurrentServers());
    recomputeConfigValid();
    recomputeLaunchConfigDirty();
    recomputeTaskModels();
    connect(&m_settings, &RuntimeSettings::changed, this, &RuntimeController::recomputeConfigValid);
    connect(&m_settings, &RuntimeSettings::changed, this, &RuntimeController::recomputeLaunchConfigDirty);
    connect(&m_settings, &RuntimeSettings::changed, this, &RuntimeController::invalidateResolvedCache);
    connect(&m_settings, &RuntimeSettings::changed, this, &RuntimeController::recomputeTaskModels);
    connect(&m_settings, &RuntimeSettings::changed, this, [this]() {
        const QString rootDir = m_settings.runtimeRootDir();
        const QString modelsDir = m_settings.runtimeModelsDir();
        if (rootDir != m_lastRuntimeRootDir || modelsDir != m_lastRuntimeModelsDir) {
            m_lastRuntimeRootDir = rootDir;
            m_lastRuntimeModelsDir = modelsDir;
            scanForOrphanedServer();
        }
    });
    // A saved launch profile is a launch-setting change like any other.
    connect(&m_launchProfiles, &LaunchProfileStore::profileChanged, this, &RuntimeController::recomputeLaunchConfigDirty);
    scanForOrphanedServer();
}

void RuntimeController::setMaxConcurrentServers(int maxServers)
{
    m_pool.setMaxConcurrentServers(maxServers);
}

LlamaServerProcess *RuntimeController::serverForTask(const QString &task) const
{
    const QString resolved = m_tasks.canonical(task);
    const ManagedServerPool::Slot *slot = m_pool.slotForTask(resolved.isEmpty() ? task : resolved);
    return slot ? slot->process : nullptr;
}

void RuntimeController::setSecretProvider(const SecretProvider &provider)
{
    m_externalResolver.setSecretProvider(provider);
    invalidateResolvedCache();
}

void RuntimeController::setTaskMessageHandler(const TaskMessageHandler &handler)
{
    m_taskMessageHandler = handler;
}

QString RuntimeController::orphanInfo() const
{
    if (!m_orphan.isValid())
        return {};
    return tr("A llama-server from a previous %1 run is still running "
              "(pid %2, port %3).")
        .arg(applicationName())
        .arg(m_orphan.pid)
        .arg(m_orphan.port);
}

void RuntimeController::scanForOrphanedServer()
{
    if (m_lockedOut) {
        if (m_orphan.isValid()) {
            m_orphan = ServerOwnerRecord{};
            emit orphanChanged();
        }
        return;
    }

    const RuntimePaths paths = m_installedState ? m_installedState->paths() : currentPaths();
    const QString ownerPath = QDir(paths.runtimeDir()).filePath(QStringLiteral("owner.json"));
    m_orphanJsonPath = ownerPath;

    ServerOwnerRecord found;
    const bool orphan = ServerOwner::findOrphan(ownerPath, &found);
    if (orphan == m_orphan.isValid() && (!orphan || found.pid == m_orphan.pid))
        return;

    m_orphan = orphan ? found : ServerOwnerRecord{};
    emit orphanChanged();
    if (orphan)
        qWarning().noquote() << orphanInfo();
}

QString RuntimeController::terminateOrphan()
{
    if (m_lockedOut)
        return tr("Another %1 instance owns the runtime.").arg(applicationName());
    if (!m_orphan.isValid())
        return tr("No orphaned server to terminate");
    if (!ServerOwner::isOrphan(m_orphan))
        return tr("The orphaned server is already gone");
    if (!ProcessGuard::terminateProcess(m_orphan.pid))
        return tr("Unable to terminate the process (pid %1)").arg(m_orphan.pid);
    ServerOwner::clear(m_orphanJsonPath);
    m_orphan = ServerOwnerRecord{};
    emit orphanChanged();
    return {};
}

RuntimePaths RuntimeController::currentPaths() const
{
    return RuntimePaths(m_settings.runtimeRootDir(), m_settings.runtimeModelsDir());
}

void RuntimeController::setSingleInstanceHeld(bool held, const QString &reason)
{
    if (m_lockedOut == held) {
        if (held && !reason.isEmpty())
            setStatusMessage(reason);
        return;
    }
    m_lockedOut = held;
    if (held) {
        if (m_orphan.isValid()) {
            m_orphan = ServerOwnerRecord{};
            emit orphanChanged();
        }
        setStatusMessage(!reason.isEmpty() ? reason
                                           : tr("Another %1 instance is already running; "
                                                "local server operations are disabled.")
                                                 .arg(applicationName()));
    } else {
        scanForOrphanedServer();
    }
    emit lockedOutChanged();
}

void RuntimeController::bindSingleInstanceGuard(SingleInstanceGuard *guard)
{
    m_instanceGuard = guard;
}

void RuntimeController::refreshSingleInstanceLock()
{
    if (!m_instanceGuard)
        return;
    QString error;
    const bool soleInstance = m_instanceGuard->tryAcquire(error);
    setSingleInstanceHeld(!soleInstance, error);
}

void RuntimeController::setState(RuntimeState next)
{
    if (m_state == next)
        return;
    m_state = next;
    m_resolvedCache.clear();
    if (next != RuntimeState::Starting && next != RuntimeState::Ready) {
        m_hasStartedConfig = false;
        if (m_launchConfigDirty) {
            m_launchConfigDirty = false;
            emit launchConfigDirtyChanged();
        }
    }
    emit stateChanged();
}

void RuntimeController::setBusyState(AppBusyState next)
{
    if (m_busyState == next)
        return;
    m_busyState = next;
    emit busyStateChanged();
}

void RuntimeController::setStatusMessage(const QString &msg)
{
    if (m_statusMessage == msg)
        return;
    m_statusMessage = msg;
    emit statusMessageChanged();
}

void RuntimeController::setLoadProgressPercent(int pct)
{
    if (m_loadProgressPercent == pct)
        return;
    m_loadProgressPercent = pct;
    emit loadProgressChanged();
}

void RuntimeController::recomputeConfigValid()
{
    const QString program = m_settings.serverPath().trimmed();
    const bool serverOk = !program.isEmpty() && QFileInfo(program).isFile();
    const bool modelOk = managedModelPathValid();

    // Without a managed task the local runtime is not used at all: neither the
    // binary nor a model file is needed then.
    const bool valid = !hasManagedTasks() || (serverOk && modelOk);

    const bool changed = valid != m_configValid || serverOk != m_serverPathValid || modelOk != m_modelPathValid;
    m_configValid = valid;
    m_serverPathValid = serverOk;
    m_modelPathValid = modelOk;
    if (changed)
        emit configValidChanged();
    if (valid && m_state == RuntimeState::NotConfigured)
        setState(RuntimeState::Stopped);
    else if (!valid && m_state == RuntimeState::Stopped)
        setState(RuntimeState::NotConfigured);
}

void RuntimeController::recomputeLaunchConfigDirty()
{
    const QString role = m_startedRole.isEmpty() ? m_tasks.defaultTask() : m_startedRole;
    ServerLaunchConfig current = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, role);
    current.program = m_settings.serverPath().trimmed();
    const bool dirty = m_hasStartedConfig && current != m_startedConfig;
    if (dirty == m_launchConfigDirty)
        return;
    m_launchConfigDirty = dirty;
    emit launchConfigDirtyChanged();
}

void RuntimeController::invalidateResolvedCache()
{
    m_resolvedCache.clear();
    m_externalResolver.invalidateCache();
}

ConnectionMode RuntimeController::modeFromSettings(const RuntimeSettings &settings)
{
    return settings.managedTasks().isEmpty() ? ConnectionMode::External : ConnectionMode::Managed;
}

ConnectionMode RuntimeController::modeForRole(const RuntimeSettings &settings, const QString &task)
{
    return settings.isManagedTask(task) ? ConnectionMode::Managed : ConnectionMode::External;
}

ConnectionMode RuntimeController::modeForRole(const QString &task) const
{
    return modeForRole(m_settings, task);
}

bool RuntimeController::hasManagedTasks() const
{
    return !m_settings.managedTasks().isEmpty();
}

QString RuntimeController::firstManagedRole() const
{
    const QStringList roles = m_settings.managedTasks();
    return roles.isEmpty() ? QString() : roles.first();
}

QString RuntimeController::selfTestRole() const
{
    if (!hasManagedTasks())
        return QString();
    const QString defaultTask = m_tasks.defaultTask();
    if (!defaultTask.isEmpty() && modeForRole(defaultTask) == ConnectionMode::Managed)
        return defaultTask;
    return firstManagedRole();
}

// A managed task without a model of its own reuses the running server's
// model, so the rule is: every model that is set must be on disk, and one
// managed task must have a model.
bool RuntimeController::managedModelPathValid() const
{
    bool anyModel = false;
    for (const QString &task : m_tasks.taskIds()) {
        if (modeForRole(task) != ConnectionMode::Managed)
            continue;
        const QString model = m_settings.modelPathForTask(task).trimmed();
        if (model.isEmpty())
            continue;
        if (!QFileInfo(model).isFile())
            return false;
        anyModel = true;
    }
    return anyModel;
}

QString RuntimeController::roleModelPath(const QString &task) const
{
    return m_settings.modelPathForTask(task).trimmed();
}

QString RuntimeController::roleMmprojPath(const QString &task) const
{
    return m_settings.projectorPathForTask(task).trimmed();
}

bool RuntimeController::serverRunsRole(const QString &task) const
{
    ServerLaunchConfig forRole = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, task);
    if (m_pool.maxConcurrentServers() > 1)
        return m_pool.findMatchingSlot(forRole, task) != nullptr;
    return ManagedServerPool::configsCompatible(m_startedConfig, m_startedRole, forRole, task);
}

QString RuntimeController::formatTaskMessage(TaskMessage kind, const QString &task, const QString &detail) const
{
    if (m_taskMessageHandler) {
        const QString custom = m_taskMessageHandler(kind, task, detail);
        if (!custom.isEmpty())
            return custom;
    }
    const QString label = m_tasks.displayName(task).isEmpty() ? task : m_tasks.displayName(task);
    switch (kind) {
    case TaskMessage::ModelNotSelected:
        return tr("%1 model is not selected").arg(label);
    case TaskMessage::ModelFileNotFound:
        return tr("%1 model file not found: %2").arg(label, detail);
    case TaskMessage::SwitchingToModel:
        return tr("Switching to the %1 model…").arg(label);
    }
    return QString();
}

QString RuntimeController::roleConfigError(const QString &task, RuntimeError *failure) const
{
    const auto note = [failure](RuntimeError kind) {
        if (failure)
            *failure = kind;
    };

    // An external task has no local server to look for: the check of the
    // server path below is the managed task's business alone.
    if (modeForRole(task) != ConnectionMode::Managed)
        return QString();

    const QString program = m_settings.serverPath().trimmed();
    if (program.isEmpty()) {
        note(RuntimeError::RuntimeMissing);
        return tr("Managed server is not configured");
    }
    if (!QFileInfo(program).isFile()) {
        note(RuntimeError::RuntimeMissing);
        return tr("File not found: %1").arg(program);
    }

    const QString model = roleModelPath(task);
    if (const QString buildError = modelBuildError(task); !buildError.isEmpty())
        return buildError;
    if (model.isEmpty()) {
        note(RuntimeError::ModelMissing);
        return formatTaskMessage(TaskMessage::ModelNotSelected, task);
    }
    if (!QFileInfo(model).isFile()) {
        note(RuntimeError::ModelMissing);
        return formatTaskMessage(TaskMessage::ModelFileNotFound, task, model);
    }
    return QString();
}

QString RuntimeController::modelBuildError(const QString &task) const
{
    const QString modelId = m_settings.modelIdForTask(task);
    const ModelTaskBinding *binding = m_models.binding(modelId, task);
    const ModelDescriptor *descriptor = m_models.find(modelId);
    const QString minBuild = descriptor ? descriptor->minBuild : QString();
    if (minBuild.isEmpty())
        return QString();

    ProbeResult probe;
    RuntimeLocator::cachedProbe(m_settings.serverPath(), currentPaths().cacheDir(), probe);
    if (!probe.ok || !probe.capabilities.ok)
        return QString();  // the binary says nothing; the start reports that
    if (ServerCapabilities::buildAtLeast(probe.capabilities.build, minBuild))
        return QString();

    const QString label = (binding && !binding->alias.isEmpty()) ? binding->alias : modelId;
    return tr("%1 needs llama.cpp %2 or newer (this build is %3) — update the "
              "runtime in Settings → Runtime")
        .arg(label, minBuild, probe.capabilities.build);
}

bool RuntimeController::taskModelAvailable(const QString &task) const
{
    const QString resolved = m_tasks.canonical(task);
    if (resolved.isEmpty())
        return false;
    if (modeForRole(resolved) == ConnectionMode::Managed)
        return QFileInfo::exists(m_settings.modelPathForTask(resolved));
    return !m_settings.modelNameForTask(resolved).trimmed().isEmpty();
}

void RuntimeController::recomputeTaskModels()
{
    QHash<QString, bool> fresh;
    for (const QString &task : m_tasks.taskIds())
        fresh.insert(task, taskModelAvailable(task));
    if (fresh == m_taskModels)
        return;
    m_taskModels = std::move(fresh);
    emit taskModelsChanged();
}

void RuntimeController::ensureConnectionReady(const std::function<void(const ResolvedConnection &)> &onResolved)
{
    ensureConnectionReady(nullptr, m_tasks.defaultTask(), onResolved);
}

void RuntimeController::ensureConnectionReady(QObject *context, const std::function<void(const ResolvedConnection &)> &onResolved)
{
    ensureConnectionReady(context, m_tasks.defaultTask(), onResolved);
}

void RuntimeController::ensureConnectionReady(const QString &task, const std::function<void(const ResolvedConnection &)> &onResolved)
{
    ensureConnectionReady(nullptr, task, onResolved);
}

void RuntimeController::ensureConnectionReady(QObject *context, const QString &task, const std::function<void(const ResolvedConnection &)> &onResolved)
{
    const QString resolvedTask = m_tasks.canonical(task);
    if (resolvedTask.isEmpty()) {
        ResolvedConnection fail;
        fail.error = tr("Unknown task: %1").arg(task);
        fail.failure = RuntimeError::Unknown;
        if (!context || !QPointer<QObject>(context).isNull())
            onResolved(fail);
        return;
    }

    if (modeForRole(resolvedTask) == ConnectionMode::External) {
        m_externalResolver.resolveReady(context, resolvedTask, onResolved);
        return;
    }

    // Steady state: the server is Ready on this task and nothing that feeds
    // the connection has changed since the last resolve. Answering the
    // per-block calls from the cache keeps them off the /v1/models round-trip;
    // every state transition or settings change clears it, and an in-flight
    // resolve follows the queue below.
    if (!m_resolveInProgress && !m_switching && !m_lockedOut) {
        ServerLaunchConfig forRole = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, resolvedTask);
        ManagedServerPool::Slot *match = m_pool.findMatchingSlot(forRole, resolvedTask);
        if (match && match->process && match->process->state() == RuntimeState::Ready) {
            const auto cached = m_resolvedCache.constFind(resolvedTask);
            if (cached != m_resolvedCache.constEnd()) {
                ResolvedConnection conn = cached.value();
                conn.slotId = match->assignSlotId();
                m_pool.touch(match);
                onResolved(conn);
                return;
            }
        }
    }

    PendingResolve pending;
    pending.context = context;
    pending.guarded = context != nullptr;
    pending.role = resolvedTask;
    pending.onResolved = onResolved;

    if (m_resolveInProgress) {
        auto &queue = resolvedTask == m_resolveRole ? m_resolveCallbacks : m_deferredResolves;
        queue.push_back(std::move(pending));
        return;
    }

    m_resolveCallbacks.push_back(std::move(pending));
    startResolveForRole(resolvedTask);
}

void RuntimeController::startResolveForRole(const QString &task)
{
    ++m_resolveGeneration;
    m_resolveInProgress = true;
    m_resolveRole = task;

    if (m_lockedOut) {
        failResolve(tr("Another %1 instance is already running").arg(applicationName()), RuntimeError::InstanceRunning);
        return;
    }

    const ServerLaunchConfig wanted = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, task);
    ManagedServerPool::Slot *match = m_pool.findMatchingSlot(wanted, task);
    const bool hasFreeSlot =
        static_cast<int>(m_pool.slotsList().size()) < m_pool.maxConcurrentServers() || std::any_of(
                                                                                           m_pool.slotsList().cbegin(),
                                                                                           m_pool.slotsList().cend(),
                                                                                           [](const std::unique_ptr<ManagedServerPool::Slot> &s) {
                                                                                               return !s->hasStartedConfig || !s->process || s->process->state() == RuntimeState::Stopped ||
                                                                                                      s->process->state() == RuntimeState::Failed || s->process->state() == RuntimeState::NotConfigured;
                                                                                           });
    const bool serverLive = match != nullptr || !hasFreeSlot || (m_pool.maxConcurrentServers() == 1 && (m_state == RuntimeState::Ready || m_state == RuntimeState::Starting));
    const bool switchNeeded = !match && serverLive && (m_pool.maxConcurrentServers() == 1 || !hasFreeSlot);
    m_activeSlot = match;

    if (!serverLive || switchNeeded || (!match && m_pool.maxConcurrentServers() > 1)) {
        RuntimeError configFailure = RuntimeError::Unknown;
        const QString roleError = roleConfigError(task, &configFailure);
        if (!roleError.isEmpty()) {
            failResolve(roleError, configFailure);
            return;
        }
        if (!serverLive && m_state != RuntimeState::Stopping && !m_settings.autoStart() && !m_settings.startOnDemand()) {
            failResolve(tr("Server is not set to start automatically. "
                           "Start it from the main window or Settings → Runtime."),
                        RuntimeError::AutostartOff);
            return;
        }
    }

    if (switchNeeded) {
        beginRoleSwitch();
        return;
    }
    beginManagedResolve();
}

void RuntimeController::beginManagedResolve()
{
    if (m_activeSlot && m_activeSlot->process) {
        const RuntimeState slotState = m_activeSlot->process->state();
        if (slotState == RuntimeState::Ready) {
            fetchManagedModels(m_activeSlot);
            return;
        }
        if (slotState == RuntimeState::Starting || slotState == RuntimeState::Stopping)
            return;
        setBusyState(AppBusyState::StartingRuntime);
        const QString err = startServer(m_resolveRole);
        if (!err.isEmpty()) {
            setBusyState(AppBusyState::Idle);
            failResolve(err, m_startFailure);
        }
        return;
    } else if (m_pool.maxConcurrentServers() > 1) {
        setBusyState(AppBusyState::StartingRuntime);
        const QString err = startServer(m_resolveRole);
        if (!err.isEmpty()) {
            setBusyState(AppBusyState::Idle);
            failResolve(err, m_startFailure);
        }
        return;
    }

    switch (m_state) {
    case RuntimeState::Ready:
        fetchManagedModels(m_activeSlot ? m_activeSlot : m_pool.primarySlot());
        break;
    case RuntimeState::Starting:
    case RuntimeState::Stopping:
        break;
    case RuntimeState::NotConfigured: {
        RuntimeError configFailure = RuntimeError::Unknown;
        const QString roleError = roleConfigError(m_resolveRole, &configFailure);
        if (!roleError.isEmpty()) {
            failResolve(roleError, configFailure);
            break;
        }
        Q_FALLTHROUGH();
    }
    case RuntimeState::Stopped:
    case RuntimeState::Failed: {
        setBusyState(AppBusyState::StartingRuntime);
        const QString err = startServer(m_resolveRole);
        if (!err.isEmpty()) {
            setBusyState(AppBusyState::Idle);
            failResolve(err, m_startFailure);
        }
        break;
    }
    }  // switch (m_state)
}

void RuntimeController::deliverCallbacks(const std::vector<PendingResolve> &callbacks, const ResolvedConnection &conn)
{
    for (const auto &cb : callbacks) {
        if (cb.guarded && cb.context.isNull())
            continue;
        cb.onResolved(conn);
    }
}

void RuntimeController::completeResolve(ResolvedConnection conn)
{
    m_switching = false;
    if (!m_resolveInProgress)
        return;
    ++m_resolveGeneration;
    m_resolveInProgress = false;
    if (conn.error.isEmpty() && !conn.baseUrl.isEmpty())
        m_resolvedCache.insert(m_resolveRole, conn);
    const auto callbacks = std::move(m_resolveCallbacks);
    m_resolveCallbacks.clear();
    deliverCallbacks(callbacks, conn);

    if (m_resolveInProgress || m_deferredResolves.empty())
        return;

    const QString nextRole = m_deferredResolves.front().role;
    for (const auto &cb : std::as_const(m_deferredResolves)) {
        if (cb.role == nextRole)
            m_resolveCallbacks.push_back(cb);
    }
    m_deferredResolves.erase(std::remove_if(m_deferredResolves.begin(), m_deferredResolves.end(), [nextRole](const PendingResolve &cb) { return cb.role == nextRole; }), m_deferredResolves.end());

    startResolveForRole(nextRole);
}

void RuntimeController::failResolve(const QString &message, RuntimeError failure)
{
    ResolvedConnection fail;
    fail.error = message;
    fail.failure = failure;
    completeResolve(std::move(fail));
}

void RuntimeController::onSlotStateChanged(ManagedServerPool::Slot *slot)
{
    if (!slot || !slot->process)
        return;
    if (slot->id == 0)
        setState(slot->process->state());
    if (m_resolveInProgress && m_activeSlot && slot != m_activeSlot)
        return;
    onServerStateForResolve(slot);
}

void RuntimeController::onServerStateForResolve(ManagedServerPool::Slot *slot)
{
    ManagedServerPool::Slot *effective = slot ? slot : (m_activeSlot ? m_activeSlot : m_pool.primarySlot());
    const RuntimeState effectiveState = (effective && effective->process) ? effective->process->state() : m_state;
    if (!m_resolveInProgress) {
        m_switching = false;
        if (effectiveState == RuntimeState::Ready || effectiveState == RuntimeState::Stopped || effectiveState == RuntimeState::Failed)
            setBusyState(AppBusyState::Idle);
        return;
    }
    if (effectiveState == RuntimeState::Ready) {
        fetchManagedModels(effective);
    } else if (effectiveState == RuntimeState::Failed) {
        if (m_switching) {
            m_switching = false;
            beginManagedResolve();
            return;
        }
        setBusyState(AppBusyState::Idle);
        failResolve(describeServerFailure(effective ? effective->process : m_server), serverFailureKind(effective ? effective->process : m_server));
    } else if (effectiveState == RuntimeState::Stopping || effectiveState == RuntimeState::Stopped) {
        if (m_switching) {
            if (effectiveState == RuntimeState::Stopped) {
                m_switching = false;
                beginManagedResolve();
            }
            return;
        }
        setBusyState(AppBusyState::Idle);
        failResolve(tr("Server stopped"), RuntimeError::ServerStartFailed);
    }
}

void RuntimeController::beginRoleSwitch()
{
    m_switching = true;
    setBusyState(AppBusyState::StartingRuntime);
    setLoadProgressPercent(-1);
    setStatusMessage(formatTaskMessage(TaskMessage::SwitchingToModel, m_resolveRole));
    const ServerLaunchConfig wanted = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, m_resolveRole);
    ManagedServerPool::Slot *target = m_pool.acquireSlotFor(wanted, m_resolveRole);
    m_activeSlot = target;
    if (!target || !target->process) {
        m_switching = false;
        beginManagedResolve();
        return;
    }
    target->process->stop();  // Stopped → onServerStateForResolve → beginManagedResolve
}

ResolvedConnection RuntimeController::buildManagedConnection(ManagedServerPool::Slot *slot, bool assignSlotId) const
{
    ManagedServerPool::Slot *effective = slot ? slot : (m_activeSlot ? m_activeSlot : m_pool.primarySlot());
    LlamaServerProcess *proc = effective ? effective->process : m_server;
    const ServerLaunchConfig &cfg = effective && effective->hasStartedConfig ? effective->startedConfig : m_startedConfig;
    const QString &role = effective && !effective->startedTask.isEmpty() ? effective->startedTask : m_startedRole;

    ResolvedConnection conn;
    const int port = proc ? proc->resolvedPort() : m_settings.launchPort();
    QUrl url;
    url.setScheme(QStringLiteral("http"));
    url.setHost(m_settings.launchHost());
    url.setPort(port);
    conn.baseUrl = url.toString();
    if (proc) {
        conn.apiKey = proc->authToken();
    } else {
        const RuntimePaths paths = m_installedState ? m_installedState->paths() : currentPaths();
        conn.apiKey = ServerOwner::read(ManagedServerPool::ownerFilePath(paths, effective ? effective->id : 0)).token;
    }
    if (!cfg.modelAlias.isEmpty())
        conn.modelId = cfg.modelAlias;
    else if (const ModelTaskBinding *binding = m_models.binding(m_settings.modelIdForTask(role), role))
        conn.modelId = binding->alias;
    if (conn.modelId.isEmpty())
        conn.modelId = managedAlias();
    conn.connectionTimeoutMs = m_settings.connectionTimeoutMs();
    conn.responseTimeoutMs = m_settings.responseTimeoutMs();
    if (assignSlotId && effective)
        conn.slotId = effective->assignSlotId();
    return conn;
}

void RuntimeController::fetchManagedModels(ManagedServerPool::Slot *slot)
{
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply.clear();
    }
    ManagedServerPool::Slot *effective = slot ? slot : (m_activeSlot ? m_activeSlot : m_pool.primarySlot());
    const quint64 generation = ++m_modelsGeneration;
    const ResolvedConnection conn = buildManagedConnection(effective, false);
    m_modelsBaseUrl = conn.baseUrl;
    if (!m_modelsNet)
        m_modelsNet = new QNetworkAccessManager(this);

    HttpClient::Options options;
    options.timeoutMs = kModelsRequestTimeoutMs;
    if (!conn.apiKey.isEmpty())
        options.authorization = "Bearer " + conn.apiKey.toUtf8();
    QNetworkRequest req = HttpClient::makeRequest(QUrl(m_modelsBaseUrl + QStringLiteral("/v1/models")), options);
    QNetworkReply *reply = m_modelsNet->get(req);
    m_modelsReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, effective]() { onModelsReply(reply, generation, effective); });
}

void RuntimeController::onModelsReply(QNetworkReply *reply, quint64 generation, ManagedServerPool::Slot *slot)
{
    if (m_modelsReply == reply)
        m_modelsReply.clear();
    reply->deleteLater();
    if (generation != m_modelsGeneration || !m_resolveInProgress)
        return;

    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || code < 200 || code >= 300) {
        setBusyState(AppBusyState::Idle);
        failResolve(tr("Failed to query /v1/models: %1").arg(reply->errorString()), RuntimeError::NoAnswer);
        return;
    }

    QJsonArray data;
    QString parseError;
    if (!LlamaServerProcess::parseModelsResponse(reply->readAll(), data, &parseError)) {
        setBusyState(AppBusyState::Idle);
        failResolve(tr("Server returned a malformed /v1/models response: %1").arg(parseError), RuntimeError::RequestRejected);
        return;
    }
    if (data.isEmpty()) {
        setBusyState(AppBusyState::Idle);
        failResolve(tr("Server advertised no models via /v1/models. "
                       "Select a model in Settings → Models"),
                    RuntimeError::ModelMissing);
        return;
    }

    const QString alias = buildManagedConnection(slot, false).modelId;
    QString modelId;
    for (const QJsonValue &v : data) {
        if (v.toObject().value(QStringLiteral("id")).toString() == alias) {
            modelId = alias;
            break;
        }
    }
    if (modelId.isEmpty())
        modelId = data.first().toObject().value(QStringLiteral("id")).toString();

    ResolvedConnection conn = buildManagedConnection(slot, true);
    conn.modelId = modelId;
    m_pool.touch(slot);
    setBusyState(AppBusyState::Idle);
    completeResolve(std::move(conn));
}

QString RuntimeController::describeServerFailure(const LlamaServerProcess *server) const
{
    return ServerDiagnostics::describeServerFailure(server ? server : m_server);
}

RuntimeError RuntimeController::serverFailureKind(const LlamaServerProcess *server) const
{
    const LlamaServerProcess *effective = server ? server : m_server;
    if (!effective)
        return RuntimeError::ServerStartFailed;
    return ServerDiagnostics::classifyServerError(effective->lastError());
}

QString RuntimeController::startServer()
{
    const QString role = firstManagedRole();
    if (role.isEmpty())
        return tr("No task uses the managed runtime");
    return startServer(role);
}

QString RuntimeController::startServer(const QString &task)
{
    auto refuse = [this](const QString &message, RuntimeError failure) {
        setStatusMessage(message);
        m_startFailure = failure;
        return message;
    };

    m_startFailure = RuntimeError::Unknown;

    const QString program = m_settings.serverPath().trimmed();
    if (program.isEmpty())
        return refuse(tr("No server binary selected"), RuntimeError::RuntimeMissing);
    const QFileInfo fi(program);
    if (!fi.exists())
        return refuse(tr("File not found: %1").arg(program), RuntimeError::RuntimeMissing);
    if (m_lockedOut)
        return refuse(tr("Another instance is already running"), RuntimeError::InstanceRunning);

    if (m_pool.maxConcurrentServers() == 1 && m_server && (m_server->state() == RuntimeState::Starting || m_server->state() == RuntimeState::Ready || m_server->state() == RuntimeState::Stopping))
        return refuse(tr("Server is already running"), RuntimeError::ServerStartFailed);

    const QString launchHost = m_settings.launchHost();
    if (!ServerDiagnostics::isLoopbackHost(launchHost) && !m_settings.allowNonLoopback())
        return refuse(tr("Host %1 is not allowed: the server is available only locally. "
                         "To allow a non-loopback host, enable the allowNonLoopback setting")
                          .arg(launchHost),
                      RuntimeError::Unknown);

    if (modeForRole(task) == ConnectionMode::Managed) {
        RuntimeError configFailure = RuntimeError::Unknown;
        const QString roleError = roleConfigError(task, &configFailure);
        if (!roleError.isEmpty()) {
            setStatusMessage(roleError);
            m_startFailure = configFailure;
            return roleError;
        }
    }

    RuntimePaths paths = m_installedState ? m_installedState->paths() : currentPaths();
    paths.ensureDirectories();
    const quint64 generation = ++m_startGeneration;
    const QString cacheDir = paths.cacheDir();
    setStatusMessage(tr("Probing %1…").arg(fi.fileName()));

    auto *watcher = new QFutureWatcher<ProbeResult>(this);
    connect(watcher, &QFutureWatcher<ProbeResult>::finished, this, [this, watcher, task, program, generation]() {
        const ProbeResult probe = watcher->result();
        watcher->deleteLater();
        if (generation != m_startGeneration)
            return;  // cancelled or superseded by a newer start
        finishStartServer(task, program, probe);
    });
    watcher->setFuture(QtConcurrent::run([program, cacheDir]() { return RuntimeLocator::probeCached(program, cacheDir, kProbeTimeoutMs); }));
    return QString();
}

void RuntimeController::finishStartServer(const QString &task, const QString &program, const ProbeResult &probe)
{
    if (!probe.ok) {
        setStatusMessage(probe.error);
        if (m_resolveInProgress) {
            setBusyState(AppBusyState::Idle);
            failResolve(probe.error, RuntimeError::ServerStartFailed);
        }
        return;
    }

    const QFileInfo fi(program);
    RuntimePaths paths = m_installedState ? m_installedState->paths() : currentPaths();
    paths.ensureDirectories();

    ServerLaunchConfig cfg = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, task);
    cfg.program = program;
    QStringList args = cfg.toArguments(probe.capabilities);

    ManagedServerPool::Slot *slot = m_pool.acquireSlotFor(cfg, task);
    m_activeSlot = slot;

    LlamaServerProcess::Options opts;
    opts.program = program;
    opts.arguments = args;
    opts.workingDirectory = fi.absolutePath();
    opts.host = m_settings.launchHost();
    opts.port = m_pool.portForSlot(slot, m_settings.launchPort());
    opts.startupTimeoutMs = m_settings.startupTimeoutMs();
    opts.autoRestart = m_settings.autoRestart();
    opts.logFile = ManagedServerPool::logFilePath(paths, slot->id);
    opts.ownerJsonPath = ManagedServerPool::ownerFilePath(paths, slot->id);
    opts.stopOnExit = m_settings.stopOnExit();

    if (!slot->process) {
        slot->process = new LlamaServerProcess(opts, this);
        connect(slot->process, &LlamaServerProcess::stateChanged, this, [this, slot]() { onSlotStateChanged(slot); });
        if (slot->id == 0) {
            m_server = slot->process;
            connect(m_server, &LlamaServerProcess::statusMessageChanged, this, [this]() { setStatusMessage(m_server->statusMessage()); });
            connect(m_server, &LlamaServerProcess::loadProgressChanged, this, [this]() { setLoadProgressPercent(m_server->loadProgressPercent()); });
            emit serverChanged();
        }
    } else {
        slot->process->setOptions(opts);
    }

    setBusyState(AppBusyState::StartingRuntime);
    setLoadProgressPercent(-1);
    const quint64 resolveGen = m_resolveGeneration;
    slot->startedConfig = cfg;
    slot->startedConfig.program = program;
    slot->startedTask = task;
    slot->hasStartedConfig = true;
    slot->parallelSlots = ManagedServerPool::parallelSlotCount(cfg);
    slot->nextSlotIndex = 0;
    m_pool.touch(slot);
    if (slot->id == 0) {
        m_startedConfig = slot->startedConfig;
        m_startedRole = task;
        m_hasStartedConfig = true;
    }
    const QString err = slot->process->start();
    if (!err.isEmpty()) {
        slot->hasStartedConfig = false;
        if (slot->id == 0) {
            m_hasStartedConfig = false;
            setState(RuntimeState::Failed);
        }
        setBusyState(AppBusyState::Idle);
        setStatusMessage(err);
        if (m_resolveInProgress && m_resolveGeneration == resolveGen)
            failResolve(err, RuntimeError::ServerStartFailed);
        return;
    }
    if (slot->process->state() == RuntimeState::Failed) {
        slot->hasStartedConfig = false;
        if (slot->id == 0)
            m_hasStartedConfig = false;
        setBusyState(AppBusyState::Idle);
        const QString fail = describeServerFailure(slot->process);
        setStatusMessage(fail);
        if (m_resolveInProgress && m_resolveGeneration == resolveGen)
            failResolve(fail, serverFailureKind(slot->process));
        return;
    }
    if (slot->id == 0)
        setState(RuntimeState::Starting);
    recomputeLaunchConfigDirty();
    setStatusMessage(tr("Starting server…"));
}

void RuntimeController::stopServer()
{
    ++m_startGeneration;
    ++m_modelsGeneration;
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply.clear();
    }
    if (m_pool.allProcesses().isEmpty())
        return;
    cancelPendingRestart();
    setBusyState(AppBusyState::StoppingRuntime);
    m_pool.stopAll();
    setLoadProgressPercent(-1);
    setBusyState(AppBusyState::Idle);
}

void RuntimeController::cancelPendingRestart()
{
    if (m_restartConn) {
        disconnect(m_restartConn);
        m_restartConn = QMetaObject::Connection();
    }
}

void RuntimeController::restartServer()
{
    // Restart brings back the server for the task it was serving: the dirty
    // comparison is per started task, so restarting with a default task here
    // would silently move the server onto a different task's model.
    if (!m_hasStartedConfig && !hasManagedTasks())
        return;
    const QString role = m_hasStartedConfig ? m_startedRole : firstManagedRole();
    if (m_server && m_server->state() != RuntimeState::Stopped) {
        setBusyState(AppBusyState::StoppingRuntime);
        setStatusMessage(tr("Stopping…"));
        cancelPendingRestart();
        m_restartConn = connect(m_server, &LlamaServerProcess::stateChanged, this, [this, role]() {
            if (m_server->state() != RuntimeState::Stopped)
                return;
            cancelPendingRestart();
            setBusyState(AppBusyState::Idle);
            const QString err = startServer(role);
            if (!err.isEmpty())
                setStatusMessage(err);
        });
        m_server->stop();
        return;
    }
    const QString err = startServer(role);
    if (!err.isEmpty())
        setStatusMessage(err);
}

QString RuntimeController::launchCommandPreview()
{
    if (!hasManagedTasks())
        return QString();
    const QString program = m_settings.serverPath().trimmed();
    if (program.isEmpty())
        return QString();
    const RuntimePaths paths = m_installedState ? m_installedState->paths() : currentPaths();
    ProbeResult probe;
    RuntimeLocator::cachedProbe(program, paths.cacheDir(), probe);
    ServerLaunchConfig cfg = ServerLaunchConfig::fromSettings(m_settings, m_launchProfiles, firstManagedRole());
    cfg.program = program;
    return cfg.toDisplayCommand(probe.ok ? probe.capabilities : ServerCapabilities{});
}

QVariantMap RuntimeController::estimateModelMemory(const QString &modelPath, const QString &role)
{
    const QString resolved = m_tasks.canonical(role);
    const QString task = role.isEmpty() ? m_tasks.defaultTask() : (resolved.isEmpty() ? role : resolved);
    const QString modelId = m_settings.modelIdForTask(task);
    const LaunchProfile launch = m_launchProfiles.activeProfile(modelId, task);
    const QString mmprojPath = m_settings.projectorPathForTask(task).trimmed();

    const ModelDescriptor *descriptor = m_models.find(modelId);
    ModelMemoryShape shape;
    bool valid = false;
    QString error;
    if (descriptor && descriptor->memory.valid) {
        shape = shapeFromCard(descriptor->memory);
        valid = true;
    } else {
        shape = shapeFromFile(modelPath, &valid, &error);
    }
    shape.weightsBytes = QFileInfo(modelPath).size();
    shape.projectorBytes = mmprojPath.isEmpty() ? 0 : QFileInfo(mmprojPath).size();

    const int visionTokens = descriptor ? m_models.visionTokensFor(*descriptor, task) : 0;
    const ModelMemoryBudget budget = budgetFromLaunch(launch, visionTokens);
    const bool cpuOffload = descriptor && descriptor->memory.valid && descriptor->memory.cpuOffload;
    return buildMemoryEstimateReport(shape, budget, valid, error, cpuOffload, kMemoryBudgetFactor);
}

void RuntimeController::cancelPendingStart()
{
    if (!hasManagedTasks())
        return;
    if (!m_resolveInProgress && m_deferredResolves.empty())
        return;

    setBusyState(AppBusyState::Idle);
    ++m_startGeneration;
    ++m_modelsGeneration;
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply.clear();
    }
    const QString message = tr("Server start cancelled");

    const auto deferred = std::move(m_deferredResolves);
    m_deferredResolves.clear();

    if (m_resolveInProgress) {
        ManagedServerPool::Slot *slot = m_activeSlot ? m_activeSlot : m_pool.primarySlot();
        failResolve(message);
        if (slot && slot->process && slot->process->state() == RuntimeState::Starting) {
            slot->process->stop();
            setLoadProgressPercent(-1);
        }
    }

    ResolvedConnection fail;
    fail.error = message;
    deliverCallbacks(deferred, fail);
    setStatusMessage(tr("Stopped"));
}

void RuntimeController::shutdownSync()
{
    ++m_startGeneration;
    ++m_modelsGeneration;
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply.clear();
    }
    cancelPendingRestart();
    m_pool.shutdownAllSync(kShutdownTimeoutMs);
}

void RuntimeController::retranslate()
{
    m_pool.retranslateAll();
}

}  // namespace gladllm