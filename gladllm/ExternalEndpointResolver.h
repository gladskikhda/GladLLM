#pragma once

#include <QHash>
#include <QObject>
#include <QString>

#include <functional>

#include "gladllm/ResolvedConnection.h"
#include "gladllm/SecretProvider.h"

namespace gladllm {

class RuntimeSettings;

class ExternalEndpointResolver : public QObject
{
    Q_OBJECT

public:
    explicit ExternalEndpointResolver(RuntimeSettings &settings, QObject *parent = nullptr);

    void setSecretProvider(const SecretProvider &provider);
    const SecretProvider &secretProvider() const { return m_secretProvider; }

    ResolvedConnection resolve(const QString &task) const;
    void resolveReady(QObject *context, const QString &task, const std::function<void(const ResolvedConnection &)> &onResolved);
    void invalidateCache();

private:
    RuntimeSettings &m_settings;
    SecretProvider m_secretProvider;
    QHash<QString, ResolvedConnection> m_resolvedCache;
    QHash<QString, QHash<QString, int>> m_externalContextSizes;
    quint64 m_cacheEpoch = 0;
};

}  // namespace gladllm
