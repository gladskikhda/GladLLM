#pragma once

#include <memory>

#include <QObject>
#include <QString>

#include "gladllm/ConnectionProbe.h"
#include "gladllm/InstalledState.h"
#include "gladllm/KnownModels.h"
#include "gladllm/LaunchProfileStore.h"
#include "gladllm/ModelInstaller.h"
#include "gladllm/RuntimeController.h"
#include "gladllm/RuntimeInstaller.h"
#include "gladllm/RuntimeLog.h"
#include "gladllm/SecretProvider.h"
#include "gladllm/SingleInstanceGuard.h"
#include "gladllm/TaskRegistry.h"

namespace gladllm {

class RuntimeSettings;

struct RuntimeHostOptions {
    bool useSingleInstanceGuard = true;
    bool cleanupStagingOnStart = true;
    SecretProvider secretProvider;
    TaskMessageHandler taskMessageHandler;
};

class RuntimeHost : public QObject
{
    Q_OBJECT

public:
    explicit RuntimeHost(RuntimeSettings &settings, TaskRegistry tasks, KnownModels models, RuntimeHostOptions options = {}, QObject *parent = nullptr);
    ~RuntimeHost() override;

    void setSecretProvider(const SecretProvider &provider);
    void setTaskMessageHandler(const TaskMessageHandler &handler);

    bool soleInstance() const { return m_soleInstance; }
    const QString &singleInstanceError() const { return m_singleInstanceError; }

    TaskRegistry &tasks() { return m_tasks; }
    const TaskRegistry &tasks() const { return m_tasks; }
    KnownModels &knownModels() { return m_knownModels; }
    const KnownModels &knownModels() const { return m_knownModels; }
    InstalledState &installedState() { return m_installedState; }
    LaunchProfileStore &launchProfiles() { return m_launchProfiles; }
    RuntimeController &runtime() { return m_runtime; }
    RuntimeInstaller &runtimeInstaller() { return m_runtimeInstaller; }
    ModelInstaller &modelInstaller() { return m_modelInstaller; }
    ConnectionProbe &connectionProbe() { return m_connectionProbe; }
    RuntimeLog &runtimeLog() { return m_runtimeLog; }

    void retranslate();
    void shutdown();

private:
    bool prepareAndAcquire(RuntimeSettings &settings, const RuntimeHostOptions &options);

    TaskRegistry m_tasks;
    KnownModels m_knownModels;
    bool m_soleInstance = true;
    QString m_singleInstanceError;
    std::unique_ptr<SingleInstanceGuard> m_instanceGuard;
    InstalledState m_installedState;
    LaunchProfileStore m_launchProfiles;
    RuntimeController m_runtime;
    RuntimeInstaller m_runtimeInstaller;
    ModelInstaller m_modelInstaller;
    ConnectionProbe m_connectionProbe;
    RuntimeLog m_runtimeLog;
    bool m_shutDown = false;
};

}  // namespace gladllm
