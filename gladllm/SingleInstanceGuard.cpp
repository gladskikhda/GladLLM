#include "gladllm/SingleInstanceGuard.h"

#include "gladllm/HostInfo.h"

namespace gladllm {

SingleInstanceGuard::SingleInstanceGuard(QString lockFilePath, QObject *parent) : QObject(parent), m_lockFilePath(std::move(lockFilePath)), m_lockFile(m_lockFilePath) {}

bool SingleInstanceGuard::tryAcquire(QString &errorMessage)
{
    if (m_holdsLock) {
        m_lastError = Error::None;
        m_lastErrorMessage.clear();
        errorMessage.clear();
        return true;
    }
    if (m_lockFile.tryLock(0)) {
        m_holdsLock = true;
        m_lastError = Error::None;
        m_lastErrorMessage.clear();
        errorMessage.clear();
        return true;
    }
    switch (m_lockFile.error()) {
    case QLockFile::LockFailedError:
        m_lastError = Error::AlreadyRunning;
        m_lastErrorMessage = tr("Another %1 instance is already running; local server operations are disabled.").arg(applicationName());
        break;
    case QLockFile::PermissionError:
        m_lastError = Error::PermissionDenied;
        m_lastErrorMessage = tr("Cannot create instance lock file (permission denied): %1").arg(m_lockFilePath);
        break;
    case QLockFile::UnknownError:
    case QLockFile::NoError:
        m_lastError = Error::Unknown;
        m_lastErrorMessage = tr("Failed to acquire instance lock file: %1").arg(m_lockFilePath);
        break;
    }
    errorMessage = m_lastErrorMessage;
    return false;
}

void SingleInstanceGuard::release()
{
    if (m_holdsLock) {
        m_lockFile.unlock();
        m_holdsLock = false;
    }
}

}  // namespace gladllm