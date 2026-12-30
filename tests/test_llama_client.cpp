#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

#include <algorithm>
#include <functional>

#include "gladllm/LlamaClient.h"
#include "gladllm/RequestJournal.h"
#include "gladllm/ResolvedConnection.h"

using namespace gladllm;

#ifndef GLADLLM_MOCK_SERVER
#define GLADLLM_MOCK_SERVER "mock_llama_server"
#endif

namespace {
// An address from the TEST-NET/unused range: the TCP connect phase cannot
// complete quickly — it either hangs until the connect timeout or fails with
// unreachable. Both outcomes resolve the future, which is what these tests
// assert; the reason is irrelevant.
constexpr const char *kBlackHoleHost = "10.255.255.1";
constexpr quint16 kBlackHolePort = 81;

class QueueServer : public QObject
{
public:
    QList<QByteArray> replies;
    QList<int> statuses;

    bool start()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                m_buffers.insert(socket, QByteArray());
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    m_buffers[socket].append(socket->readAll());
                    maybeRespond(socket);
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    quint16 port() const { return m_server.serverPort(); }

private:
    void maybeRespond(QTcpSocket *socket)
    {
        const QByteArray &raw = m_buffers.value(socket);
        const int headerEnd = raw.indexOf("\r\n\r\n");
        if (headerEnd < 0)
            return;
        int contentLength = 0;
        const QList<QByteArray> lines = raw.left(headerEnd).split('\n');
        for (const QByteArray &line : lines) {
            if (line.toLower().startsWith("content-length:"))
                contentLength = line.mid(15).trimmed().toInt();
        }
        if (raw.size() < headerEnd + 4 + contentLength)
            return;
        const QByteArray body = replies.isEmpty() ? QByteArrayLiteral("{}") : replies.takeFirst();
        const int status = statuses.isEmpty() ? 200 : statuses.takeFirst();
        const QByteArray reason = status == 401 ? QByteArrayLiteral("Unauthorized") : QByteArrayLiteral("OK");
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " " + reason +
                      "\r\n"
                      "Content-Type: application/json\r\n"
                      "Content-Length: " +
                      QByteArray::number(body.size()) +
                      "\r\n"
                      "Connection: close\r\n\r\n" +
                      body);
        socket->flush();
    }

    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buffers;
};

class SseTestServer : public QObject
{
public:
    using Handler = std::function<void(QTcpSocket *socket, const QByteArray &request)>;
    Handler onRequest;
    QByteArray lastRequest;

    bool start()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
                m_buffers.insert(socket, QByteArray());
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    if (!m_buffers.contains(socket))
                        return;
                    QByteArray &buf = m_buffers[socket];
                    buf.append(socket->readAll());
                    const int headerEnd = buf.indexOf("\r\n\r\n");
                    if (headerEnd < 0)
                        return;
                    int contentLength = 0;
                    const QList<QByteArray> lines = buf.left(headerEnd).split('\n');
                    for (const QByteArray &line : lines) {
                        if (line.left(15).compare("Content-Length:", Qt::CaseInsensitive) == 0)
                            contentLength = line.mid(15).trimmed().toInt();
                    }
                    if (buf.size() < headerEnd + 4 + contentLength)
                        return;
                    const QByteArray req = m_buffers.take(socket);
                    lastRequest = req;
                    if (onRequest)
                        onRequest(socket, req);
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    quint16 port() const { return m_server.serverPort(); }

private:
    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buffers;
};
}  // namespace

class TestLlamaClient : public QObject
{
    Q_OBJECT

private slots:
    void cleanup()
    {
        if (m_mock.state() != QProcess::NotRunning) {
            m_mock.kill();
            m_mock.waitForFinished(5000);
        }
    }

