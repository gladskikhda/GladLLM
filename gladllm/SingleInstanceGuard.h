#pragma once

#include <QLockFile>
#include <QObject>
#include <QString>

namespace gladllm {

class SingleInstanceGuard : public QObject
{
    Q_OBJECT

public:
    enum class Error {
        None,
        AlreadyRunning,
        PermissionDenied,
        Unknown,
    };
    Q_ENUM(Error)

    explicit SingleInstanceGuard(QString lockFilePath, QObject *parent = nullptr);

    bool tryAcquire(QString &errorMessage);
    void release();

    bool holdsLock() const { return m_holdsLock; }
    Error lastError() const { return m_lastError; }
    const QString &lastErrorMessage() const { return m_lastErrorMessage; }

private:
    QString m_lockFilePath;
    QLockFile m_lockFile;
    bool m_holdsLock = false;
    Error m_lastError = Error::None;
    QString m_lastErrorMessage;
};

}  // namespace gladllm