#pragma once

#include <functional>
#include <memory>

#include <QByteArray>
#include <QFuture>
#include <QList>
#include <QNetworkAccessManager>
#include <QPair>
#include <QPointer>
#include <QPromise>
#include <QString>
#include <QUrl>

#include "gladllm/RequestJournal.h"

class QNetworkReply;
class QTcpSocket;

namespace gladllm {

struct HttpResponse {
    bool success = false;
    QByteArray body;
    QString error;
    int httpStatus = 0;
    QList<QPair<QByteArray, QByteArray>> headers;
    bool timedOut = false;
    bool canceled = false;
    bool streamDone = false;
};

struct RequestOptions {
    QByteArray method = QByteArrayLiteral("POST");
    QByteArray contentType = QByteArrayLiteral("application/json");
    QList<QPair<QByteArray, QByteArray>> extraHeaders;
    int connectionTimeoutMs = 5000;
    int responseTimeoutMs = 600000;
};

using StreamChunkCallback = std::function<void(const QByteArray &dataPayload)>;

class LlamaClient
{
    Q_DISABLE_COPY_MOVE(LlamaClient)

public:
    LlamaClient() = default;

    static QUrl endpointUrl(const QString &baseUrl, const QString &endpointPath = QStringLiteral("/v1/chat/completions"));

    QFuture<HttpResponse> sendRequest(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, const RequestOptions &options = {});

    // connectionTimeoutMs caps the TCP connect (a dead/wrong URL fails fast);
    // responseTimeoutMs caps the whole request — llama.cpp sends nothing until
    // generation finishes, so it must cover a full slow decode.
    //
    // Every call leaves a trace in the request journal: the endpoint, the
    // model the request named, the sizes, the status and the reply's head.
    // The key never reaches the trace.
    QFuture<HttpResponse> postJson(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, int connectionTimeoutMs, int responseTimeoutMs);

    // Streams an SSE response (`Accept: text/event-stream`), invoking onData
    // for each `data:` payload until `data: [DONE]` or connection close.
    // idleTimeoutMs resets on every received chunk, including SSE comments.
    QFuture<HttpResponse>
    postJsonStream(const QUrl &url, const QByteArray &body, const QString &apiKey, const QString &modelId, int connectionTimeoutMs, int idleTimeoutMs, StreamChunkCallback onData);

    void abort();

private:
    void startRequest(const std::shared_ptr<QPromise<HttpResponse>> &promise,
                      const QUrl &url,
                      const QByteArray &body,
                      const QString &apiKey,
                      const RequestOptions &options,
                      const std::shared_ptr<RequestJournal::Record> &trace);

    void startPostStream(const std::shared_ptr<QPromise<HttpResponse>> &promise,
                         const QUrl &url,
                         const QByteArray &body,
                         const QString &apiKey,
                         int idleTimeoutMs,
                         const std::shared_ptr<RequestJournal::Record> &trace,
                         StreamChunkCallback onData);

    static QString extractServerError(const QByteArray &responseData);

    // The endpoint as the journal and the error texts show it: without the
    // userinfo, so typed credentials never leave the request itself.
    static QString displayUrl(const QUrl &url);

private:
    struct StreamState;

    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_currentReply;
    std::weak_ptr<StreamState> m_activeStreamState;
    // The request state itself lives in the sendRequest lambdas; these two only
    // let abort() reach the newest connect phase.
    QPointer<QTcpSocket> m_connectSocket;
    std::weak_ptr<QPromise<HttpResponse>> m_connectPromise;
};

}  // namespace gladllm