    // C++-I4: a second postJson used to overwrite the connect-phase members,
    // so the first future never finished (and its watcher leaked). Both
    // overlapping requests must reach a result.
    void overlappingConnectsBothFinish()
    {
        LlamaClient client;
        const QUrl url(QStringLiteral("http://%1:%2/v1/chat/completions").arg(kBlackHoleHost).arg(kBlackHolePort));
        QFuture<HttpResponse> first = client.postJson(url, "{}", {}, {}, 4000, 4000);
        QFuture<HttpResponse> second = client.postJson(url, "{}", {}, {}, 4000, 4000);

        QTRY_VERIFY_WITH_TIMEOUT(first.isFinished(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(second.isFinished(), 15000);
        QVERIFY(!first.result().success);
        QVERIFY(!second.result().success);
        QVERIFY(!first.result().error.isEmpty());
        QVERIFY(!second.result().error.isEmpty());
    }

    void abortFinishesConnectPhase()
    {
        LlamaClient client;
        const QUrl url(QStringLiteral("http://%1:%2/v1/chat/completions").arg(kBlackHoleHost).arg(kBlackHolePort));
        QFuture<HttpResponse> future = client.postJson(url, "{}", {}, {}, 8000, 8000);
        // Some environments answer the black-hole connect instantly (no hang
        // to abort); the premise of this test is a connect still in flight.
        if (future.isFinished())
            QSKIP("the connect finished immediately — nothing to abort mid-flight");

        client.abort();
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 8000);
        QVERIFY(!future.result().success);
        QCOMPARE(future.result().error, QStringLiteral("Operation canceled"));
    }

    // A 3xx is refused outright: with Qt's default policy the redirect would
    // be followed and the Bearer's fate on the next hop would not be ours.
    void redirectIsRefusedWithoutFollowing()
    {
        QVERIFY2(startMock({QStringLiteral("GLADLLM_MOCK_CHAT_REDIRECT=1")}) != 0, "the mock did not report a listening port");
        LlamaClient client;
        const QUrl url(QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(m_mockPort));
        QFuture<HttpResponse> future = client.postJson(url, "{}", QStringLiteral("secret-key"), {}, 5000, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 20000);
        QVERIFY(!future.result().success);
        QVERIFY(future.result().error.contains(QStringLiteral("redirect")));

        const QStringList lines = RequestJournal::instance().lines();
        QVERIFY(std::any_of(lines.cbegin(), lines.cend(), [](const QString &line) { return line.contains(QStringLiteral("HTTP 302")); }));
        QVERIFY(std::none_of(lines.cbegin(), lines.cend(), [](const QString &line) { return line.contains(QStringLiteral("/moved")) || line.contains(QStringLiteral("secret-key")); }));
    }

    // The endpoint's userinfo (user:token@host) is credentials: it reaches
    // neither the journal nor the error texts.
    void userinfoStaysOutOfJournalAndErrors()
    {
        QVERIFY2(startMock() != 0, "the mock did not report a listening port");
        RequestJournal::instance().clear();

        LlamaClient client;
        const QUrl url(QStringLiteral("http://alice:secret-pw@127.0.0.1:%1/v1/chat/completions").arg(m_mockPort));
        QFuture<HttpResponse> future = client.postJson(url, "{}", {}, {}, 5000, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 20000);
        QVERIFY2(future.result().success, qPrintable(future.result().error));

        const QStringList lines = RequestJournal::instance().lines();
        QVERIFY(std::any_of(lines.cbegin(), lines.cend(), [this](const QString &line) { return line.contains(QStringLiteral("127.0.0.1:%1").arg(m_mockPort)); }));
        QVERIFY(std::none_of(lines.cbegin(), lines.cend(), [](const QString &line) { return line.contains(QStringLiteral("alice")) || line.contains(QStringLiteral("secret-pw")); }));

        const QUrl deadUrl(QStringLiteral("http://alice:secret-pw@%1:%2/v1/chat/completions").arg(kBlackHoleHost).arg(kBlackHolePort));
        QFuture<HttpResponse> dead = client.postJson(deadUrl, "{}", {}, {}, 3000, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(dead.isFinished(), 15000);
        QVERIFY(!dead.result().success);
        QVERIFY(dead.result().error.contains(QStringLiteral("10.255.255.1")));
        QVERIFY(!dead.result().error.contains(QStringLiteral("alice")));
        QVERIFY(!dead.result().error.contains(QStringLiteral("secret-pw")));

        // The 404 leg: Qt's transfer-error text embeds the request's raw URL
        // ("Error transferring <url> — server replied: …"), so the userinfo
        // must be stripped from it in the error text and the journal.
        const QUrl missingUrl(QStringLiteral("http://alice:secret-pw@127.0.0.1:%1/v1/nowhere").arg(m_mockPort));
        QFuture<HttpResponse> missing = client.postJson(missingUrl, "{}", {}, {}, 5000, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(missing.isFinished(), 20000);
        QVERIFY(!missing.result().success);
        QVERIFY2(missing.result().error.contains(QStringLiteral("127.0.0.1:%1").arg(m_mockPort)), qPrintable(missing.result().error));
        QVERIFY2(!missing.result().error.contains(QStringLiteral("alice")), qPrintable(missing.result().error));
        QVERIFY2(!missing.result().error.contains(QStringLiteral("secret-pw")), qPrintable(missing.result().error));

        const QStringList journalLines = RequestJournal::instance().lines();
        QVERIFY(std::none_of(journalLines.cbegin(), journalLines.cend(), [](const QString &line) { return line.contains(QStringLiteral("alice")) || line.contains(QStringLiteral("secret-pw")); }));
    }

    void hugeResponseIsCapped()
    {
        QVERIFY2(startMock({QStringLiteral("GLADLLM_MOCK_CHAT_HUGE_BODY=70")}) != 0, "the mock did not report a listening port");
        LlamaClient client;
        const QUrl url(QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(m_mockPort));
        QFuture<HttpResponse> future = client.postJson(url, "{}", {}, {}, 5000, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 90000);
        QVERIFY(!future.result().success);
        QVERIFY(future.result().error.contains(QStringLiteral("64 MB")));
    }

    void journalRecordsTheRequestAndTheReply()
    {
        QueueServer server;
        server.replies << QByteArrayLiteral("{\"choices\":[{\"message\":{\"content\":\"OK\"}}]}");
        QVERIFY(server.start());
        RequestJournal::instance().clear();

        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        const QFuture<HttpResponse> future = client.postJson(url, QByteArrayLiteral("{\"model\":\"m\"}"), QStringLiteral("s3cret"), QStringLiteral("m"), 5000, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        QVERIFY(future.result().success);
        QCOMPARE(RequestJournal::instance().count(), 1);

        const QString trace = RequestJournal::instance().lines().join(QLatin1Char('\n'));
        QVERIFY(trace.contains(QStringLiteral("POST http://127.0.0.1:%1/v1/chat/completions").arg(server.port())));
        QVERIFY(trace.contains(QStringLiteral("model m")));
        QVERIFY(trace.contains(QStringLiteral("HTTP 200")));
        QVERIFY(trace.contains(QStringLiteral("reply: OK")));
        QVERIFY(!trace.contains(QStringLiteral("s3cret")));
    }

    void aRefusedRequestIsExplainedByTheApp()
    {
        QueueServer server;
        server.statuses << 401;
        server.replies << QByteArrayLiteral("{\"error\":{\"message\":\"API key required\"}}");
        QVERIFY(server.start());

        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        const QFuture<HttpResponse> future = client.postJson(url, QByteArrayLiteral("{\"model\":\"m\"}"), QString(), QStringLiteral("m"), 5000, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        const HttpResponse response = future.result();
        QVERIFY(!response.success);
        QVERIFY2(response.error.contains(QStringLiteral("401")), qPrintable(response.error));
        QVERIFY2(response.error.contains(QStringLiteral("API key")), qPrintable(response.error));
        QVERIFY2(response.error.contains(QStringLiteral("API key required")), qPrintable(response.error));
    }

    void streamReceivesAllChunksAndDone()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream; charset=utf-8\r\n"
                          "Cache-Control: no-cache\r\n"
                          "Connection: close\r\n\r\n"
                          ": stream opened\r\n\r\n"
                          "data: {\"delta\":\"Hello\"}\r\n\r\n"
                          "data:{\"delta\":\" \"}\n\n"
                          "data: {\"delta\":\"world\"}\r\n\r\n"
                          "data: [DONE]\r\n\r\n");
            socket->flush();
            socket->disconnectFromHost();
        };
        QVERIFY(server.start());
        RequestJournal::instance().clear();

        QList<QByteArray> chunks;
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future = client.postJsonStream(
            url, QByteArrayLiteral("{\"stream\":true}"), QStringLiteral("stream-secret"), QStringLiteral("m-stream"), 5000, 5000, [&chunks](const QByteArray &payload) { chunks.append(payload); });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        const HttpResponse resp = future.result();
        QVERIFY2(resp.success, qPrintable(resp.error));
        QVERIFY(resp.error.isEmpty());
        QCOMPARE(chunks.size(), 3);
        QCOMPARE(chunks.at(0), QByteArrayLiteral("{\"delta\":\"Hello\"}"));
        QCOMPARE(chunks.at(1), QByteArrayLiteral("{\"delta\":\" \"}"));
        QCOMPARE(chunks.at(2), QByteArrayLiteral("{\"delta\":\"world\"}"));
        QVERIFY(!chunks.contains(QByteArrayLiteral("[DONE]")));
        QVERIFY(server.lastRequest.toLower().contains("accept: text/event-stream"));

        QCOMPARE(RequestJournal::instance().count(), 1);
        const QString trace = RequestJournal::instance().lines().join(QLatin1Char('\n'));
        QVERIFY(trace.contains(QStringLiteral("HTTP 200")));
        QVERIFY(!trace.contains(QStringLiteral("reply 0 B")));
        QVERIFY(!trace.contains(QStringLiteral("error:")));
        QVERIFY(!trace.contains(QStringLiteral("stream-secret")));
    }

    void streamSplitAcrossTcpChunks()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            // "Привет" in UTF-8: D0 9F D1 80 D0 B8 D0 B2 D0 B5 D1 82.
            // Split mid-"data: " and mid-codepoint across 4 timed TCP writes.
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Connection: close\r\n\r\n"
                          "da");
            socket->flush();

            QTimer::singleShot(25, socket, [socket]() {
                socket->write(QByteArray("ta: {\"delta\":\"\xD0", 15));
                socket->flush();
            });
            QTimer::singleShot(50, socket, [socket]() {
                socket->write(QByteArray("\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1", 10));
                socket->flush();
            });
            QTimer::singleShot(75, socket, [socket]() {
                socket->write(QByteArray("\x82\"}\r\n\r\ndata: [DONE]\r\n\r\n", 23));
                socket->flush();
                socket->disconnectFromHost();
            });
        };
        QVERIFY(server.start());

