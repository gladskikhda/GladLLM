#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "FakeRuntimeSettings.h"
#include "gladllm/KnownModels.h"
#include "gladllm/LaunchProfileStore.h"
#include "gladllm/LlamaServerProcess.h"
#include "gladllm/ManagedServerPool.h"
#include "gladllm/ResolvedConnection.h"
#include "gladllm/RuntimeController.h"
#include "gladllm/TaskRegistry.h"

#ifndef GLADLLM_MOCK_SERVER
#define GLADLLM_MOCK_SERVER "mock_llama_server"
#endif

using gladllm::KnownModels;
using gladllm::LaunchParameter;
using gladllm::LaunchProfileStore;
using gladllm::LaunchValueKind;
using gladllm::ManagedServerPool;
using gladllm::ModelDescriptor;
using gladllm::ModelTaskBinding;
using gladllm::ResolvedConnection;
using gladllm::RuntimeController;
using gladllm::ServerLaunchConfig;
using gladllm::TaskRegistry;

namespace {

QString writeDummyFile(const QDir &dir, const QString &name)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write("GGUF");
    return path;
}

class PoolSettings : public FakeRuntimeSettings
{
public:
    int maxServers_ = 1;
    int maxConcurrentServers() const override { return maxServers_; }
};

ModelDescriptor modelWithParallel(const QString &id, int parallel)
{
    ModelDescriptor d;
    d.id = id;
    d.title = id;
    ModelTaskBinding b;
    b.alias = id;
    LaunchParameter p;
    p.name = QStringLiteral("parallel");
    p.kind = LaunchValueKind::Number;
    p.value = parallel;
    p.order = 1;
    b.launch.append(p);
    d.tasks.insert(id, b);
    return d;
}

ResolvedConnection waitForTask(RuntimeController &controller, const QString &task)
{
    bool done = false;
    ResolvedConnection out;
    controller.ensureConnectionReady(task, [&](const ResolvedConnection &c) {
        out = c;
        done = true;
    });
    if (!QTest::qWaitFor([&]() { return done; }, 15000))
        out.error = QStringLiteral("timeout waiting for %1").arg(task);
    return out;
}

}  // namespace

class TestManagedServerPool : public QObject
{
    Q_OBJECT

private slots:
    void parallelSlotCountAndRoundRobin();
    void runsTwoServersSimultaneouslyAndEvictsLru();
    void assignsRotatingSlotIdsWhenParallelGreaterThanOne();
};

void TestManagedServerPool::parallelSlotCountAndRoundRobin()
{
    ServerLaunchConfig cfg;
    QCOMPARE(ManagedServerPool::parallelSlotCount(cfg), 1);

    LaunchParameter p;
    p.name = QStringLiteral("parallel");
    p.kind = LaunchValueKind::Number;
    p.value = 3;
    cfg.parameters.append(p);
    QCOMPARE(ManagedServerPool::parallelSlotCount(cfg), 3);

    ManagedServerPool pool;
    ManagedServerPool::Slot *s = pool.ensurePrimarySlot();
    s->parallelSlots = 1;
    QCOMPARE(s->assignSlotId(), -1);
    s->parallelSlots = 3;
    QCOMPARE(s->assignSlotId(), 0);
    QCOMPARE(s->assignSlotId(), 1);
    QCOMPARE(s->assignSlotId(), 2);
    QCOMPARE(s->assignSlotId(), 0);
}

