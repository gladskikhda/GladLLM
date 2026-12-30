#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

#include "gladllm/ModelDescriptorJson.h"
#include "gladllm/RuntimeSettings.h"

using gladllm::ModelDescriptor;
using gladllm::ModelFiles;
using gladllm::ModelMemoryCard;
using gladllm::parseModelDescriptor;
using gladllm::parseModelFiles;
using gladllm::parseModelMemoryCard;
using gladllm::RuntimeSettings;

class MinimalSettings : public RuntimeSettings
{
    Q_OBJECT

public:
    QString runtimeRootDir() const override { return {}; }
    QString runtimeModelsDir() const override { return {}; }
    QString serverPath() const override { return {}; }
    void setServerPath(const QString &) override {}
    QString runtimeBackend() const override { return {}; }
    void setRuntimeBackend(const QString &) override {}
    QString installedBuild() const override { return {}; }
    void setInstalledBuild(const QString &) override {}
    QString launchProfileId() const override { return {}; }
    void setLaunchProfileId(const QString &) override {}
    QStringList managedTasks() const override { return {}; }
    bool isManagedTask(const QString &) const override { return false; }
    QString modelIdForTask(const QString &) const override { return {}; }
    QString modelNameForTask(const QString &) const override { return {}; }
    QString baseUrlForTask(const QString &) const override { return {}; }
    QString modelPathForTask(const QString &) const override { return {}; }
    void setModelPathForTask(const QString &, const QString &) override {}
    QString selectedQuant(const QString &) const override { return {}; }
    void setSelectedQuant(const QString &, const QString &) override {}
    void activateRepository(const QString &, const QString &) override {}
    void save() override {}
};

class TestModelDescriptorJson : public QObject
{
    Q_OBJECT

private slots:
    void minimalRuntimeSettingsProvidesDefaults();
    void parsesFullDescriptorWithAppFields();
    void rejectsInvalidFilesAndEmptyId();
};

void TestModelDescriptorJson::minimalRuntimeSettingsProvidesDefaults()
{
    MinimalSettings settings;
    QCOMPARE(settings.runtimeChannel(), QStringLiteral("stable"));
    QCOMPARE(settings.launchHost(), QStringLiteral("127.0.0.1"));
    QCOMPARE(settings.launchPort(), 0);
    QCOMPARE(settings.startupTimeoutMs(), 180000);
    QVERIFY(!settings.autoStart());
    QVERIFY(settings.startOnDemand());
    QVERIFY(settings.stopOnExit());
    QVERIFY(settings.autoRestart());
    QVERIFY(!settings.allowNonLoopback());
    QCOMPARE(settings.connectionTimeoutMs(), 5000);
    QCOMPARE(settings.responseTimeoutMs(), 600000);
    QVERIFY(settings.projectorPathForTask(QStringLiteral("t")).isEmpty());
    QVERIFY(settings.draftPathForTask(QStringLiteral("t")).isEmpty());
}

void TestModelDescriptorJson::parsesFullDescriptorWithAppFields()
{
    QJsonObject root{
        {QStringLiteral("id"), QStringLiteral("demo-7b")},
        {QStringLiteral("title"), QStringLiteral("Demo 7B")},
        {QStringLiteral("minBuild"), QStringLiteral("b5000")},
        {QStringLiteral("files"),
         QJsonObject{
             {QStringLiteral("repo"), QStringLiteral("org/demo-gguf")},
             {QStringLiteral("revision"), QStringLiteral("abc123")},
             {QStringLiteral("quants"),
              QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("q4")},
                                     {QStringLiteral("file"), QStringLiteral("demo-Q4_K_M.gguf")},
                                     {QStringLiteral("sha256"), QStringLiteral("DEAD")},
                                     {QStringLiteral("sizeBytes"), 1024}}}},
             {QStringLiteral("mmproj"), QJsonObject{{QStringLiteral("id"), QStringLiteral("mm")}, {QStringLiteral("file"), QStringLiteral("mmproj.gguf")}, {QStringLiteral("sizeBytes"), 128}}},
         }},
        {QStringLiteral("memory"), QJsonObject{{QStringLiteral("nLayer"), 32}, {QStringLiteral("nKvHead"), 8}, {QStringLiteral("headDim"), 128}, {QStringLiteral("nEmbd"), 4096}}},
        {QStringLiteral("roles"),
         QJsonObject{
             {QStringLiteral("translate"),
              QJsonObject{
                  {QStringLiteral("alias"), QStringLiteral("demo-local")},
                  {QStringLiteral("default"), true},
                  {QStringLiteral("defaultRank"), 2},
                  {QStringLiteral("fullVisionBudget"), false},
                  {QStringLiteral("visionTokens"), 1024},
                  {QStringLiteral("wireProtocol"), QStringLiteral("chat")},
                  {QStringLiteral("launch"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("ctx-size")}, {QStringLiteral("value"), 8192}}}},
              }},
         }},
    };

    QString err;
    const ModelDescriptor d = parseModelDescriptor(root, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(d.id, QStringLiteral("demo-7b"));
    QCOMPARE(d.files.repo, QStringLiteral("org/demo-gguf"));
    QCOMPARE(d.files.quants.size(), 1);
    QCOMPARE(d.files.quants.first().sha256, QStringLiteral("dead"));
    QCOMPARE(d.files.projector.file, QStringLiteral("mmproj.gguf"));
    QVERIFY(d.memory.valid);
    QCOMPARE(d.tasks.value(QStringLiteral("translate")).alias, QStringLiteral("demo-local"));
    QCOMPARE(d.tasks.value(QStringLiteral("translate")).defaultRank, 2);
    QCOMPARE(d.tasks.value(QStringLiteral("translate")).visionTokens, 1024);
    QCOMPARE(d.tasks.value(QStringLiteral("translate")).launch.size(), 1);
    QCOMPARE(d.tasks.value(QStringLiteral("translate")).appFields.value(QStringLiteral("wireProtocol")).toString(), QStringLiteral("chat"));

    QJsonObject legacyRoot = root;
    QJsonObject legacyRoles;
    legacyRoles.insert(QStringLiteral("layout"), QJsonObject{{QStringLiteral("wholePage"), true}});
    legacyRoot.insert(QStringLiteral("roles"), legacyRoles);
    const ModelDescriptor legacy = parseModelDescriptor(legacyRoot, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(legacy.tasks.value(QStringLiteral("layout")).fullVisionBudget);
}

void TestModelDescriptorJson::rejectsInvalidFilesAndEmptyId()
{
    QString err;
    parseModelDescriptor(QJsonObject{}, &err);
    QVERIFY(!err.isEmpty());

    err.clear();
    parseModelFiles(QJsonObject{{QStringLiteral("files"), QJsonObject{{QStringLiteral("repo"), QStringLiteral("org/r")}}}}, QStringLiteral("x"), &err);
    QVERIFY(!err.isEmpty());

    const ModelMemoryCard invalidMem = parseModelMemoryCard(QJsonObject{{QStringLiteral("memory"), QJsonObject{{QStringLiteral("nEmbd"), 1024}}}});
    QVERIFY(!invalidMem.valid);
}

QTEST_GUILESS_MAIN(TestModelDescriptorJson)
#include "test_model_descriptor_json.moc"
