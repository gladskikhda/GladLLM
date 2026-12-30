#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "FakeRuntimeSettings.h"
#include "gladllm/InstalledState.h"
#include "gladllm/KnownModels.h"
#include "gladllm/ModelCatalog.h"
#include "gladllm/ModelInstallTransaction.h"
#include "gladllm/ModelPreset.h"
#include "gladllm/ModelRegistry.h"
#include "gladllm/RuntimePaths.h"
#include "gladllm/StagedInstall.h"
#include "gladllm/TaskRegistry.h"

using gladllm::HfFile;
using gladllm::InstalledState;
using gladllm::KnownModels;
using gladllm::ModelCatalog;
using gladllm::ModelInstallTransaction;
using gladllm::ModelPreset;
using gladllm::ModelRegistry;
using gladllm::RuntimePaths;
using gladllm::StagedInstall;
using gladllm::TaskRegistry;

namespace {

HfFile file(const QString &path, qint64 size, bool isDir = false)
{
    HfFile f;
    f.path = path;
    f.name = ModelCatalog::leafName(path);
    f.size = size;
    f.isDir = isDir;
    f.type = isDir ? QStringLiteral("directory") : QStringLiteral("file");
    return f;
}

bool write(const QString &dir, const QString &name)
{
    QFile f(QDir(dir).filePath(name));
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write("GGUF placeholder") >= 0;
}

QByteArray fakeGguf(int size, char fill)
{
    QByteArray data(size, fill);
    data.replace(0, 4, "GGUF");
    return data;
}

QString sha256Of(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

class MockHubServer : public QObject
{
public:
    QHash<QString, QByteArray> files;  // "/org/repo/resolve/rev/file" -> bytes
    QString treeRepo = QStringLiteral("org/repo");
    QString revision = QStringLiteral("rev123");
    QString dropFileSuffix;
    bool failOnDrop = true;
    int rangeRequests = 0;
    int mmprojRequests = 0;
    QStringList requestedPaths;

    bool start()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                m_buf.insert(socket, QByteArray());
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { onRead(socket); });
                connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                    m_buf.remove(socket);
                    socket->deleteLater();
                });
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QUrl baseUrl() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort())); }

private:
    QHash<QTcpSocket *, QByteArray> m_buf;
    QTcpServer m_server;

    static qint64 parseRangeStart(const QString &range)
    {
        if (!range.startsWith(QStringLiteral("bytes=")))
            return -1;
        const QString rest = range.mid(6);
        const int dash = rest.indexOf(QLatin1Char('-'));
        return dash > 0 ? rest.left(dash).toLongLong() : -1;
    }

    void onRead(QTcpSocket *socket)
    {
        m_buf[socket] += socket->readAll();
        const int end = m_buf[socket].indexOf("\r\n\r\n");
        if (end < 0)
            return;
        const QByteArray head = m_buf[socket].left(end);
        m_buf[socket].remove(0, end + 4);
        const QList<QByteArray> lines = head.split('\n');
        const QList<QByteArray> reqLine = lines.first().trimmed().split(' ');
        if (reqLine.size() < 2)
            return;
        const QString path = QString::fromLatin1(reqLine.at(1)).section(QLatin1Char('?'), 0, 0);
        requestedPaths.append(path);
        QString range;
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray l = lines.at(i).trimmed();
            if (l.toLower().startsWith("range:"))
                range = QString::fromLatin1(l.mid(6).trimmed());
        }
        if (path.startsWith(QStringLiteral("/api/models/")) && path.contains(QStringLiteral("/tree/"))) {
            const QString rest = path.mid(12);
            const int treeIdx = rest.indexOf(QStringLiteral("/tree/"));
            const QString repo = rest.left(treeIdx);
            const QString rev = rest.mid(treeIdx + 6);
            QJsonArray arr;
            const QString prefix = QStringLiteral("/%1/resolve/%2/").arg(repo, rev);
            for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
                if (!it.key().startsWith(prefix))
                    continue;
                const QString name = it.key().mid(prefix.size());
                arr.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("lfs")},
                    {QStringLiteral("path"), name},
                    {QStringLiteral("size"), it.value().size()},
                    {QStringLiteral("lfs"), QJsonObject{{QStringLiteral("oid"), sha256Of(it.value())}, {QStringLiteral("size"), it.value().size()}}},
                });
            }
            const QByteArray body = QJsonDocument(arr).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->flush();
            return;
        }
        if (!files.contains(path)) {
            socket->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->flush();
            return;
        }
        if (path.contains(QStringLiteral("mmproj")))
            ++mmprojRequests;
        const QByteArray data = files.value(path);
        const QByteArray etag = "\"etag-" + QByteArray::number(data.size()) + "\"";
        if (failOnDrop && !dropFileSuffix.isEmpty() && path.endsWith(dropFileSuffix) && range.isEmpty()) {
            const int half = data.size() / 2;
            socket->write("HTTP/1.1 200 OK\r\nETag: " + etag + "\r\nContent-Length: " + QByteArray::number(data.size()) + "\r\nConnection: close\r\n\r\n" + data.left(half));
            socket->flush();
            socket->disconnectFromHost();
            return;
        }
        if (!range.isEmpty()) {
            ++rangeRequests;
            const qint64 start = parseRangeStart(range);
            const QByteArray body = (start >= 0 && start < data.size()) ? data.mid(int(start)) : QByteArray();
            socket->write("HTTP/1.1 206 Partial Content\r\nETag: " + etag + "\r\nContent-Range: bytes " + QByteArray::number(start) + "-" + QByteArray::number(start + body.size() - 1) + "/" +
                          QByteArray::number(data.size()) + "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->flush();
            return;
        }
        socket->write("HTTP/1.1 200 OK\r\nETag: " + etag + "\r\nContent-Length: " + QByteArray::number(data.size()) + "\r\nConnection: close\r\n\r\n" + data);
        socket->flush();
    }
};

}  // namespace