void TestManagedServerPool::runsTwoServersSimultaneouslyAndEvictsLru()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QDir dir(temp.path());

    PoolSettings settings;
    settings.maxServers_ = 2;
    settings.runtimeRootDir_ = dir.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = dir.filePath(QStringLiteral("models"));
    settings.serverPath_ = QString::fromUtf8(GLADLLM_MOCK_SERVER);
    settings.managedTasks_ = {QStringLiteral("t1"), QStringLiteral("t2"), QStringLiteral("t3")};
    settings.modelPathForTask_.insert(QStringLiteral("t1"), writeDummyFile(dir, QStringLiteral("m1.gguf")));
    settings.modelPathForTask_.insert(QStringLiteral("t2"), writeDummyFile(dir, QStringLiteral("m2.gguf")));
    settings.modelPathForTask_.insert(QStringLiteral("t3"), writeDummyFile(dir, QStringLiteral("m3.gguf")));

    TaskRegistry tasks;
    tasks.registerTask(QStringLiteral("t1"), QStringLiteral("T1"));
    tasks.registerTask(QStringLiteral("t2"), QStringLiteral("T2"));
    tasks.registerTask(QStringLiteral("t3"), QStringLiteral("T3"));
    tasks.setDefaultTask(QStringLiteral("t1"));

    KnownModels models;
    LaunchProfileStore profiles(settings, models);
    RuntimeController controller(settings, profiles, tasks, models);
    QCOMPARE(controller.maxConcurrentServers(), 2);

    const ResolvedConnection c1 = waitForTask(controller, QStringLiteral("t1"));
    QVERIFY2(c1.error.isEmpty(), qPrintable(c1.error));
    const ResolvedConnection c2 = waitForTask(controller, QStringLiteral("t2"));
    QVERIFY2(c2.error.isEmpty(), qPrintable(c2.error));
    QVERIFY(c1.baseUrl != c2.baseUrl);
    QCOMPARE(controller.servers().size(), 2);

    auto *s1 = controller.serverForTask(QStringLiteral("t1"));
    auto *s2 = controller.serverForTask(QStringLiteral("t2"));
    QVERIFY(s1 && s2 && s1 != s2);
    QCOMPARE(s1->startCount(), 1);
    QCOMPARE(s2->startCount(), 1);

    // Touch t1 so t2 becomes LRU, then request t1 again (no restart).
    const ResolvedConnection c1Again = waitForTask(controller, QStringLiteral("t1"));
    QVERIFY2(c1Again.error.isEmpty(), qPrintable(c1Again.error));
    QCOMPARE(c1Again.baseUrl, c1.baseUrl);
    QCOMPARE(s1->startCount(), 1);

    // 3rd distinct model evicts LRU slot (t2).
    const ResolvedConnection c3 = waitForTask(controller, QStringLiteral("t3"));
    QVERIFY2(c3.error.isEmpty(), qPrintable(c3.error));
    QCOMPARE(controller.servers().size(), 2);
    QCOMPARE(controller.serverForTask(QStringLiteral("t1")), s1);
    QVERIFY(controller.serverForTask(QStringLiteral("t2")) == nullptr);
    QVERIFY(controller.serverForTask(QStringLiteral("t3")) == s2);

    controller.shutdownSync();
    for (gladllm::LlamaServerProcess *proc : controller.servers())
        QVERIFY(!proc->isRunning());
}

void TestManagedServerPool::assignsRotatingSlotIdsWhenParallelGreaterThanOne()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QDir dir(temp.path());

    PoolSettings settings;
    settings.maxServers_ = 1;
    settings.runtimeRootDir_ = dir.filePath(QStringLiteral("runtime"));
    settings.runtimeModelsDir_ = dir.filePath(QStringLiteral("models"));
    settings.serverPath_ = QString::fromUtf8(GLADLLM_MOCK_SERVER);
    settings.managedTasks_ = {QStringLiteral("tp")};
    settings.modelIdForTask_.insert(QStringLiteral("tp"), QStringLiteral("tp"));
    settings.modelPathForTask_.insert(QStringLiteral("tp"), writeDummyFile(dir, QStringLiteral("mp.gguf")));

    TaskRegistry tasks;
    tasks.registerTask(QStringLiteral("tp"), QStringLiteral("TP"));
    tasks.setDefaultTask(QStringLiteral("tp"));

    KnownModels models;
    models.set({modelWithParallel(QStringLiteral("tp"), 3)});
    LaunchProfileStore profiles(settings, models);
    RuntimeController controller(settings, profiles, tasks, models);

    const ResolvedConnection r0 = waitForTask(controller, QStringLiteral("tp"));
    const ResolvedConnection r1 = waitForTask(controller, QStringLiteral("tp"));
    const ResolvedConnection r2 = waitForTask(controller, QStringLiteral("tp"));
    const ResolvedConnection r3 = waitForTask(controller, QStringLiteral("tp"));
    QVERIFY2(r0.error.isEmpty(), qPrintable(r0.error));
    QCOMPARE(r0.slotId, 0);
    QCOMPARE(r1.slotId, 1);
    QCOMPARE(r2.slotId, 2);
    QCOMPARE(r3.slotId, 0);
    QCOMPARE(r0.toConnectionConfig().slotId, 0);

    controller.shutdownSync();
}

QTEST_MAIN(TestManagedServerPool)
#include "test_managed_server_pool.moc"
