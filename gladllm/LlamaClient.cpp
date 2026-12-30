#include "gladllm/LlamaClient.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPromise>
#include <QTcpSocket>
#include <QTimer>

namespace gladllm {

namespace {
constexpr qint64 kMaxResponseBytes = 64 * 1024 * 1024;
constexpr int kMaxStreamExcerptChars = 1200;

void appendStreamExcerpt(QString &excerpt, const QByteArray &payload)
{
    if (excerpt.size() >= kMaxStreamExcerptChars)
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
        if (!choices.isEmpty()) {
            const QJsonObject choice = choices.first().toObject();
            QString piece = choice.value(QStringLiteral("delta")).toObject().value(QStringLiteral("content")).toString();
            if (piece.isEmpty())
                piece = choice.value(QStringLiteral("text")).toString();
            if (!piece.isEmpty()) {
                excerpt += piece;
                return;
            }
        }
        const QJsonValue delta = root.value(QStringLiteral("delta"));
        if (delta.isString() && !delta.toString().isEmpty()) {
            excerpt += delta.toString();
            return;
        }
    }
    if (excerpt.isEmpty())
        excerpt = QString::fromUtf8(payload).simplified();
}

void copyReplyHeaders(QNetworkReply *reply, HttpResponse &response)
{
    const auto &pairs = reply->rawHeaderPairs();
    response.headers.reserve(pairs.size());
    for (const auto &pair : pairs)
        response.headers.append({pair.first, pair.second});
}

}  // namespace

struct LlamaClient::StreamState {
    QByteArray lineBuffer;
    QByteArray eventData;
    bool hasEventData = false;
    QByteArray errorBody;
    QString excerpt;
    qint64 totalBytes = 0;
    bool doneSeen = false;
    bool finished = false;
    bool aborted = false;
    StreamChunkCallback onData;
};

QUrl LlamaClient::endpointUrl(const QString &baseUrl, const QString &endpointPath)
{
    QUrl url(baseUrl.trimmed());
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);

    QString rel = endpointPath;
    if (!rel.startsWith(QLatin1Char('/')))
        rel.prepend(QLatin1Char('/'));

    if (path.endsWith(QLatin1String("/v1")) && rel.startsWith(QLatin1String("/v1/")))
        rel = rel.mid(3);

    url.setPath(path + rel);
    return url;
}

QString LlamaClient::displayUrl(const QUrl &url)
{
    return url.toString(QUrl::RemoveUserInfo | QUrl::RemovePassword);
}

QFuture<HttpResponse> LlamaClient::postJson(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, int connectionTimeoutMs, int responseTimeoutMs)
{
    RequestOptions options;
    options.connectionTimeoutMs = connectionTimeoutMs;
    options.responseTimeoutMs = responseTimeoutMs;
    return sendRequest(url, body, apiKey, modelId, options);
}

QFuture<HttpResponse> LlamaClient::sendRequest(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, const RequestOptions &options)
{
    auto promise = std::make_shared<QPromise<HttpResponse>>();
    promise->start();
    QFuture<HttpResponse> future = promise->future();

    // The trace of this request: the endpoint, the model it named, the sizes.
    // The API key lives in the header and never reaches it.
    auto trace = std::make_shared<RequestJournal::Record>();
    trace->at = QDateTime::currentDateTime();
    trace->endpoint = displayUrl(url);
    trace->model = modelId;
    trace->requestBytes = body.size();

    if (options.connectionTimeoutMs <= 0) {
        startRequest(promise, url, body, apiKey, options, trace);
        return future;
    }

    auto *socket = new QTcpSocket(&m_network);
    m_connectSocket = socket;
    m_connectPromise = promise;
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    auto completed = std::make_shared<bool>(false);
    // Per-request completion: the promise and socket travel with the lambdas,
    // so an overlapping second request cannot strand this future (C++-I4).
    const auto finish = [this, socket, timer, promise, trace, completed](HttpResponse response) {
        if (*completed || promise->future().isFinished())
            return;
        *completed = true;
        timer->stop();
        if (m_connectSocket == socket)
            m_connectPromise.reset();
        socket->disconnect();
        socket->deleteLater();
        trace->durationMs = trace->at.msecsTo(QDateTime::currentDateTime());
        trace->error = response.error;
        RequestJournal::instance().record(*trace);
        promise->addResult(std::move(response));
        promise->finish();
    };
    const bool https = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    const quint16 port = quint16(url.port(https ? 443 : 80));

    QObject::connect(timer, &QTimer::timeout, socket, [finish, url, timeoutMs = options.connectionTimeoutMs]() {
        HttpResponse response;
        response.error = QCoreApplication::translate("LlamaClient", "Connection to %1 timed out after %2 ms").arg(displayUrl(url)).arg(timeoutMs);
        response.timedOut = true;
        finish(std::move(response));
    });
    QObject::connect(socket, &QTcpSocket::errorOccurred, socket, [finish, socket, url](QAbstractSocket::SocketError) {
        HttpResponse response;
        response.error = QCoreApplication::translate("LlamaClient", "Connection to %1 failed: %2").arg(displayUrl(url), socket->errorString());
        finish(std::move(response));
    });
    QObject::connect(socket, &QTcpSocket::connected, socket, [this, socket, timer, promise, url, body, apiKey, options, trace, completed]() {
        if (*completed)
            return;
        *completed = true;
        timer->stop();
        socket->disconnect();  // the connect-phase handlers must not see abort()'s error
        if (m_connectSocket == socket) {
            m_connectSocket.clear();
            m_connectPromise.reset();
        }
        socket->abort();
        socket->deleteLater();
        startRequest(promise, url, body, apiKey, options, trace);
    });

    timer->start(options.connectionTimeoutMs);
    socket->connectToHost(url.host(), port);
    return future;
}

