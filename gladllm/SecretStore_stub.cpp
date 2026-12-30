#include "gladllm/SecretStore.h"

#include <QCoreApplication>

namespace gladllm {

bool secretStoreBackendAvailable()
{
    return false;
}

QString secretStoreBackendName()
{
    return {};
}

SecretStore::Status secretStoreBackendExists(const QString &)
{
    secretStoreSetError(QCoreApplication::translate("SecretStore", "No OS secret store backend was compiled in"));
    return SecretStore::Status::Unavailable;
}

SecretStore::Status secretStoreBackendRead(const QString &, QString *)
{
    secretStoreSetError(QCoreApplication::translate("SecretStore", "No OS secret store backend was compiled in"));
    return SecretStore::Status::Unavailable;
}

SecretStore::Status secretStoreBackendWrite(const QString &, const QString &)
{
    secretStoreSetError(QCoreApplication::translate("SecretStore", "No OS secret store backend was compiled in"));
    return SecretStore::Status::Unavailable;
}

SecretStore::Status secretStoreBackendRemove(const QString &)
{
    secretStoreSetError(QCoreApplication::translate("SecretStore", "No OS secret store backend was compiled in"));
    return SecretStore::Status::Unavailable;
}

}  // namespace gladllm
