#include <QCoreApplication>
#include <QtTest>
#include <QUuid>

#include "gladllm/HostInfo.h"
#include "gladllm/SecretStore.h"

using gladllm::SecretKind;
using gladllm::SecretProvider;
using gladllm::SecretStatus;
using gladllm::SecretStore;
using gladllm::SecretValue;

class TestSecretStore : public QObject
{
    Q_OBJECT

private slots:
    void defaultsAndOverridesIdentity();
    void emptyIdFailsCleanly();
    void defaultProviderHandlesEmptyStore();
    void roundTripWhenBackendWritable();
};

void TestSecretStore::defaultsAndOverridesIdentity()
{
    SecretStore::setServiceName(QString());
    SecretStore::setCredentialPrefix(QString());
    gladllm::setApplicationName(QStringLiteral("SampleApp"));
    QCOMPARE(SecretStore::serviceName(), QStringLiteral("org.sampleapp.app"));
    QCOMPARE(SecretStore::credentialPrefix(), QStringLiteral("SampleApp"));

    SecretStore::setServiceName(QStringLiteral("com.example.custom"));
    SecretStore::setCredentialPrefix(QStringLiteral("CustomPrefix"));
    QCOMPARE(SecretStore::serviceName(), QStringLiteral("com.example.custom"));
    QCOMPARE(SecretStore::credentialPrefix(), QStringLiteral("CustomPrefix"));

    SecretStore::setServiceName(QString());
    SecretStore::setCredentialPrefix(QString());
    gladllm::setApplicationName(QString());
}

void TestSecretStore::emptyIdFailsCleanly()
{
    SecretStore::forgetAllCached();
    QString value;
    QString error;
    QVERIFY(!SecretStore::read(QString(), &value, &error));
    QCOMPARE(SecretStore::lastStatus(), SecretStatus::Failed);
    QVERIFY(!error.isEmpty());
    QVERIFY(!SecretStore::write(QString(), QStringLiteral("x")));
    QCOMPARE(SecretStore::lastStatus(), SecretStatus::Failed);
}

void TestSecretStore::defaultProviderHandlesEmptyStore()
{
    SecretStore::forgetAllCached();
    const QString ns = QStringLiteral("test-missing-%1/").arg(QUuid::createUuid().toString(QUuid::Id128));
    SecretStore::setServiceName(QStringLiteral("org.gladllm.test"));
    const SecretProvider provider = SecretStore::makeDefaultProvider(ns, [](const QString &task) { return task == QLatin1String("blockRecognition") ? QStringLiteral("check") : task; });
    const SecretValue hub = provider(SecretKind::ModelHubToken, QString());
    QVERIFY(hub.value.isEmpty());
    QVERIFY(hub.status == SecretStatus::NotFound || hub.status == SecretStatus::Unavailable);
    const SecretValue key = provider(SecretKind::EndpointKey, QStringLiteral("blockRecognition"));
    QVERIFY(key.value.isEmpty());
    QVERIFY(key.status == SecretStatus::NotFound || key.status == SecretStatus::Unavailable);
    SecretStore::setServiceName(QString());
}

void TestSecretStore::roundTripWhenBackendWritable()
{
    if (!SecretStore::isAvailable())
        QSKIP("No OS secret store on this machine");

    SecretStore::setServiceName(QStringLiteral("org.gladllm.test"));
    SecretStore::forgetAllCached();
    const QString id = QStringLiteral("org.gladllm.test/") + QUuid::createUuid().toString(QUuid::Id128);
    if (!SecretStore::write(id, QStringLiteral("s3cret")))
        QSKIP(qPrintable(QStringLiteral("OS secret store not writable here: %1").arg(SecretStore::lastError())));

    QVERIFY(SecretStore::exists(id));
    const SecretStore::ReadResult res = SecretStore::read(id);
    QCOMPARE(res.status, SecretStatus::Ok);
    QCOMPARE(res.value, QStringLiteral("s3cret"));

    SecretStore::forgetAllCached();
    QString readBack;
    QVERIFY(SecretStore::read(id, &readBack));
    QCOMPARE(readBack, QStringLiteral("s3cret"));

    QVERIFY(SecretStore::remove(id));
    QVERIFY(!SecretStore::exists(id));
    SecretStore::setServiceName(QString());
}

QTEST_GUILESS_MAIN(TestSecretStore)
#include "test_secret_store.moc"