void LlamaClient::startRequest(const std::shared_ptr<QPromise<HttpResponse>> &promise,
                               const QUrl &url,
                               const QByteArray &body,
                               const QString &apiKey,
                               const RequestOptions &options,
                               const std::shared_ptr<RequestJournal::Record> &trace)
{
    QNetworkRequest request(url);
    // The endpoint must answer itself: with Qt's default policy a redirect
    // would be followed and the Bearer could ride to another host.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (!options.contentType.isEmpty() && (!body.isEmpty() || options.method.compare("POST", Qt::CaseInsensitive) == 0))
        request.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromLatin1(options.contentType));
    for (const auto &header : options.extraHeaders)
        request.setRawHeader(header.first, header.second);
    if (!apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + apiKey.toUtf8());

    const QByteArray method = options.method.isEmpty() ? QByteArrayLiteral("POST") : options.method.toUpper();
    QNetworkReply *reply =
        method == QByteArrayLiteral("POST") ? m_network.post(request, body) : (body.isEmpty() ? m_network.sendCustomRequest(request, method) : m_network.sendCustomRequest(request, method, body));
    m_currentReply = reply;

    auto *timer = new QTimer(reply);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, reply, [reply]() {
        reply->setProperty("gladllmTimedOut", true);
        reply->abort();
    });
    if (options.responseTimeoutMs > 0)
        timer->start(options.responseTimeoutMs);

    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64) {
        if (received > kMaxResponseBytes) {
            reply->setProperty("gladllmTooLarge", true);
            reply->abort();
        }
    });

    QObject::connect(reply, &QNetworkReply::finished, reply, [this, reply, timer, promise, responseTimeoutMs = options.responseTimeoutMs, trace, url]() mutable {
        timer->stop();
        if (m_currentReply == reply)
            m_currentReply.clear();
        HttpResponse response;
        const bool tooLarge = reply->property("gladllmTooLarge").toBool();
        const bool timedOut = reply->error() == QNetworkReply::OperationCanceledError && reply->property("gladllmTimedOut").toBool();
        const QByteArray replyBody = tooLarge ? QByteArray() : reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        response.httpStatus = status;
        copyReplyHeaders(reply, response);
        trace->status = status;
        trace->responseBytes = replyBody.size();
        trace->durationMs = trace->at.msecsTo(QDateTime::currentDateTime());
        if (status >= 300 && status < 400) {
            response.error = QCoreApplication::translate("LlamaClient", "The server returned a redirect — the endpoint must not redirect requests");
            trace->error = response.error;
        } else if (tooLarge) {
            // The cap aborts after the body is already in: the transport may
            // report no error, so the verdict rides on the property alone.
            response.error = QCoreApplication::translate("LlamaClient", "The server response exceeded the reasonable size (%1 MB)").arg(kMaxResponseBytes / (1024 * 1024));
            trace->error = response.error;
        } else if (reply->error() != QNetworkReply::NoError) {
            response.body = replyBody;
            QString error;
            if (timedOut) {
                response.timedOut = true;
                error = QCoreApplication::translate("LlamaClient", "Request timed out after %1 ms").arg(responseTimeoutMs);
            } else if (reply->error() == QNetworkReply::OperationCanceledError) {
                response.canceled = true;
                error = QStringLiteral("Operation canceled");
            } else if (status == 401) {
                // The server wants a key. Saying so in the app's own words
                // beats "server replied: Unauthorized" with nothing else.
                error = QCoreApplication::translate("LlamaClient", "The server refused the request (HTTP 401): the API key was not sent, or it was not accepted.");
            } else {
                error = reply->errorString();
                // Qt's transfer-error text embeds the request's raw URL.
                if (!url.userInfo().isEmpty())
                    error.replace(url.toString(), displayUrl(url));
            }
            const QString serverError = extractServerError(replyBody);
            if (!serverError.isEmpty())
                error += QStringLiteral("\nServer: ") + serverError;
            response.error = error;
            trace->error = error.section(QLatin1Char('\n'), 0, 0);
        } else {
            response.success = true;
            response.body = replyBody;
        }
        if (!tooLarge)
            trace->excerpt = RequestJournal::excerptOf(replyBody);
        RequestJournal::instance().record(*trace);
        promise->addResult(std::move(response));
        promise->finish();
        reply->deleteLater();
    });
}