// Pure logic extracted from ModelInstaller: repo directory naming, model/mmproj
// selection from a HF tree, and the idle-state safety of cancel/shutdown.
class TestModelInstallTransaction : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;

private slots:
    void initTestCase() { QVERIFY(m_dir.isValid()); }

    void repoDirNameSanitizes()
    {
        QCOMPARE(ModelInstallTransaction::repoDirName(QStringLiteral("org/repo")), QStringLiteral("org__repo"));
        // Hostile characters and backslashes are replaced (per segment; the
        // joiner between segments is a double underscore).
        QCOMPARE(ModelInstallTransaction::repoDirName(QStringLiteral("o*g/r:e\\p")), QStringLiteral("o_g__r_e_p"));
        // Dot segments are dropped.
        QCOMPARE(ModelInstallTransaction::repoDirName(QStringLiteral("../x/../repo")), QStringLiteral("x__repo"));
        // Nothing usable falls back to a fixed name.
        QCOMPARE(ModelInstallTransaction::repoDirName(QStringLiteral("../..")), QStringLiteral("model"));
        QCOMPARE(ModelInstallTransaction::repoDirName(QStringLiteral("  ")), QStringLiteral("model"));
    }

    void selectPicksLargestSingle()
    {
        const QList<HfFile> tree = {
            file(QStringLiteral("model/small-Q4_K_M.gguf"), 10),
            file(QStringLiteral("model/big-Q8_0.gguf"), 100),
            file(QStringLiteral("README.md"), 1),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(tree, QString(), QString(), &models, mmproj);
        QCOMPARE(models.size(), 1);
        QCOMPARE(models.first(), QStringLiteral("model/big-Q8_0.gguf"));
        QVERIFY(mmproj.isEmpty());
    }

    void selectPicksPreferredSingle()
    {
        const QList<HfFile> tree = {
            file(QStringLiteral("a/big-Q8_0.gguf"), 100),
            file(QStringLiteral("b/small-Q4_K_M.gguf"), 10),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(tree, QStringLiteral("small-Q4_K_M.gguf"), QString(), &models, mmproj);
        QCOMPARE(models.size(), 1);
        QCOMPARE(models.first(), QStringLiteral("b/small-Q4_K_M.gguf"));
    }

    void selectPicksLargestMultiPartGroup()
    {
        const QList<HfFile> tree = {
            file(QStringLiteral("m/model-00001-of-00002.gguf"), 50),
            file(QStringLiteral("m/model-00002-of-00002.gguf"), 60),
            file(QStringLiteral("m/single-Q4_K_M.gguf"), 80),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(tree, QString(), QString(), &models, mmproj);
        // 110 (group) beats 80 (single); parts are ordered by split index.
        QCOMPARE(models.size(), 2);
        QCOMPARE(models.first(), QStringLiteral("m/model-00001-of-00002.gguf"));
        QCOMPARE(models.last(), QStringLiteral("m/model-00002-of-00002.gguf"));
    }

    void selectPicksPreferredGroupAndMmproj()
    {
        const QList<HfFile> tree = {
            file(QStringLiteral("m/model-00001-of-00002.gguf"), 50),
            file(QStringLiteral("m/model-00002-of-00002.gguf"), 60),
            file(QStringLiteral("m/other-00001-of-00002.gguf"), 500),
            file(QStringLiteral("m/other-00002-of-00002.gguf"), 500),
            file(QStringLiteral("m/mmproj-model.gguf"), 5),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(tree, QStringLiteral("model-00001-of-00002.gguf"), QStringLiteral("mmproj-model.gguf"), &models, mmproj);
        QCOMPARE(models.size(), 2);
        QVERIFY(models.contains(QStringLiteral("m/model-00001-of-00002.gguf")));
        QVERIFY(models.contains(QStringLiteral("m/model-00002-of-00002.gguf")));
        QCOMPARE(mmproj, QStringLiteral("m/mmproj-model.gguf"));
    }

    void selectSkipsDirsAndDefaultsToFirstProjector()
    {
        const QList<HfFile> tree = {
            file(QStringLiteral("dir"), 0, /*isDir=*/true),
            file(QStringLiteral("d/model.gguf"), 1),
            file(QStringLiteral("d/mmproj-b.gguf"), 1),
            file(QStringLiteral("d/mmproj-a.gguf"), 1),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(tree, QString(), QString(), &models, mmproj);
        QCOMPARE(models.size(), 1);
        QCOMPARE(models.first(), QStringLiteral("d/model.gguf"));
        // No preference: the first projector in tree order wins.
        QCOMPARE(mmproj, QStringLiteral("d/mmproj-b.gguf"));
    }

    // Publishing an install replaces the whole <org>__<repo> folder, so a second
    // quantization installed from the same repo used to take the first one with
    // it (ADR 122). What the install does not write has to move into the staging
    // directory first.
    void publishingKeepsTheQuantizationsAlreadyInstalled()
    {
        const QString repoDir = QDir(m_dir.path()).filePath(QStringLiteral("org__repo"));
        const QString staging = QDir(m_dir.path()).filePath(QStringLiteral("staging"));
        QVERIFY(QDir().mkpath(repoDir));
        QVERIFY(QDir().mkpath(staging));

        // The folder as an earlier install of Q8_0 left it.
        QVERIFY(write(repoDir, QStringLiteral("model-Q8_0.gguf")));
        QVERIFY(write(repoDir, QStringLiteral("mmproj-model-F16.gguf")));
        QVERIFY(write(repoDir, QStringLiteral("README.md")));
        // A partial download of an install that never published.
        QVERIFY(write(repoDir, QStringLiteral("model-Q8_0.gguf.part")));
        // The staging directory of the new install: it downloaded Q4_K_M and the
        // projector again.
        QVERIFY(write(staging, QStringLiteral("model-Q4_K_M.gguf")));
        QVERIFY(write(staging, QStringLiteral("mmproj-model-F16.gguf")));

        QString error;
        QVERIFY2(ModelInstallTransaction::preserveExistingFiles(repoDir, staging, {QStringLiteral("model-Q4_K_M.gguf"), QStringLiteral("mmproj-model-F16.gguf")}, &error), qPrintable(error));

        // Everything the new install did not write came along, partials did not.
        QVERIFY(QFile::exists(QDir(staging).filePath(QStringLiteral("model-Q8_0.gguf"))));
        QVERIFY(QFile::exists(QDir(staging).filePath(QStringLiteral("README.md"))));
        QVERIFY(!QFile::exists(QDir(staging).filePath(QStringLiteral("model-Q8_0.gguf.part"))));
        // The file the install writes itself is untouched: the verified copy wins.
        QVERIFY(!QFile::exists(QDir(repoDir).filePath(QStringLiteral("model-Q4_K_M.gguf"))));
        QVERIFY(!QFile::exists(QDir(repoDir).filePath(QStringLiteral("model-Q8_0.gguf"))));
        QVERIFY(QFile::exists(QDir(repoDir).filePath(QStringLiteral("mmproj-model-F16.gguf"))));
    }

    // A file the install does not write but that a resumed staging directory
    // already holds: the older copy in the folder goes, the staging one stays.
    void aFileAlreadyInTheStagingDirectoryIsNotOverwritten()
    {
        const QString repoDir = QDir(m_dir.path()).filePath(QStringLiteral("org__repo2"));
        const QString staging = QDir(m_dir.path()).filePath(QStringLiteral("staging2"));
        QVERIFY(QDir().mkpath(repoDir));
        QVERIFY(QDir().mkpath(staging));
        QVERIFY(write(repoDir, QStringLiteral("README.md")));
        QVERIFY(write(staging, QStringLiteral("README.md")));

        QString error;
        QVERIFY2(ModelInstallTransaction::preserveExistingFiles(repoDir, staging, {QStringLiteral("model-Q4_K_M.gguf")}, &error), qPrintable(error));
        QVERIFY(QFile::exists(QDir(staging).filePath(QStringLiteral("README.md"))));
        QVERIFY(QDir(repoDir).entryList(QDir::Files).isEmpty());
    }

    void preserveIsANoOpWhenTheFolderDoesNotExistYet()
    {
        const QString staging = QDir(m_dir.path()).filePath(QStringLiteral("staging3"));
        QVERIFY(QDir().mkpath(staging));
        QString error;
        QVERIFY(ModelInstallTransaction::preserveExistingFiles(QDir(m_dir.path()).filePath(QStringLiteral("absent")), staging, {}, &error));
        QVERIFY(error.isEmpty());
    }

    // ADR 112: a model install publishes by atomic rename, so a failed or
    // cancelled install cannot leave a half-populated <org>__<repo> in
    // <modelsDir> for the next scan to adopt. The transaction must also give the
    // shared install lock back when it is cancelled.
    void cancelledInstallLeavesNoModelDirectoryAndReleasesTheLock()
    {
        FakeRuntimeSettings runtimeSettings;
        runtimeSettings.runtimeRootDir_ = m_dir.filePath(QStringLiteral("runtime"));
        runtimeSettings.runtimeModelsDir_ = m_dir.filePath(QStringLiteral("models"));
        InstalledState installed(runtimeSettings);

        const RuntimePaths paths(runtimeSettings.runtimeRootDir(), runtimeSettings.runtimeModelsDir());
        paths.ensureDirectories();

        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("blockRecognition"), QStringLiteral("Block recognition"), {QStringLiteral("check")});
        tasks.setDefaultTask(QStringLiteral("blockRecognition"));
        KnownModels models;
        ModelInstallTransaction tx(runtimeSettings, installed, models, tasks);
        tx.cancel();

        // Nothing appeared in <modelsDir>, and the lock is free again.
        QVERIFY(ModelRegistry::scanModelsDir(paths.modelsDir()).isEmpty());
        QVERIFY(installed.installLock().tryLock(0));
        installed.installLock().unlock();
    }

    void cancelAndShutdownAreSafeWhenIdle()
    {
        FakeRuntimeSettings runtimeSettings;
        runtimeSettings.runtimeRootDir_ = m_dir.filePath(QStringLiteral("runtime"));
        runtimeSettings.runtimeModelsDir_ = m_dir.filePath(QStringLiteral("models"));

        InstalledState installed(runtimeSettings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("blockRecognition"), QStringLiteral("Block recognition"), {QStringLiteral("check")});
        tasks.setDefaultTask(QStringLiteral("blockRecognition"));
        KnownModels models;
        ModelInstallTransaction tx(runtimeSettings, installed, models, tasks);
        QCOMPARE(tx.state(), ModelInstallTransaction::State::Idle);
        QVERIFY(!tx.busy());

        tx.cancel();
        QCOMPARE(tx.state(), ModelInstallTransaction::State::Idle);
        QVERIFY(!tx.busy());

        // installPrepared() without a prepared plan reports an error, not a crash.
        tx.installPrepared();
        QCOMPARE(tx.state(), ModelInstallTransaction::State::Error);
        QVERIFY(!tx.statusMessage().isEmpty());

        tx.shutdown();
    }

    void resumeSkipsCompletedMmprojAndCommitsCleanly()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;

        const QByteArray modelData = fakeGguf(8192, 'M');
        const QByteArray mmprojData = fakeGguf(2048, 'V');
        MockHubServer server;
        server.files.insert(QStringLiteral("/org/repo/resolve/rev123/model-Q4_K_M.gguf"), modelData);
        server.files.insert(QStringLiteral("/org/repo/resolve/rev123/mmproj-F16.gguf"), mmprojData);
        server.dropFileSuffix = QStringLiteral("model-Q4_K_M.gguf");
        QVERIFY(server.start());

        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.setHubBaseUrl(server.baseUrl());
        tx.setRetryDelaysMs({});

        ModelPreset preset;
        preset.id = QStringLiteral("test");
        preset.repo = QStringLiteral("org/repo");
        preset.revision = QStringLiteral("rev123");
        preset.model = QStringLiteral("model-Q4_K_M.gguf");
        preset.mmproj = QStringLiteral("mmproj-F16.gguf");
        preset.title = QStringLiteral("Test Model");
        preset.sha256.insert(QStringLiteral("model-q4_k_m.gguf"), sha256Of(modelData));
        preset.sha256.insert(QStringLiteral("mmproj-f16.gguf"), sha256Of(mmprojData));

        tx.prepare(preset, QStringLiteral("translate"));
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::ReadyToDownload), 5000);
        tx.installPrepared();
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Error), 5000);

        QVERIFY(tx.canResume());
        QVERIFY(tx.progress() > 0.0 && tx.progress() < 1.0);
        const QString stagingDir = StagedInstall::stagingPathFor(installed.paths().modelStagingDir(), QStringLiteral("model-org__repo"));
        QVERIFY(QFileInfo::exists(QDir(stagingDir).filePath(QStringLiteral("model-Q4_K_M.gguf.part"))));
        QVERIFY(QFileInfo::exists(QDir(stagingDir).filePath(QStringLiteral("mmproj-F16.gguf"))));
        QCOMPARE(server.mmprojRequests, 1);

        server.failOnDrop = false;
        tx.resume();
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Idle), 5000);

        QVERIFY(!tx.canResume());
        QCOMPARE(server.rangeRequests, 1);
        QCOMPARE(server.mmprojRequests, 1);  // completed mmproj was skipped, not re-downloaded
        const QString finalDir = QDir(settings.runtimeModelsDir()).filePath(QStringLiteral("org__repo"));
        QVERIFY(QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("model-Q4_K_M.gguf"))));
        QVERIFY(QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("mmproj-F16.gguf"))));
        QVERIFY(!QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("mmproj-F16-1.gguf"))));
        QVERIFY(!QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("model-Q4_K_M.gguf.part"))));
        QVERIFY(!QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("model-Q4_K_M.gguf.part.meta"))));
        QVERIFY(!QFileInfo::exists(stagingDir));
    }

    void shutdownAfterFailedDownloadDeletesStagingPartials()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;

        const QByteArray modelData = fakeGguf(6000, 'A');
        MockHubServer server;
        server.files.insert(QStringLiteral("/org/repo/resolve/rev123/model-Q4_K_M.gguf"), modelData);
        server.dropFileSuffix = QStringLiteral("model-Q4_K_M.gguf");
        QVERIFY(server.start());

        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.setHubBaseUrl(server.baseUrl());
        tx.setRetryDelaysMs({});

        ModelPreset preset;
        preset.id = QStringLiteral("test");
        preset.repo = QStringLiteral("org/repo");
        preset.revision = QStringLiteral("rev123");
        preset.model = QStringLiteral("model-Q4_K_M.gguf");
        preset.sha256.insert(QStringLiteral("model-q4_k_m.gguf"), sha256Of(modelData));

        tx.prepare(preset, QStringLiteral("translate"));
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::ReadyToDownload), 5000);
        tx.installPrepared();
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Error), 5000);

        const QString stagingDir = StagedInstall::stagingPathFor(installed.paths().modelStagingDir(), QStringLiteral("model-org__repo"));
        QVERIFY(QFileInfo::exists(QDir(stagingDir).filePath(QStringLiteral("model-Q4_K_M.gguf.part"))));

        tx.shutdown();
        QVERIFY(!tx.canResume());
        QVERIFY(!QFileInfo::exists(stagingDir));
    }

    void cancelAfterFailedDownloadDeletesStagingAndResetsIdle()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;

        const QByteArray modelData = fakeGguf(6000, 'C');
        MockHubServer server;
        server.files.insert(QStringLiteral("/org/repo/resolve/rev123/model-Q4_K_M.gguf"), modelData);
        server.dropFileSuffix = QStringLiteral("model-Q4_K_M.gguf");
        QVERIFY(server.start());

        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.setHubBaseUrl(server.baseUrl());
        tx.setRetryDelaysMs({});

        ModelPreset preset;
        preset.id = QStringLiteral("test");
        preset.repo = QStringLiteral("org/repo");
        preset.revision = QStringLiteral("rev123");
        preset.model = QStringLiteral("model-Q4_K_M.gguf");
        preset.sha256.insert(QStringLiteral("model-q4_k_m.gguf"), sha256Of(modelData));

        tx.prepare(preset, QStringLiteral("translate"));
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::ReadyToDownload), 5000);
        tx.installPrepared();
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Error), 5000);
        QVERIFY(tx.canResume());

        const QString stagingDir = StagedInstall::stagingPathFor(installed.paths().modelStagingDir(), QStringLiteral("model-org__repo"));
        QVERIFY(QFileInfo::exists(stagingDir));

        tx.cancel();
        QCOMPARE(tx.state(), ModelInstallTransaction::State::Idle);
        QVERIFY(!tx.canResume());
        QVERIFY(!QFileInfo::exists(stagingDir));
    }

    void cancelDoesNotUnlockExternallyHeldInstallLock()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        QVERIFY(installed.paths().ensureDirectories().isEmpty());

        QLockFile external(installed.paths().installLockPath());
        QVERIFY(external.tryLock(0));

        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;
        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.cancel();
        QVERIFY(external.isLocked());
        tx.shutdown();
        QVERIFY(external.isLocked());
        external.unlock();
    }

    void preserveExistingFilesRecordsMovedPaths()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString finalDir = temp.filePath(QStringLiteral("final"));
        const QString stagingDir = temp.filePath(QStringLiteral("staging"));
        QVERIFY(QDir().mkpath(finalDir));
        QVERIFY(QDir().mkpath(stagingDir));
        QVERIFY(write(finalDir, QStringLiteral("old-Q4_K_M.gguf")));
        QVERIFY(write(finalDir, QStringLiteral("new-Q8_0.gguf")));

        QString err;
        QStringList moved;
        QVERIFY2(ModelInstallTransaction::preserveExistingFiles(finalDir, stagingDir, {QStringLiteral("new-Q8_0.gguf")}, &err, &moved), qPrintable(err));
        QCOMPARE(moved.size(), 1);
        QVERIFY(moved.first().endsWith(QStringLiteral("old-Q4_K_M.gguf")));
        QVERIFY(QFileInfo::exists(QDir(stagingDir).filePath(QStringLiteral("old-Q4_K_M.gguf"))));
        QVERIFY(!QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("old-Q4_K_M.gguf"))));
    }

    void refusedHubTokenFailsPrepareWithoutNetwork()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        MockHubServer hub;
        QVERIFY(hub.start());

        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;

        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.setHubBaseUrl(hub.baseUrl());
        tx.setSecretProvider([](gladllm::SecretKind kind, const QString &) {
            gladllm::SecretValue value;
            if (kind == gladllm::SecretKind::ModelHubToken) {
                value.status = gladllm::SecretStatus::Refused;
                value.error = QStringLiteral("Keychain refused token");
            }
            return value;
        });

        ModelPreset preset;
        preset.id = QStringLiteral("p1");
        preset.repo = QStringLiteral("org/repo");
        preset.title = QStringLiteral("Demo");

        tx.prepare(preset, QStringLiteral("translate"));
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Error), 5000);
        QCOMPARE(tx.statusMessage(), QStringLiteral("Keychain refused token"));
        QVERIFY(hub.requestedPaths.isEmpty());
    }

    void selectSkipsDraftFilesAndIncompleteSplitSets()
    {
        const QList<HfFile> draftTree = {
            file(QStringLiteral("m/model-DSpark-F16.gguf"), 500),
            file(QStringLiteral("m/model-Q4_K_M.gguf"), 100),
        };
        QStringList models;
        QString mmproj;
        ModelInstallTransaction::selectModelFiles(draftTree, QString(), QString(), &models, mmproj);
        QCOMPARE(models, QStringList{QStringLiteral("m/model-Q4_K_M.gguf")});

        const QList<HfFile> incompleteSplit = {
            file(QStringLiteral("m/big-00001-of-00003.gguf"), 300),
            file(QStringLiteral("m/big-00003-of-00003.gguf"), 300),
            file(QStringLiteral("m/complete-Q4_K_M.gguf"), 100),
        };
        ModelInstallTransaction::selectModelFiles(incompleteSplit, QStringLiteral("big-00001-of-00003.gguf"), QString(), &models, mmproj);
        QCOMPARE(models, QStringList{QStringLiteral("m/complete-Q4_K_M.gguf")});

        ModelInstallTransaction::selectModelFiles(incompleteSplit, QString(), QString(), &models, mmproj);
        QCOMPARE(models, QStringList{QStringLiteral("m/complete-Q4_K_M.gguf")});
    }

    void crossRepoMtpResolvesShaFromMtpTree()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeRuntimeSettings settings;
        settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
        settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));
        InstalledState installed(settings);
        TaskRegistry tasks;
        tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translate"));
        tasks.setDefaultTask(QStringLiteral("translate"));
        KnownModels models;

        const QByteArray modelData = fakeGguf(4096, 'M');
        const QByteArray draftData = fakeGguf(1024, 'D');
        MockHubServer hub;
        hub.files.insert(QStringLiteral("/org/main/resolve/revMain/model-Q4_K_M.gguf"), modelData);
        hub.files.insert(QStringLiteral("/org/draft/resolve/revDraft/draft-DSpark-F16.gguf"), draftData);
        QVERIFY(hub.start());

        ModelInstallTransaction tx(settings, installed, models, tasks);
        tx.setHubBaseUrl(hub.baseUrl());
        tx.setRetryDelaysMs({});

        ModelPreset preset;
        preset.id = QStringLiteral("mtp-test");
        preset.repo = QStringLiteral("org/main");
        preset.revision = QStringLiteral("revMain");
        preset.model = QStringLiteral("model-Q4_K_M.gguf");
        preset.mtp = QStringLiteral("draft-DSpark-F16.gguf");
        preset.mtpRepo = QStringLiteral("org/draft");
        preset.mtpRevision = QStringLiteral("revDraft");
        preset.title = QStringLiteral("Cross Repo MTP");

        tx.prepare(preset, QStringLiteral("translate"));
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::ReadyToDownload), 5000);
        tx.installPrepared();
        QTRY_COMPARE_WITH_TIMEOUT(int(tx.state()), int(ModelInstallTransaction::State::Idle), 5000);

        const QString finalDir = QDir(settings.runtimeModelsDir()).filePath(QStringLiteral("org__main"));
        QVERIFY(QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("model-Q4_K_M.gguf"))));
        QVERIFY(QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("draft-DSpark-F16.gguf"))));
    }
};

QTEST_MAIN(TestModelInstallTransaction)
#include "test_model_install_transaction.moc"