        QList<QByteArray> chunks;
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future =
            client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("m"), 5000, 5000, [&chunks](const QByteArray &payload) { chunks.append(payload); });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        QVERIFY2(future.result().success, qPrintable(future.result().error));
        QCOMPARE(chunks.size(), 1);
        const QByteArray expected = QByteArrayLiteral("{\"delta\":\"") + QStringLiteral(u"Привет").toUtf8() + QByteArrayLiteral("\"}");
        QCOMPARE(chunks.first(), expected);
        const QString decoded = QString::fromUtf8(chunks.first());
        QVERIFY(!decoded.contains(QChar::ReplacementCharacter));
        QVERIFY(decoded.contains(QStringLiteral(u"Привет")));
    }

    void streamIdleTimeoutResetsOnChunk()
    {
        SseTestServer okServer;
        okServer.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Connection: close\r\n\r\n");
            socket->flush();

            // Keep-alive SSE comment at 120 ms and 3 data chunks spaced 120 ms
            // apart (total 480 ms > 250 ms idleTimeoutMs). If either comments
            // or data chunks failed to reset the idle timer, this would abort.
            QTimer::singleShot(120, socket, [socket]() {
                socket->write(": keep-alive\n\n");
                socket->flush();
            });
            QTimer::singleShot(240, socket, [socket]() {
                socket->write("data: {\"n\":1}\n\n");
                socket->flush();
            });
            QTimer::singleShot(360, socket, [socket]() {
                socket->write("data: {\"n\":2}\n\n");
                socket->flush();
            });
            QTimer::singleShot(480, socket, [socket]() {
                socket->write("data: {\"n\":3}\n\ndata: [DONE]\n\n");
                socket->flush();
                socket->disconnectFromHost();
            });
        };
        QVERIFY(okServer.start());

        QList<QByteArray> chunks;
        LlamaClient client;
        const QUrl okUrl = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(okServer.port()));
        QFuture<HttpResponse> okFuture = client.postJsonStream(okUrl, QByteArrayLiteral("{}"), QString(), QString(), 5000, 250, [&chunks](const QByteArray &payload) { chunks.append(payload); });
        QTRY_VERIFY_WITH_TIMEOUT(okFuture.isFinished(), 10000);
        QVERIFY2(okFuture.result().success, qPrintable(okFuture.result().error));
        QCOMPARE(chunks.size(), 3);

        SseTestServer stallServer;
        stallServer.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Connection: close\r\n\r\n"
                          "data: {\"n\":1}\n\n");
            socket->flush();
            QTimer::singleShot(350, socket, [socket]() {
                socket->write("data: {\"n\":2}\n\ndata: [DONE]\n\n");
                socket->flush();
                socket->disconnectFromHost();
            });
        };
        QVERIFY(stallServer.start());

        const QUrl stallUrl = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(stallServer.port()));
        QFuture<HttpResponse> stallFuture = client.postJsonStream(stallUrl, QByteArrayLiteral("{}"), QString(), QString(), 5000, 150, [](const QByteArray &) {});
        QTRY_VERIFY_WITH_TIMEOUT(stallFuture.isFinished(), 10000);
        const HttpResponse stallResp = stallFuture.result();
        QVERIFY(!stallResp.success);
        QVERIFY2(stallResp.error.contains(QStringLiteral("timed out")), qPrintable(stallResp.error));
    }

    void streamNon2xxJsonError()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            const QByteArray body = QByteArrayLiteral("{\"error\":{\"message\":\"bad model\"}}");
            socket->write("HTTP/1.1 400 Bad Request\r\n"
                          "Content-Type: application/json\r\n"
                          "Content-Length: " +
                          QByteArray::number(body.size()) +
                          "\r\n"
                          "Connection: close\r\n\r\n" +
                          body);
            socket->flush();
            socket->disconnectFromHost();
        };
        QVERIFY(server.start());

        bool callbackInvoked = false;
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future =
            client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("bad"), 5000, 5000, [&callbackInvoked](const QByteArray &) { callbackInvoked = true; });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        const HttpResponse resp = future.result();
        QVERIFY(!resp.success);
        QVERIFY(!callbackInvoked);
        QVERIFY2(resp.error.contains(QStringLiteral("bad model")), qPrintable(resp.error));
    }

    void streamAbortCancelsActiveReply()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Connection: close\r\n\r\n"
                          "data: {\"n\":1}\n\n");
            socket->flush();
            QTimer::singleShot(300, socket, [socket]() {
                socket->write("data: {\"n\":2}\n\ndata: [DONE]\n\n");
                socket->flush();
                socket->disconnectFromHost();
            });
        };
        QVERIFY(server.start());

        QList<QByteArray> chunks;
        QElapsedTimer abortTimer;
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future =
            client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("m"), 5000, 5000, [&chunks, &client, &abortTimer](const QByteArray &payload) {
                chunks.append(payload);
                if (chunks.size() == 1) {
                    abortTimer.start();
                    client.abort();
                }
            });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 5000);
        QVERIFY(abortTimer.isValid());
        QVERIFY2(abortTimer.elapsed() < 500, qPrintable(QString::number(abortTimer.elapsed())));
        QVERIFY(!future.result().success);
        QTest::qWait(350);
        QCOMPARE(chunks.size(), 1);
    }

    void streamAbortFinishesConnectPhase()
    {
        LlamaClient client;
        const QUrl url(QStringLiteral("http://%1:%2/v1/chat/completions").arg(kBlackHoleHost).arg(kBlackHolePort));
        bool callbackInvoked = false;
        QFuture<HttpResponse> future =
            client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QString(), 8000, 8000, [&callbackInvoked](const QByteArray &) { callbackInvoked = true; });
        if (future.isFinished())
            QSKIP("the connect finished immediately — nothing to abort mid-flight");

        client.abort();
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 8000);
        QVERIFY(!future.result().success);
        QVERIFY(!callbackInvoked);
        QCOMPARE(future.result().error, QStringLiteral("Operation canceled"));
    }

    void streamNonSse200FallsBackToError()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            const QByteArray body = QByteArrayLiteral("{\"error\":{\"message\":\"streaming disabled\"}}");
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: application/json\r\n"
                          "Content-Length: " +
                          QByteArray::number(body.size()) +
                          "\r\n"
                          "Connection: close\r\n\r\n" +
                          body);
            socket->flush();
            socket->disconnectFromHost();
        };
        QVERIFY(server.start());

        bool callbackInvoked = false;
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future =
            client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("m"), 5000, 5000, [&callbackInvoked](const QByteArray &) { callbackInvoked = true; });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        const HttpResponse resp = future.result();
        QVERIFY(!resp.success);
        QVERIFY(!callbackInvoked);
        QVERIFY2(resp.error.contains(QStringLiteral("streaming disabled")), qPrintable(resp.error));
    }

    void streamHugeResponseIsCapped()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Connection: close\r\n\r\n");
            const QByteArray chunk = QByteArrayLiteral("data: ") + QByteArray(1024 * 1024, 'a') + QByteArrayLiteral("\n\n");
            auto sent = std::make_shared<int>(0);
            const auto pump = [socket, chunk, sent]() {
                while (*sent < 68 && socket->state() == QAbstractSocket::ConnectedState && socket->bytesToWrite() < 4 * 1024 * 1024) {
                    socket->write(chunk);
                    ++(*sent);
                }
                if (*sent >= 68 && socket->state() == QAbstractSocket::ConnectedState)
                    socket->disconnectFromHost();
            };
            QObject::connect(socket, &QTcpSocket::bytesWritten, socket, [pump](qint64) { pump(); });
            pump();
        };
        QVERIFY(server.start());

        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future = client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QString(), 5000, 30000, [](const QByteArray &) {});

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 30000);
        QVERIFY(!future.result().success);
        QVERIFY2(future.result().error.contains(QStringLiteral("64 MB")), qPrintable(future.result().error));
    }

    void mockServerStreamsChatAndCompletionRoutes()
    {
        QVERIFY2(startMock({}, {QStringLiteral("--stream-chunks"), QStringLiteral("3"), QStringLiteral("--stream-delay-ms"), QStringLiteral("10")}) != 0, "the mock did not report a listening port");

        LlamaClient client;
        QList<QByteArray> chatChunks;
        const QUrl chatUrl(QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(m_mockPort));
        QFuture<HttpResponse> chatFuture = client.postJsonStream(
            chatUrl, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("m"), 5000, 5000, [&chatChunks](const QByteArray &payload) { chatChunks.append(payload); });
        QTRY_VERIFY_WITH_TIMEOUT(chatFuture.isFinished(), 10000);
        QVERIFY2(chatFuture.result().success, qPrintable(chatFuture.result().error));
        QCOMPARE(chatChunks.size(), 3);
        for (const QByteArray &c : chatChunks) {
            const QJsonObject obj = QJsonDocument::fromJson(c).object();
            QVERIFY(!obj.value(QStringLiteral("choices")).toArray().first().toObject().value(QStringLiteral("delta")).toObject().value(QStringLiteral("content")).toString().isEmpty());
        }

        QList<QByteArray> cmplChunks;
        const QUrl cmplUrl(QStringLiteral("http://127.0.0.1:%1/v1/completions").arg(m_mockPort));
        QFuture<HttpResponse> cmplFuture = client.postJsonStream(
            cmplUrl, QByteArrayLiteral("{\"stream\":true}"), QString(), QStringLiteral("m"), 5000, 5000, [&cmplChunks](const QByteArray &payload) { cmplChunks.append(payload); });
        QTRY_VERIFY_WITH_TIMEOUT(cmplFuture.isFinished(), 10000);
        QVERIFY2(cmplFuture.result().success, qPrintable(cmplFuture.result().error));
        QCOMPARE(cmplChunks.size(), 3);
        for (const QByteArray &c : cmplChunks) {
            const QJsonObject obj = QJsonDocument::fromJson(c).object();
            QVERIFY(!obj.value(QStringLiteral("choices")).toArray().first().toObject().value(QStringLiteral("text")).toString().isEmpty());
        }
    }

    void resolvedConnectionPreservesDefaultTimeouts()
    {
        ResolvedConnection conn;
        conn.baseUrl = QStringLiteral("http://127.0.0.1:8080");
        const ConnectionConfig cfg = conn.toConnectionConfig();
        QVERIFY(cfg.connectionTimeoutMs > 0);
        QVERIFY(cfg.responseTimeoutMs > 0);
    }

    void postJsonWithZeroConnectionTimeoutSucceeds()
    {
        QVERIFY2(startMock({}) != 0, "the mock did not report a listening port");
        LlamaClient client;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_mockPort));
        QFuture<HttpResponse> future = client.postJson(url, QByteArrayLiteral("{\"messages\":[]}"), QString(), QStringLiteral("m"), 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        QVERIFY2(future.result().success, qPrintable(future.result().error));
    }

    void requestJournalTruncatesOversizedExcerpt()
    {
        const QByteArray bigText(RequestJournal::kExcerptLimit * 3, 'x');
        const QByteArray json = QByteArrayLiteral("{\"choices\":[{\"message\":{\"content\":\"") + bigText + QByteArrayLiteral("\"}}]}");
        const QString excerpt = RequestJournal::excerptOf(json);
        QVERIFY(excerpt.size() <= RequestJournal::kExcerptLimit + 1);
        QVERIFY(excerpt.endsWith(QStringLiteral("…")));
    }

    void streamAbortDuringFinalDrainReturnsCanceled()
    {
        SseTestServer server;
        server.onRequest = [](QTcpSocket *socket, const QByteArray &) {
            const QByteArray body = QByteArrayLiteral("data: {\"a\":1}\n\ndata: {\"a\":2}\n\n");
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Content-Length: " +
                          QByteArray::number(body.size()) +
                          "\r\n"
                          "Connection: close\r\n\r\n" +
                          body);
            socket->flush();
            socket->disconnectFromHost();
        };
        QVERIFY(server.start());

        LlamaClient client;
        int seen = 0;
        const QUrl url = LlamaClient::endpointUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.port()));
        QFuture<HttpResponse> future = client.postJsonStream(url, QByteArrayLiteral("{\"stream\":true}"), QString(), QString(), 5000, 5000, [&client, &seen](const QByteArray &) {
            ++seen;
            client.abort();
        });

        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 10000);
        QCOMPARE(seen, 1);
        QVERIFY(!future.result().success);
    }