QFuture<HttpResponse>
LlamaClient::postJsonStream(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, int connectionTimeoutMs, int idleTimeoutMs, StreamChunkCallback onData)
{
    auto promise = std::make_shared<QPromise<HttpResponse>>();
    promise->start();
    QFuture<HttpResponse> future = promise->future();

    auto trace = std::make_shared<RequestJournal::Record>();
    trace->at = QDateTime::currentDateTime();
    trace->endpoint = displayUrl(url);
    trace->model = modelId;
    trace->requestBytes = int(body.size());

    if (connectionTimeoutMs <= 0) {
        startPostStream(promise, url, body, apiKey, idleTimeoutMs, trace, std::move(onData));
        return future;
    }

    auto *socket = new QTcpSocket(&m_network);
    m_connectSocket = socket;
    m_connectPromise = promise;
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    auto completed = std::make_shared<bool>(false);
    const auto finish = [this, socket, timer, promise, trace, completed](HttpResponse response) {
        if (*completed || promise->future().isFinished())
            return;
        *completed = true;
        timer->stop();
        if (m_connectSocket == socket)
            m_connectPromise.reset();
        socket->disconnect();
        socket->deleteLater();
        trace->durationMs = trace->at.msecsTo(QDateTime::currentDateTime());
        trace->error = response.error;
        RequestJournal::instance().record(*trace);
        promise->addResult(std::move(response));
        promise->finish();
    };
    const bool https = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    const quint16 port = quint16(url.port(https ? 443 : 80));

    QObject::connect(timer, &QTimer::timeout, socket, [finish, url, connectionTimeoutMs]() {
        HttpResponse response;
        response.error = QCoreApplication::translate("LlamaClient", "Connection to %1 timed out after %2 ms").arg(displayUrl(url)).arg(connectionTimeoutMs);
        response.timedOut = true;
        finish(std::move(response));
    });
    QObject::connect(socket, &QTcpSocket::errorOccurred, socket, [finish, socket, url](QAbstractSocket::SocketError) {
        HttpResponse response;
        response.error = QCoreApplication::translate("LlamaClient", "Connection to %1 failed: %2").arg(displayUrl(url), socket->errorString());
        finish(std::move(response));
    });
    QObject::connect(socket, &QTcpSocket::connected, socket, [this, socket, timer, promise, url, body, apiKey, idleTimeoutMs, trace, completed, onData = std::move(onData)]() mutable {
        if (*completed)
            return;
        *completed = true;
        timer->stop();
        socket->disconnect();
        if (m_connectSocket == socket) {
            m_connectSocket.clear();
            m_connectPromise.reset();
        }
        socket->abort();
        socket->deleteLater();
        startPostStream(promise, url, body, apiKey, idleTimeoutMs, trace, std::move(onData));
    });

    timer->start(connectionTimeoutMs);
    socket->connectToHost(url.host(), port);
    return future;
}

