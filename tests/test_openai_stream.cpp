#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

#include "gladllm/LlamaClient.h"
#include "gladllm/OpenAiStream.h"

using gladllm::ConnectionConfig;
using gladllm::LlamaClient;
using gladllm::OpenAiStreamChunk;
using gladllm::OpenAiStreamOptions;
using gladllm::OpenAiStreamResult;
using gladllm::parseOpenAiStreamChunk;
using gladllm::streamOpenAiCompletion;

namespace {

class SseTestServer : public QObject
{
public:
    QList<QByteArray> chunks;
    int statusCode = 200;
    QByteArray errorBody;
    int delayMs = 0;

    bool start()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    const QByteArray req = socket->readAll();
                    if (!req.contains("\r\n\r\n"))
                        return;
                    if (statusCode != 200) {
                        socket->write("HTTP/1.1 " + QByteArray::number(statusCode) + " Error\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(errorBody.size()) +
                                      "\r\nConnection: close\r\n\r\n" + errorBody);
                        socket->flush();
                        socket->disconnectFromHost();
                        return;
                    }
                    QByteArray payload;
                    for (const QByteArray &c : std::as_const(chunks))
                        payload += "data: " + c + "\n\n";
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
                    socket->flush();
                    if (delayMs > 0) {
                        QTimer::singleShot(delayMs, socket, [socket, payload]() {
                            if (socket->state() == QAbstractSocket::ConnectedState) {
                                socket->write(payload);
                                socket->flush();
                                socket->disconnectFromHost();
                            }
                        });
                    } else {
                        socket->write(payload);
                        socket->flush();
                        socket->disconnectFromHost();
                    }
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }

private:
    QTcpServer m_server;
};

}  // namespace

class TestOpenAiStream : public QObject
{
    Q_OBJECT

private slots:
    void parsesChatCompletionAndUsageChunks();
    void streamsChatWithThinkTagsAndLeadingTrim();
    void streamsLegacyCompletionAndReasoningContent();
    void reportsHttpErrorAndCancellation();
};

void TestOpenAiStream::parsesChatCompletionAndUsageChunks()
{
    const OpenAiStreamChunk chat =
        parseOpenAiStreamChunk(R"({"choices":[{"delta":{"content":"Hi","reasoning_content":"why"},"finish_reason":"stop"}],"usage":{"prompt_tokens":3,"completion_tokens":2,"total_tokens":5}})");
    QCOMPARE(chat.content, QStringLiteral("Hi"));
    QCOMPARE(chat.reasoning, QStringLiteral("why"));
    QCOMPARE(chat.finishReason, QStringLiteral("stop"));
    QVERIFY(chat.hasUsage);
    QCOMPARE(chat.promptTokens, 3);
    QCOMPARE(chat.completionTokens, 2);
    QCOMPARE(chat.totalTokens, 5);

    const OpenAiStreamChunk legacy = parseOpenAiStreamChunk(R"({"choices":[{"text":"done","finish_reason":"length"}]})");
    QCOMPARE(legacy.content, QStringLiteral("done"));
    QCOMPARE(legacy.finishReason, QStringLiteral("length"));
}

void TestOpenAiStream::streamsChatWithThinkTagsAndLeadingTrim()
{
    SseTestServer server;
    server.chunks = {
        R"({"choices":[{"delta":{"content":"<thi"}}]})",
        R"({"choices":[{"delta":{"content":"nk>secret</think>"}}]})",
        R"({"choices":[{"delta":{"content":"  Hello "}}]})",
        R"({"choices":[{"delta":{"content":"world"},"finish_reason":"stop"}]})",
        "[DONE]",
    };
    QVERIFY(server.start());

    LlamaClient client;
    ConnectionConfig cfg;
    cfg.baseUrl = server.baseUrl();
    cfg.modelId = QStringLiteral("test");

    QString deltas;
    QString thoughts;
    OpenAiStreamOptions opts;
    opts.stripThinkTags = true;
    opts.trimLeadingWhitespace = true;
    QFuture<OpenAiStreamResult> fut = streamOpenAiCompletion(client, cfg, R"({"stream":true})", [&](const QString &d) { deltas += d; }, opts, [&](const QString &r) { thoughts += r; });
    QTRY_VERIFY(fut.isFinished());
    const OpenAiStreamResult res = fut.result();
    QVERIFY(res.ok);
    QCOMPARE(res.text, QStringLiteral("Hello world"));
    QCOMPARE(deltas, QStringLiteral("Hello world"));
    QCOMPARE(res.reasoning, QStringLiteral("secret"));
    QCOMPARE(thoughts, QStringLiteral("secret"));
    QCOMPARE(res.finishReason, QStringLiteral("stop"));
    QCOMPARE(res.httpStatus, 200);
}

void TestOpenAiStream::streamsLegacyCompletionAndReasoningContent()
{
    SseTestServer server;
    server.chunks = {
        R"({"choices":[{"delta":{"reasoning":"plan "}}]})",
        R"({"choices":[{"text":"answer"}]})",
        "[DONE]",
    };
    QVERIFY(server.start());

    LlamaClient client;
    ConnectionConfig cfg;
    cfg.baseUrl = server.baseUrl();
    OpenAiStreamOptions opts;
    opts.endpointPath = QStringLiteral("/v1/completions");
    opts.stripThinkTags = false;
    QFuture<OpenAiStreamResult> fut = streamOpenAiCompletion(client, cfg, R"({"stream":true})", nullptr, opts);
    QTRY_VERIFY(fut.isFinished());
    const OpenAiStreamResult res = fut.result();
    QVERIFY(res.ok);
    QCOMPARE(res.text, QStringLiteral("answer"));
    QCOMPARE(res.reasoning, QStringLiteral("plan "));
}

void TestOpenAiStream::reportsHttpErrorAndCancellation()
{
    SseTestServer errServer;
    errServer.statusCode = 401;
    errServer.errorBody = R"({"error":{"message":"bad key"}})";
    QVERIFY(errServer.start());

    LlamaClient client;
    ConnectionConfig cfg;
    cfg.baseUrl = errServer.baseUrl();
    QFuture<OpenAiStreamResult> errFut = streamOpenAiCompletion(client, cfg, R"({"stream":true})", nullptr);
    QTRY_VERIFY(errFut.isFinished());
    const OpenAiStreamResult errRes = errFut.result();
    QVERIFY(!errRes.ok);
    QCOMPARE(errRes.httpStatus, 401);

    SseTestServer slowServer;
    slowServer.delayMs = 5000;
    slowServer.chunks = {R"({"choices":[{"delta":{"content":"late"}}]})", "[DONE]"};
    QVERIFY(slowServer.start());

    ConnectionConfig slowCfg;
    slowCfg.baseUrl = slowServer.baseUrl();
    QFuture<OpenAiStreamResult> cancelFut = streamOpenAiCompletion(client, slowCfg, R"({"stream":true})", nullptr);
    QTest::qWait(50);
    client.abort();
    QTRY_VERIFY(cancelFut.isFinished());
    const OpenAiStreamResult cancelRes = cancelFut.result();
    QVERIFY(!cancelRes.ok);
    QVERIFY(cancelRes.canceled);
}

QTEST_MAIN(TestOpenAiStream)
#include "test_openai_stream.moc"
