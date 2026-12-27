#include "gladllm/DownloadGroup.h"

#include "gladllm/DownloadManager.h"

#include <algorithm>

namespace gladllm {

DownloadGroup::DownloadGroup(DownloadManager *manager, QObject *parent) : QObject(parent), m_manager(manager)
{
    connect(manager, &DownloadManager::progressChanged, this, &DownloadGroup::progressChanged);
}

void DownloadGroup::begin()
{
    m_count = 0;
    m_done = 0;
    m_failed = false;
    m_firstError.clear();
    m_settledReceivedBytes = 0;
    m_settledTotalBytes = 0;
    m_tasks.clear();
}

void DownloadGroup::addCompletedBytes(qint64 bytes)
{
    const qint64 positive = qMax<qint64>(0, bytes);
    m_settledReceivedBytes += positive;
    m_settledTotalBytes += positive;
    emit progressChanged();
}

void DownloadGroup::enqueue(const DownloadTask::Request &request)
{
    DownloadTask *task = m_manager->taskAt(m_manager->enqueue(request));
    ++m_count;
    m_tasks.append(task);
    connect(task, &DownloadTask::downloadFinished, this, [this, task](bool ok) { onOneFinished(task, ok); });
    const auto st = task->state();
    if (st == DownloadTask::State::Completed || st == DownloadTask::State::Failed || st == DownloadTask::State::Canceled)
        onOneFinished(task, st == DownloadTask::State::Completed);
}

qint64 DownloadGroup::receivedBytes() const
{
    qint64 received = m_settledReceivedBytes;
    for (const QPointer<DownloadTask> &task : m_tasks) {
        if (!task)
            continue;
        const qint64 taskTotal = task->totalBytes();
        if (taskTotal <= 0)
            continue;
        received += (std::min)(task->receivedBytes(), taskTotal);
    }
    return received;
}

qint64 DownloadGroup::totalBytes() const
{
    qint64 total = m_settledTotalBytes;
    for (const QPointer<DownloadTask> &task : m_tasks) {
        if (!task)
            continue;
        const qint64 taskTotal = task->totalBytes();
        if (taskTotal <= 0)
            continue;
        total += taskTotal;
    }
    return total;
}

double DownloadGroup::progress() const
{
    const qint64 total = totalBytes();
    if (total <= 0)
        return 0.0;
    return std::clamp(double(receivedBytes()) / double(total), 0.0, 1.0);
}

void DownloadGroup::onOneFinished(DownloadTask *task, bool ok)
{
    if (task) {
        const qint64 taskTotal = qMax<qint64>(0, task->totalBytes());
        if (ok) {
            m_settledReceivedBytes += taskTotal;
            m_settledTotalBytes += taskTotal;
        } else {
            const qint64 received = qMax<qint64>(0, task->receivedBytes());
            m_settledReceivedBytes += received;
            m_settledTotalBytes += qMax(taskTotal, received);
        }
    }
    m_tasks.removeOne(task);
    ++m_done;
    if (!ok) {
        m_failed = true;
        if (task && m_firstError.isEmpty())
            m_firstError = task->error();
    }
    emit progressChanged();
    if (m_done >= m_count)
        emit allFinished(!m_failed);
}

}  // namespace gladllm
