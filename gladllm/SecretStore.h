#pragma once

#include <functional>

#include <QString>
#include <QStringList>

#include "gladllm/SecretProvider.h"

namespace gladllm {

class SecretStore
{
public:
    using Status = SecretStatus;

    struct ReadResult {
        Status status = Status::NotFound;
        QString value;
        QString error;
    };

    static void setServiceName(const QString &serviceName);
    static QString serviceName();

    static void setCredentialPrefix(const QString &prefix);
    static QString credentialPrefix();

    static QString backendName();
    static bool isAvailable();
    static bool exists(const QString &id);

    static bool read(const QString &id, QString *value, QString *error = nullptr);
    static ReadResult read(const QString &id);
    static bool write(const QString &id, const QString &value);
    static bool remove(const QString &id);
    static bool readFirst(const QStringList &ids, QString *value, QString *error = nullptr);

    static QString lastError();
    static Status lastStatus();
    static void forgetAllCached();

    static SecretProvider makeDefaultProvider(const QString &namespacePrefix = QString(), std::function<QString(const QString &)> taskKeyMapper = {});
};

void secretStoreSetError(const QString &message);

bool secretStoreBackendAvailable();
QString secretStoreBackendName();
SecretStore::Status secretStoreBackendExists(const QString &id);
SecretStore::Status secretStoreBackendRead(const QString &id, QString *value);
SecretStore::Status secretStoreBackendWrite(const QString &id, const QString &value);
SecretStore::Status secretStoreBackendRemove(const QString &id);

}  // namespace gladllm
