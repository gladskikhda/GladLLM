#include "gladllm/RuntimeHost.h"

#include <QLockFile>

#include "gladllm/InstallTransaction.h"
#include "gladllm/RuntimePaths.h"
#include "gladllm/RuntimeSettings.h"

namespace gladllm {

RuntimeHost::RuntimeHost(RuntimeSettings &settings, TaskRegistry tasks, KnownModels models, RuntimeHostOptions options, QObject *parent)
    : QObject(parent), m_tasks(std::move(tasks)), m_knownModels(std::move(models)), m_installedState(settings), m_launchProfiles(settings, m_knownModels),
      m_runtime(settings, m_launchProfiles, m_tasks, m_knownModels, &m_installedState), m_runtimeInstaller(settings, m_installedState),
      m_modelInstaller(settings, m_runtime, m_installedState, m_tasks, m_knownModels), m_connectionProbe(settings)
#ifdef GLADLLM_HAVE_GUI
      ,
      m_runtimeLog(settings)
#endif
{
    m_soleInstance = prepareAndAcquire(settings, options);
    if (m_instanceGuard) {
        m_runtime.setSingleInstanceHeld(!m_soleInstance, m_singleInstanceError);
        m_runtime.bindSingleInstanceGuard(m_instanceGuard.get());
    }
    if (options.secretProvider)
        setSecretProvider(options.secretProvider);
    if (options.taskMessageHandler)
        setTaskMessageHandler(options.taskMessageHandler);

#ifdef GLADLLM_HAVE_GUI
    m_runtimeLog.setServer(m_runtime.server());
    connect(&m_runtime, &RuntimeController::serverChanged, this, [this]() { m_runtimeLog.setServer(m_runtime.server()); });
#endif
}

RuntimeHost::~RuntimeHost()
{
    shutdown();
}

bool RuntimeHost::prepareAndAcquire(RuntimeSettings &settings, const RuntimeHostOptions &options)
{
    const RuntimePaths paths(settings.runtimeRootDir(), settings.runtimeModelsDir());
    paths.ensureDirectories();
    if (options.cleanupStagingOnStart) {
        QLockFile lock(paths.installLockPath());
        if (lock.tryLock(0)) {
            InstallTransaction::cleanupStaging(paths, true);
            lock.unlock();
        }
    }
    if (!options.useSingleInstanceGuard)
        return true;

    m_instanceGuard = std::make_unique<SingleInstanceGuard>(paths.instanceLockPath());
    return m_instanceGuard->tryAcquire(m_singleInstanceError);
}

void RuntimeHost::setSecretProvider(const SecretProvider &provider)
{
    m_runtime.setSecretProvider(provider);
    m_modelInstaller.setSecretProvider(provider);
    m_connectionProbe.setSecretProvider(provider);
}

void RuntimeHost::setTaskMessageHandler(const TaskMessageHandler &handler)
{
    m_runtime.setTaskMessageHandler(handler);
}

void RuntimeHost::retranslate()
{
    m_runtime.retranslate();
    m_runtimeInstaller.retranslate();
    m_modelInstaller.retranslate();
}

void RuntimeHost::shutdown()
{
    if (m_shutDown)
        return;
    m_shutDown = true;
#ifdef GLADLLM_HAVE_GUI
    m_runtimeLog.setServer(nullptr);
#endif
    m_modelInstaller.shutdown();
    m_runtimeInstaller.shutdown();
    m_runtime.shutdownSync();
    if (m_instanceGuard)
        m_instanceGuard->release();
}

}  // namespace gladllm
