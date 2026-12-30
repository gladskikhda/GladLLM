#include <QDir>
#include <QTemporaryDir>
#include <QtTest>

#include "FakeRuntimeSettings.h"
#include "gladllm/KnownModels.h"
#include "gladllm/RuntimeHost.h"
#include "gladllm/TaskRegistry.h"

using gladllm::KnownModels;
using gladllm::RuntimeHost;
using gladllm::RuntimeHostOptions;
using gladllm::SecretKind;
using gladllm::SecretStatus;
using gladllm::SecretValue;
using gladllm::TaskRegistry;

namespace {

TaskRegistry makeTasks()
{
    TaskRegistry tasks;
    tasks.registerTask(QStringLiteral("translate"), QStringLiteral("Translation"));
    tasks.setDefaultTask(QStringLiteral("translate"));
    return tasks;
}

}  // namespace

class TestRuntimeHost : public QObject
{
    Q_OBJECT

private slots:
    void secondHostIsLockedOutUntilFirstShutsDown();
    void disabledGuardAllowsMultipleHosts();
    void wiresSecretProviderRetranslateAndIdempotentShutdown();
    void singleInstanceGuardReportsSpecificErrorKinds();
};

void TestRuntimeHost::secondHostIsLockedOutUntilFirstShutsDown()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRuntimeSettings settings;
    settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));

    RuntimeHost first(settings, makeTasks(), KnownModels{});
    QVERIFY(first.soleInstance());
    QVERIFY(!first.runtime().lockedOut());

    RuntimeHost second(settings, makeTasks(), KnownModels{});
    QVERIFY(!second.soleInstance());
    QVERIFY(second.runtime().lockedOut());
    QVERIFY(!second.singleInstanceError().isEmpty());

    first.shutdown();
    second.runtime().refreshSingleInstanceLock();
    QVERIFY(!second.runtime().lockedOut());
    second.shutdown();
}

void TestRuntimeHost::disabledGuardAllowsMultipleHosts()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRuntimeSettings settings;
    settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));

    RuntimeHostOptions opts;
    opts.useSingleInstanceGuard = false;
    opts.cleanupStagingOnStart = false;

    RuntimeHost a(settings, makeTasks(), KnownModels{}, opts);
    RuntimeHost b(settings, makeTasks(), KnownModels{}, opts);
    QVERIFY(a.soleInstance());
    QVERIFY(b.soleInstance());
    QVERIFY(!a.runtime().lockedOut());
    QVERIFY(!b.runtime().lockedOut());
}

void TestRuntimeHost::wiresSecretProviderRetranslateAndIdempotentShutdown()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRuntimeSettings settings;
    settings.runtimeRootDir_ = temp.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = temp.filePath(QStringLiteral("models"));

    int calls = 0;
    RuntimeHostOptions opts;
    opts.secretProvider = [&calls](SecretKind, const QString &) {
        ++calls;
        SecretValue v;
        v.status = SecretStatus::Refused;
        v.error = QStringLiteral("denied");
        return v;
    };

    RuntimeHost host(settings, makeTasks(), KnownModels{}, opts);
    host.connectionProbe().probe(QStringLiteral("http://127.0.0.1:1"));
    QTRY_VERIFY(!host.connectionProbe().running());
    QVERIFY(calls >= 1);
    QCOMPARE(host.connectionProbe().errorText(), QStringLiteral("denied"));

    host.retranslate();
    host.shutdown();
    host.shutdown();
}

void TestRuntimeHost::singleInstanceGuardReportsSpecificErrorKinds()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString lockPath = temp.filePath(QStringLiteral("instance.lock"));
    gladllm::SingleInstanceGuard first(lockPath);
    QString err;
    QVERIFY(first.tryAcquire(err));
    QVERIFY(first.holdsLock());
    QCOMPARE(first.lastError(), gladllm::SingleInstanceGuard::Error::None);

    gladllm::SingleInstanceGuard second(lockPath);
    QVERIFY(!second.tryAcquire(err));
    QCOMPARE(second.lastError(), gladllm::SingleInstanceGuard::Error::AlreadyRunning);
    QVERIFY(!err.isEmpty());
    QCOMPARE(second.lastErrorMessage(), err);

    gladllm::SingleInstanceGuard missingParent(temp.filePath(QStringLiteral("no-such-dir/sub/instance.lock")));
    QVERIFY(!missingParent.tryAcquire(err));
    QVERIFY(missingParent.lastError() == gladllm::SingleInstanceGuard::Error::Unknown || missingParent.lastError() == gladllm::SingleInstanceGuard::Error::PermissionDenied);
    QVERIFY(!err.isEmpty());
    QVERIFY(!err.contains(QStringLiteral("already running")));
}

QTEST_MAIN(TestRuntimeHost)
#include "test_runtime_host.moc"
