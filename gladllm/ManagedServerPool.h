#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <memory>
#include <vector>

#include "gladllm/ServerLaunchConfig.h"

namespace gladllm {

class LlamaServerProcess;
class RuntimePaths;

class ManagedServerPool : public QObject
{
    Q_OBJECT

public:
    struct Slot {
        int id = 0;
        LlamaServerProcess *process = nullptr;
        ServerLaunchConfig startedConfig;
        QString startedTask;
        bool hasStartedConfig = false;
        int parallelSlots = 1;
        int nextSlotIndex = 0;
        qint64 lastUsedMs = 0;

        int assignSlotId();
    };

    explicit ManagedServerPool(QObject *parent = nullptr);
    ~ManagedServerPool() override;

    int maxConcurrentServers() const { return m_maxServers; }
    void setMaxConcurrentServers(int maxServers);

    static int parallelSlotCount(const ServerLaunchConfig &config);
    static bool configsCompatible(const ServerLaunchConfig &running, const QString &runningTask, const ServerLaunchConfig &wanted, const QString &wantedTask);
    static QString ownerFilePath(const RuntimePaths &paths, int slotId);
    static QString logFilePath(const RuntimePaths &paths, int slotId);

    Slot *primarySlot() const;
    Slot *slotForTask(const QString &task) const;
    Slot *findMatchingSlot(const ServerLaunchConfig &cfg, const QString &task) const;
    Slot *acquireSlotFor(const ServerLaunchConfig &cfg, const QString &task);
    Slot *ensurePrimarySlot();
    int portForSlot(const Slot *slot, int configuredPort) const;
    void touch(Slot *slot);

    QList<LlamaServerProcess *> allProcesses() const;
    const std::vector<std::unique_ptr<Slot>> &slotsList() const { return m_slots; }

    void stopAll();
    void shutdownAllSync(unsigned baseTimeoutMs);
    void retranslateAll();

private:
    Slot *createSlot();

    int m_maxServers = 1;
    int m_nextId = 0;
    qint64 m_clock = 0;
    std::vector<std::unique_ptr<Slot>> m_slots;
};

}  // namespace gladllm
