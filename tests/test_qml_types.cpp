#include <QQmlComponent>
#include <QQmlEngine>
#include <QtTest>

#include "gladllm/ModelInstaller.h"
#include "gladllm/RuntimeController.h"
#include "gladllm/RuntimeInstaller.h"

class TestQmlTypes : public QObject
{
    Q_OBJECT

private slots:
    void importsForeignTypesAndEnums()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQml 2.15
            import GladLLM.Qml 1.0

            QtObject {
                property int readyState: RuntimeController.Ready
                property int downloadingState: ModelInstaller.Downloading
                property int idleInstallerState: RuntimeInstaller.Idle
            }
        )",
                          QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> obj(component.create());
        QVERIFY(obj != nullptr);
        QCOMPARE(obj->property("readyState").toInt(), int(gladllm::RuntimeController::RuntimeState::Ready));
        QCOMPARE(obj->property("downloadingState").toInt(), int(gladllm::ModelInstaller::State::Downloading));
        QCOMPARE(obj->property("idleInstallerState").toInt(), int(gladllm::RuntimeInstaller::State::Idle));
    }
};

QTEST_GUILESS_MAIN(TestQmlTypes)
#include "test_qml_types.moc"
