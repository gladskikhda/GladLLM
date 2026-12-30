#include "gladllm/ExternalEndpointResolver.h"

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>
#include <QUrl>

#include <optional>

#include "gladllm/HttpClient.h"
#include "gladllm/RuntimeSettings.h"

namespace gladllm {

namespace {

constexpr int kExternalContextTimeoutMs = 3000;

std::optional<QHash<QString, int>> fetchContextSizes(const QString &baseUrl, const QString &apiKey)
{
    if (baseUrl.isEmpty())
        return std::nullopt;
    QString root = baseUrl;
    while (root.endsWith('/'))
        root.chop(1);
    HttpClient::Options options;
    options.timeoutMs = kExternalContextTimeoutMs;
    if (!apiKey.isEmpty())
        options.authorization = "Bearer " + apiKey.toUtf8();
    const HttpClient::Response response = HttpClient::get(QUrl(root + QStringLiteral("/v1/models")), options, 5, /*allowInsecure=*/true);
    if (!response.error.isEmpty() || response.status != 200)
        return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(response.body);
    if (!doc.isObject())
        return std::nullopt;
    const QJsonArray models = doc.object().value(QStringLiteral("data")).toArray();
    QHash<QString, int> sizes;
    for (const QJsonValue &value : models) {
        const QJsonObject object = value.toObject();
        const int size = object.value(QStringLiteral("max_model_len")).toInt();
        if (size > 0)
            sizes.insert(object.value(QStringLiteral("id")).toString(), size);
    }
    return sizes;
}

struct ExternalRoleSecrets {
    QString apiKey;
    QHash<QString, int> contextSizes;
    bool contextSizesFetched = false;
    QString keyError;
    SecretStatus keyStatus = SecretStatus::Ok;
};

bool isSecretBlocked(SecretStatus status)
{
    return status == SecretStatus::Refused || status == SecretStatus::Unavailable || status == SecretStatus::Failed;
}

}  // namespace

ExternalEndpointResolver::ExternalEndpointResolver(RuntimeSettings &settings, QObject *parent) : QObject(parent), m_settings(settings) {}

void ExternalEndpointResolver::setSecretProvider(const SecretProvider &provider)
{
    m_secretProvider = provider;
    invalidateCache();
}

void ExternalEndpointResolver::invalidateCache()
{
    ++m_cacheEpoch;
    m_resolvedCache.clear();
    m_externalContextSizes.clear();
}

ResolvedConnection ExternalEndpointResolver::resolve(const QString &task) const
{
    ResolvedConnection conn;
    conn.baseUrl = m_settings.baseUrlForTask(task);
    conn.modelId = m_settings.modelNameForTask(task);
    conn.connectionTimeoutMs = m_settings.connectionTimeoutMs();
    conn.responseTimeoutMs = m_settings.responseTimeoutMs();
    return conn;
}

void ExternalEndpointResolver::resolveReady(QObject *context, const QString &task, const std::function<void(const ResolvedConnection &)> &onResolved)
{
    const auto cached = m_resolvedCache.constFind(task);
    if (cached != m_resolvedCache.constEnd()) {
        onResolved(cached.value());
        return;
    }

    ResolvedConnection conn = resolve(task);
    const SecretProvider provider = m_secretProvider;
    const bool sizesKnown = m_externalContextSizes.contains(conn.baseUrl);
    const QHash<QString, int> knownSizes = m_externalContextSizes.value(conn.baseUrl);
    const quint64 cacheEpoch = m_cacheEpoch;
    QPointer<ExternalEndpointResolver> self(this);
    QPointer<QObject> guard(context);

    auto *watcher = new QFutureWatcher<ExternalRoleSecrets>();
    connect(watcher, &QFutureWatcher<ExternalRoleSecrets>::finished, watcher, [self, watcher, conn, onResolved, task, guard, context, cacheEpoch]() mutable {
        watcher->deleteLater();
        if (self.isNull())
            return;
        const ExternalRoleSecrets secrets = watcher->result();
        conn.apiKey = secrets.apiKey;
        conn.contextSize = secrets.contextSizes.value(conn.modelId, 0);
        if (conn.apiKey.isEmpty() && isSecretBlocked(secrets.keyStatus)) {
            conn.error = tr("The API key is in the system secret store, but the store did not give it: %1").arg(secrets.keyError);
            conn.failure = RuntimeError::RequestRejected;
        } else if (cacheEpoch == self->m_cacheEpoch && secrets.contextSizesFetched) {
            self->m_externalContextSizes.insert(conn.baseUrl, secrets.contextSizes);
        }
        if (conn.error.isEmpty() && cacheEpoch == self->m_cacheEpoch)
            self->m_resolvedCache.insert(task, conn);
        if (context && guard.isNull())
            return;
        onResolved(conn);
    });
    watcher->setFuture(QtConcurrent::run([provider, task, conn, sizesKnown, knownSizes]() {
        ExternalRoleSecrets secrets;
        if (provider) {
            const SecretValue secret = provider(SecretKind::EndpointKey, task);
            secrets.apiKey = secret.value;
            secrets.keyError = secret.error;
            secrets.keyStatus = secret.status;
        }
        const bool keyBlocked = secrets.apiKey.isEmpty() && isSecretBlocked(secrets.keyStatus);
        if (sizesKnown || keyBlocked) {
            secrets.contextSizes = knownSizes;
            secrets.contextSizesFetched = sizesKnown;
        } else if (const auto fetched = fetchContextSizes(conn.baseUrl, secrets.apiKey)) {
            secrets.contextSizes = *fetched;
            secrets.contextSizesFetched = true;
        }
        return secrets;
    }));
}

}  // namespace gladllm