void LlamaClient::startPostStream(const std::shared_ptr<QPromise<HttpResponse>> &promise,
                                  const QUrl &url,
                                  const QByteArray &body,
                                  const QString &apiKey,
                                  int idleTimeoutMs,
                                  const std::shared_ptr<RequestJournal::Record> &trace,
                                  StreamChunkCallback onData)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("Accept", "text/event-stream");
    if (!apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + apiKey.toUtf8());

    QNetworkReply *reply = m_network.post(request, body);
    m_currentReply = reply;

    auto state = std::make_shared<StreamState>();
    state->onData = std::move(onData);
    m_activeStreamState = state;

    auto *timer = new QTimer(reply);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, reply, [reply]() {
        reply->setProperty("gladllmTimedOut", true);
        reply->abort();
    });
    if (idleTimeoutMs > 0)
        timer->start(idleTimeoutMs);

    const auto isSseReply = [](QNetworkReply *r) {
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status < 200 || status >= 300)
            return false;
        const QString contentType = QString::fromLatin1(r->rawHeader("Content-Type")).trimmed();
        return contentType.startsWith(QStringLiteral("text/event-stream"), Qt::CaseInsensitive);
    };

    const auto dispatchEvent = [](const std::shared_ptr<StreamState> &st) {
        if (!st->hasEventData)
            return;
        QByteArray payload = std::move(st->eventData);
        st->eventData.clear();
        st->hasEventData = false;
        if (payload == "[DONE]") {
            st->doneSeen = true;
            return;
        }
        appendStreamExcerpt(st->excerpt, payload);
        if (st->onData)
            st->onData(payload);
    };

    const auto processSseLine = [dispatchEvent](const std::shared_ptr<StreamState> &st, QByteArray line) {
        if (line.endsWith('\r'))
            line.chop(1);
        if (line.isEmpty()) {
            dispatchEvent(st);
            return;
        }
        if (line.startsWith(':'))
            return;
        if (!line.startsWith("data:"))
            return;
        QByteArray fieldValue = line.mid(5);
        if (fieldValue.startsWith(' '))
            fieldValue.remove(0, 1);
        if (st->hasEventData)
            st->eventData.append('\n');
        st->eventData.append(fieldValue);
        st->hasEventData = true;
    };

    const auto drainCompleteSseLines = [processSseLine](const std::shared_ptr<StreamState> &st) {
        // Re-check finished and aborted on every iteration: onData may call
        // client.abort() synchronously while additional lines sit in lineBuffer.
        while (!st->finished && !st->aborted && !st->doneSeen) {
            const qsizetype nl = st->lineBuffer.indexOf('\n');
            if (nl < 0)
                break;
            QByteArray line = st->lineBuffer.left(nl);
            st->lineBuffer.remove(0, nl + 1);
            processSseLine(st, std::move(line));
        }
    };

    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [reply, state](qint64 received, qint64) {
        if (state->finished)
            return;
        if (received > kMaxResponseBytes || state->totalBytes > kMaxResponseBytes) {
            reply->setProperty("gladllmTooLarge", true);
            reply->abort();
        }
    });

    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, timer, idleTimeoutMs, state, isSseReply, drainCompleteSseLines]() {
        if (state->finished || !reply->isOpen())
            return;
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty())
            return;
        state->totalBytes += chunk.size();
        if (state->totalBytes > kMaxResponseBytes) {
            reply->setProperty("gladllmTooLarge", true);
            reply->abort();
            return;
        }
        if (idleTimeoutMs > 0)
            timer->start(idleTimeoutMs);
        if (isSseReply(reply)) {
            state->lineBuffer.append(chunk);
            drainCompleteSseLines(state);
        } else {
            state->errorBody.append(chunk);
        }
    });

    QObject::connect(
        reply, &QNetworkReply::finished, reply, [this, reply, timer, promise, idleTimeoutMs, trace, url, state, isSseReply, drainCompleteSseLines, processSseLine, dispatchEvent]() mutable {
            if (state->finished)
                return;
            timer->stop();
            if (m_currentReply == reply)
                m_currentReply.clear();

            const QByteArray remaining = reply->isOpen() ? reply->readAll() : QByteArray();
            state->totalBytes += remaining.size();
            if (state->totalBytes > kMaxResponseBytes)
                reply->setProperty("gladllmTooLarge", true);

            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool sse = isSseReply(reply);
            const bool tooLarge = reply->property("gladllmTooLarge").toBool();
            const bool timedOut = reply->error() == QNetworkReply::OperationCanceledError && reply->property("gladllmTimedOut").toBool();

            if (!tooLarge) {
                if (sse && reply->error() == QNetworkReply::NoError && !state->aborted) {
                    if (!remaining.isEmpty()) {
                        state->lineBuffer.append(remaining);
                        drainCompleteSseLines(state);
                    }
                    if (!state->finished && !state->aborted && !state->doneSeen && !state->lineBuffer.isEmpty()) {
                        QByteArray tail = std::move(state->lineBuffer);
                        state->lineBuffer.clear();
                        processSseLine(state, std::move(tail));
                    }
                    if (!state->finished && !state->aborted && !state->doneSeen)
                        dispatchEvent(state);
                    if (state->finished)
                        return;
                } else if (!sse && !remaining.isEmpty() && state->errorBody.size() <= kMaxResponseBytes) {
                    state->errorBody.append(remaining);
                }
            }

            state->finished = true;
            if (m_activeStreamState.lock() == state)
                m_activeStreamState.reset();

            HttpResponse response;
            response.httpStatus = status;
            copyReplyHeaders(reply, response);
            response.streamDone = state->doneSeen;
            trace->status = status;
            trace->responseBytes = int(std::min<qint64>(state->totalBytes, std::numeric_limits<int>::max()));
            trace->durationMs = trace->at.msecsTo(QDateTime::currentDateTime());

            if (status >= 300 && status < 400) {
                response.error = QCoreApplication::translate("LlamaClient", "The server returned a redirect — the endpoint must not redirect requests");
                trace->error = response.error;
            } else if (tooLarge) {
                response.error = QCoreApplication::translate("LlamaClient", "The server response exceeded the reasonable size (%1 MB)").arg(kMaxResponseBytes / (1024 * 1024));
                trace->error = response.error;
            } else if (state->aborted) {
                response.canceled = true;
                response.error = QStringLiteral("Operation canceled");
                trace->error = response.error;
            } else if (reply->error() != QNetworkReply::NoError) {
                if (!sse)
                    response.body = state->errorBody;
                QString error;
                if (timedOut) {
                    response.timedOut = true;
                    error = QCoreApplication::translate("LlamaClient", "Request timed out after %1 ms").arg(idleTimeoutMs);
                } else if (reply->error() == QNetworkReply::OperationCanceledError) {
                    response.canceled = true;
                    error = QStringLiteral("Operation canceled");
                } else if (status == 401) {
                    error = QCoreApplication::translate("LlamaClient", "The server refused the request (HTTP 401): the API key was not sent, or it was not accepted.");
                } else {
                    error = reply->errorString();
                    if (!url.userInfo().isEmpty())
                        error.replace(url.toString(), displayUrl(url));
                }
                if (!sse) {
                    const QString serverError = extractServerError(state->errorBody);
                    if (!serverError.isEmpty())
                        error += QStringLiteral("\nServer: ") + serverError;
                }
                response.error = error;
                trace->error = error.section(QLatin1Char('\n'), 0, 0);
            } else if (!sse) {
                response.body = state->errorBody;
                QString error = QCoreApplication::translate("LlamaClient", "Expected text/event-stream response from %1").arg(displayUrl(url));
                const QString serverError = extractServerError(state->errorBody);
                if (!serverError.isEmpty())
                    error += QStringLiteral("\nServer: ") + serverError;
                response.error = error;
                trace->error = error.section(QLatin1Char('\n'), 0, 0);
            } else {
                response.success = true;
            }

            trace->excerpt = sse ? state->excerpt : RequestJournal::excerptOf(state->errorBody);
            RequestJournal::instance().record(*trace);
            promise->addResult(std::move(response));
            promise->finish();
            reply->deleteLater();
        });
}

void LlamaClient::abort()
{
    if (auto state = m_activeStreamState.lock())
        state->aborted = true;
    if (m_currentReply)
        m_currentReply->abort();
    if (m_connectSocket) {
        for (QTimer *timer : m_connectSocket->findChildren<QTimer *>())
            timer->stop();
        m_connectSocket->disconnect();
        m_connectSocket->deleteLater();
    }
    m_connectSocket.clear();
    if (auto promise = m_connectPromise.lock()) {
        HttpResponse response;
        response.error = QStringLiteral("Operation canceled");
        response.canceled = true;
        promise->addResult(std::move(response));
        promise->finish();
    }
    m_connectPromise.reset();
}

QString LlamaClient::extractServerError(const QByteArray &responseData)
{
    const QJsonDocument doc = QJsonDocument::fromJson(responseData);
    if (!doc.isObject())
        return QString();
    const QJsonValue error = doc.object().value(QStringLiteral("error"));
    if (error.isObject())
        return error.toObject().value(QStringLiteral("message")).toString();
    if (error.isString())
        return error.toString();
    return QString();
}

}  // namespace gladllm
