#include "gladllm/ManagedServerPool.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

#include "gladllm/LlamaServerProcess.h"
#include "gladllm/RuntimePaths.h"

namespace gladllm {

int ManagedServerPool::Slot::assignSlotId()
{
    if (parallelSlots <= 1)
        return -1;
    const int id = nextSlotIndex % parallelSlots;
    nextSlotIndex = (nextSlotIndex + 1) % parallelSlots;
    return id;
}

ManagedServerPool::ManagedServerPool(QObject *parent) : QObject(parent) {}

ManagedServerPool::~ManagedServerPool() = default;

void ManagedServerPool::setMaxConcurrentServers(int maxServers)
{
    m_maxServers = (std::max)(1, maxServers);
}

int ManagedServerPool::parallelSlotCount(const ServerLaunchConfig &config)
{
    for (const LaunchParameter &p : config.parameters) {
        QString bare = p.name;
        while (bare.startsWith(u'-'))
            bare.remove(0, 1);
        if (bare == QLatin1String("parallel") && p.kind == LaunchValueKind::Number) {
            const int n = static_cast<int>(p.value.toDouble());
            if (n >= 1)
                return n;
        }
    }
    return 1;
}

bool ManagedServerPool::configsCompatible(const ServerLaunchConfig &running, const QString &runningTask, const ServerLaunchConfig &wanted, const QString &wantedTask)
{
    const QString wantModel = wanted.modelPath.trimmed();
    if (wantModel.isEmpty())
        return true;
    if (running.modelPath.trimmed() != wantModel || running.mmprojPath.trimmed() != wanted.mmprojPath.trimmed() || running.draftPath.trimmed() != wanted.draftPath.trimmed())
        return false;
    if (runningTask == wantedTask)
        return true;

    ServerLaunchConfig a = running;
    ServerLaunchConfig b = wanted;
    a.program.clear();
    b.program.clear();
    a.modelAlias.clear();
    b.modelAlias.clear();
    a.port = 0;
    b.port = 0;
    return a == b;
}

QString ManagedServerPool::ownerFilePath(const RuntimePaths &paths, int slotId)
{
    const QString name = slotId == 0 ? QStringLiteral("owner.json") : QStringLiteral("owner-%1.json").arg(slotId);
    return QDir(paths.runtimeDir()).filePath(name);
}

QString ManagedServerPool::logFilePath(const RuntimePaths &paths, int slotId)
{
    if (slotId == 0)
        return paths.serverLogPath();
    const QFileInfo fi(paths.serverLogPath());
    return QDir(fi.absolutePath()).filePath(QStringLiteral("%1-%2.%3").arg(fi.completeBaseName(), QString::number(slotId), fi.suffix()));
}

ManagedServerPool::Slot *ManagedServerPool::createSlot()
{
    auto slot = std::make_unique<Slot>();
    slot->id = m_nextId++;
    slot->lastUsedMs = ++m_clock;
    Slot *raw = slot.get();
    m_slots.push_back(std::move(slot));
    return raw;
}

ManagedServerPool::Slot *ManagedServerPool::primarySlot() const
{
    return m_slots.empty() ? nullptr : m_slots.front().get();
}

ManagedServerPool::Slot *ManagedServerPool::ensurePrimarySlot()
{
    return m_slots.empty() ? createSlot() : m_slots.front().get();
}

ManagedServerPool::Slot *ManagedServerPool::slotForTask(const QString &task) const
{
    Slot *best = nullptr;
    for (const auto &s : m_slots) {
        if (!s->hasStartedConfig || !s->process)
            continue;
        const RuntimeState st = s->process->state();
        if (st != RuntimeState::Ready && st != RuntimeState::Starting)
            continue;
        if (s->startedTask == task && (!best || s->lastUsedMs > best->lastUsedMs))
            best = s.get();
    }
    return best;
}

ManagedServerPool::Slot *ManagedServerPool::findMatchingSlot(const ServerLaunchConfig &cfg, const QString &task) const
{
    Slot *best = nullptr;
    for (const auto &s : m_slots) {
        if (!s->hasStartedConfig || !s->process)
            continue;
        const RuntimeState st = s->process->state();
        if (st != RuntimeState::Ready && st != RuntimeState::Starting)
            continue;
        if (configsCompatible(s->startedConfig, s->startedTask, cfg, task)) {
            if (!best || s->lastUsedMs > best->lastUsedMs)
                best = s.get();
        }
    }
    return best;
}

ManagedServerPool::Slot *ManagedServerPool::acquireSlotFor(const ServerLaunchConfig &cfg, const QString &task)
{
    if (Slot *match = findMatchingSlot(cfg, task))
        return match;

    for (const auto &s : m_slots) {
        if (!s->hasStartedConfig)
            return s.get();
        if (!s->process)
            return s.get();
        const RuntimeState st = s->process->state();
        if (st == RuntimeState::Stopped || st == RuntimeState::Failed || st == RuntimeState::NotConfigured)
            return s.get();
    }

    if (static_cast<int>(m_slots.size()) < m_maxServers)
        return createSlot();

    Slot *lru = m_slots.front().get();
    for (const auto &s : m_slots) {
        if (s->lastUsedMs < lru->lastUsedMs)
            lru = s.get();
    }
    return lru;
}

int ManagedServerPool::portForSlot(const Slot *slot, int configuredPort) const
{
    if (configuredPort <= 0)
        return 0;
    for (const auto &s : m_slots) {
        if (s.get() == slot || !s->process)
            continue;
        const RuntimeState st = s->process->state();
        if (st == RuntimeState::Ready || st == RuntimeState::Starting) {
            if (s->process->resolvedPort() == configuredPort || s->startedConfig.port == configuredPort)
                return 0;
        }
    }
    return configuredPort;
}

void ManagedServerPool::touch(Slot *slot)
{
    if (slot)
        slot->lastUsedMs = ++m_clock;
}

QList<LlamaServerProcess *> ManagedServerPool::allProcesses() const
{
    QList<LlamaServerProcess *> out;
    for (const auto &s : m_slots) {
        if (s->process)
            out.append(s->process);
    }
    return out;
}

void ManagedServerPool::stopAll()
{
    for (const auto &s : m_slots) {
        if (s->process)
            s->process->stop();
    }
}

void ManagedServerPool::shutdownAllSync(unsigned baseTimeoutMs)
{
    for (const auto &s : m_slots) {
        if (s->process)
            s->process->shutdownSync(baseTimeoutMs);
    }
}

void ManagedServerPool::retranslateAll()
{
    for (const auto &s : m_slots) {
        if (s->process)
            s->process->retranslate();
    }
}

}  // namespace gladllm
