#include <QDateTime>
#include <QDir>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QtTest>

#include "FakeRuntimeSettings.h"
#include "gladllm/LogDocumentSync.h"
#include "gladllm/RequestJournal.h"
#include "gladllm/RuntimeLog.h"
#include "gladllm/RuntimePaths.h"

using gladllm::LogDocumentSync;
using gladllm::RequestJournal;
using gladllm::RuntimeLog;
using gladllm::RuntimePaths;

class TestRuntimeLog : public QObject
{
    Q_OBJECT

private slots:
    void syncIncrementalAppendDropHeaderAndPause();
    void runtimeLogMirrorsJournalAndClears();
};

void TestRuntimeLog::syncIncrementalAppendDropHeaderAndPause()
{
    QTextDocument doc;
    LogDocumentSync sync;
    sync.attach(&doc);

    sync.apply({QStringLiteral("one"), QStringLiteral("two")}, 0, QStringLiteral("HDR"));
    QCOMPARE(doc.toPlainText(), QStringLiteral("HDR\none\ntwo"));

    sync.apply({QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three")}, 0, QStringLiteral("HDR2"));
    QCOMPARE(doc.toPlainText(), QStringLiteral("HDR2\none\ntwo\nthree"));

    sync.apply({QStringLiteral("two"), QStringLiteral("three")}, 1, QStringLiteral("HDR2"));
    QCOMPARE(doc.toPlainText(), QStringLiteral("HDR2\ntwo\nthree"));

    sync.setPaused(true);
    sync.apply({QStringLiteral("four")}, 0, QString());
    QCOMPARE(doc.toPlainText(), QStringLiteral("HDR2\ntwo\nthree"));

    sync.setPaused(false);
    sync.apply({QStringLiteral("four")}, 0, QString());
    QCOMPARE(doc.toPlainText(), QStringLiteral("four"));
}

void TestRuntimeLog::runtimeLogMirrorsJournalAndClears()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRuntimeSettings settings;
    settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));

    RequestJournal::instance().clear();
    RuntimeLog log(settings);
    QTextDocument journalDoc;
    log.attachJournalView(&journalDoc);
    log.setLogViewVisible(true);

    QCOMPARE(RuntimePaths::normalized(log.serverLogDir()), RuntimePaths::normalized(RuntimePaths(settings.runtimeRootDir_, settings.runtimeModelsDir_).logsDir()));

    RequestJournal::Record rec;
    rec.at = QDateTime::currentDateTime();
    rec.endpoint = QStringLiteral("http://127.0.0.1:8080/v1/chat/completions");
    rec.model = QStringLiteral("demo");
    rec.status = 200;
    rec.excerpt = QStringLiteral("hello");
    RequestJournal::instance().record(rec);

    QVERIFY(log.journalLineCount() >= 1);
    QVERIFY(journalDoc.toPlainText().contains(QStringLiteral("hello")));
    QVERIFY(log.combinedLog().contains(QStringLiteral("demo")));

    log.clearServerLog();
    QCOMPARE(log.journalLineCount(), 0);
    QVERIFY(journalDoc.toPlainText().isEmpty());
}

QTEST_MAIN(TestRuntimeLog)
#include "test_runtime_log.moc"