private:
    // Spawns the mock with extra KEY=VALUE environment entries and returns
    // the port it bound (0 on failure, with its stderr in m_mockStderr).
    int startMock(const QStringList &extraEnv = {}, const QStringList &extraArgs = {})
    {
        m_mockStderr.clear();
        m_mockPort = 0;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const QString &entry : extraEnv) {
            const int eq = entry.indexOf(QLatin1Char('='));
            environment.insert(entry.left(eq), entry.mid(eq + 1));
        }
        m_mock.setProcessEnvironment(environment);
        QStringList args{QStringLiteral("--port"), QStringLiteral("0")};
        args += extraArgs;
        m_mock.start(QString::fromUtf8(GLADLLM_MOCK_SERVER), args);
        if (!m_mock.waitForStarted())
            return 0;
        const QByteArray listening = QByteArrayLiteral("llama server listening on http://127.0.0.1:");
        QElapsedTimer timer;
        timer.start();
        while (!m_mockStderr.contains(listening) && timer.elapsed() < 10000) {
            m_mockStderr += m_mock.readAllStandardError();
            m_mock.waitForReadyRead(100);
        }
        const int from = m_mockStderr.indexOf(listening);
        if (from < 0)
            return 0;
        const int begin = from + listening.size();
        const int end = m_mockStderr.indexOf('\n', begin);
        m_mockPort = m_mockStderr.mid(begin, end - begin).trimmed().toInt();
        return m_mockPort;
    }

    QProcess m_mock;
    QByteArray m_mockStderr;
    int m_mockPort = 0;
};

QTEST_MAIN(TestLlamaClient)
#include "test_llama_client.moc"
