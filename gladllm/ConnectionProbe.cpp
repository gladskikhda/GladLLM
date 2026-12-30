#include "gladllm/ConnectionProbe.h"

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QtConcurrent>

#include "gladllm/HttpClient.h"
#include "gladllm/RuntimeSettings.h"

namespace gladllm {

namespace {

constexpr int kProbeTimeoutMs = 5000;

int countModels(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
        return 0;
    return doc.object().value(QStringLiteral("data")).toArray().size();
}

bool isSecretBlocked(SecretStatus status)
{
    return status == SecretStatus::Refused || status == SecretStatus::Unavailable || status == SecretStatus::Failed;
}

}  // namespace

ConnectionProbe::ConnectionProbe(RuntimeSettings &settings, QObject *parent) : QObject(parent), m_settings(settings) {}

void ConnectionProbe::setSecretProvider(const SecretProvider &provider)
{
    m_secretProvider = provider;
}

void ConnectionProbe::probe(const QString &baseUrl, const QString &apiKey)
{
    const quint64 generation = ++m_generation;
    if (m_activeReply) {
        m_activeReply->disconnect(this);
        m_activeReply->abort();
        m_activeReply.clear();
    }

    m_running = true;
    m_ok = false;
    m_httpStatus = 0;
    m_latencyMs = 0;
    m_modelCount = 0;
    m_errorText.clear();
    emit probeFinished();

    QString root = baseUrl.trimmed();
    while (root.endsWith(QLatin1Char('/')))
        root.chop(1);
    if (root.isEmpty()) {
        finish(false, tr("No server address"));
        return;
    }
    const QUrl url(root + QStringLiteral("/v1/models"));
    if (!url.isValid() || url.host().isEmpty()) {
        finish(false, tr("The address is not a valid URL"));
        return;
    }

    if (!apiKey.isEmpty()) {
        startRequest(url, apiKey, generation);
        return;
    }

    if (!m_secretProvider) {
        startRequest(url, QString(), generation);
        return;
    }

    // The stored key: the read can block (a locked keychain asks the user),
    // so it happens in a worker and the request follows its answer.
    const SecretProvider provider = m_secretProvider;
    auto *watcher = new QFutureWatcher<SecretValue>(this);
    connect(watcher, &QFutureWatcher<SecretValue>::finished, this, [this, watcher, url, generation]() {
        watcher->deleteLater();
        if (generation != m_generation)
            return;
        const SecretValue secret = watcher->result();
        if (isSecretBlocked(secret.status)) {
            finish(false, secret.error.isEmpty() ? tr("The system secret store did not give the API key") : secret.error);
            return;
        }
        startRequest(url, secret.value, generation);
    });
    watcher->setFuture(QtConcurrent::run([provider]() { return provider(SecretKind::EndpointKey, QString()); }));
}

void ConnectionProbe::reset()
{
    ++m_generation;
    if (m_activeReply) {
        m_activeReply->disconnect(this);
        m_activeReply->abort();
        m_activeReply.clear();
    }
    m_running = false;
    m_ok = false;
    m_httpStatus = 0;
    m_latencyMs = 0;
    m_modelCount = 0;
    m_errorText.clear();
    emit probeFinished();
}

void ConnectionProbe::startRequest(const QUrl &url, const QString &apiKey, quint64 generation)
{
    if (generation != m_generation)
        return;
    if (!m_network)
        m_network = new QNetworkAccessManager(this);

    HttpClient::Options options;
    options.timeoutMs = kProbeTimeoutMs;
    if (!apiKey.isEmpty())
        options.authorization = "Bearer " + apiKey.toUtf8();

    QElapsedTimer timer;
    timer.start();
    QNetworkReply *reply = m_network->get(HttpClient::makeRequest(url, options));
    m_activeReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, timer, generation]() {
        if (m_activeReply == reply)
            m_activeReply.clear();
        reply->deleteLater();
        if (generation != m_generation)
            return;
        m_latencyMs = int(timer.elapsed());
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        m_httpStatus = status;
        const QByteArray body = reply->readAll();
        // The status is read before the transport error: a refused key is an
        // answer of the server, and the answer names the key.
        if (status == 401 || status == 403) {
            finish(false, tr("The server refused the key"));
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            finish(false, reply->errorString());
            return;
        }
        if (status < 200 || status >= 300) {
            finish(false, tr("The server answered with %1").arg(status));
            return;
        }
        m_modelCount = countModels(body);
        finish(true, QString());
    });
}

void ConnectionProbe::finish(bool ok, const QString &error)
{
    m_running = false;
    m_ok = ok;
    m_errorText = error;
    emit probeFinished();
}

}  // namespace gladllm
