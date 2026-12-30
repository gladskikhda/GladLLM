#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

namespace gladllm {

class RuntimeSettings : public QObject
{
    Q_OBJECT

public:
    explicit RuntimeSettings(QObject *parent = nullptr) : QObject(parent) {}
    ~RuntimeSettings() override = default;

    virtual QString runtimeRootDir() const = 0;
    virtual QString runtimeModelsDir() const = 0;

    virtual QString serverPath() const = 0;
    virtual void setServerPath(const QString &path) = 0;
    virtual QString runtimeBackend() const = 0;
    virtual void setRuntimeBackend(const QString &backend) = 0;
    virtual QString installedBuild() const = 0;
    virtual void setInstalledBuild(const QString &build) = 0;
    virtual QString runtimeChannel() const { return QStringLiteral("stable"); }
    virtual void setRuntimeChannel(const QString &) {}
    virtual QString installedTag() const { return {}; }
    virtual void setInstalledTag(const QString &) {}

    virtual QString launchProfileId() const = 0;
    virtual void setLaunchProfileId(const QString &id) = 0;
    virtual QString launchHost() const { return QStringLiteral("127.0.0.1"); }
    virtual int launchPort() const { return 0; }
    virtual int startupTimeoutMs() const { return 180000; }
    virtual bool autoStart() const { return false; }
    virtual bool startOnDemand() const { return true; }
    virtual bool stopOnExit() const { return true; }
    virtual bool autoRestart() const { return true; }
    virtual bool allowNonLoopback() const { return false; }

    virtual int connectionTimeoutMs() const { return 5000; }
    virtual int responseTimeoutMs() const { return 600000; }

    virtual QStringList managedTasks() const = 0;
    virtual bool isManagedTask(const QString &task) const = 0;
    virtual QString modelRecipeId() const { return {}; }
    virtual QString modelIdForTask(const QString &task) const = 0;
    virtual QString modelNameForTask(const QString &task) const = 0;
    virtual QString baseUrlForTask(const QString &task) const = 0;
    virtual QString modelPathForTask(const QString &task) const = 0;
    virtual void setModelPathForTask(const QString &task, const QString &path) = 0;
    virtual QString projectorPathForTask(const QString &) const { return {}; }
    virtual void setProjectorPathForTask(const QString &, const QString &) {}
    virtual QString draftPathForTask(const QString &) const { return {}; }
    virtual void setDraftPathForTask(const QString &, const QString &) {}

    virtual QString selectedQuant(const QString &modelId) const = 0;
    virtual void setSelectedQuant(const QString &modelId, const QString &quantId) = 0;
    virtual void activateRepository(const QString &repo, const QString &task) = 0;
    virtual void save() = 0;

signals:
    void changed();
};

}  // namespace gladllm
