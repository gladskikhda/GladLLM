#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

#include "gladllm/RequestParametersModel.h"
#include "gladllm/RequestProfile.h"

using gladllm::kReasoningBudgetParameter;
using gladllm::RequestParameter;
using gladllm::RequestParametersModel;
using gladllm::RequestProfile;
using gladllm::RequestValueKind;
using gladllm::setReasoningBudget;

class TestRequestProfile : public QObject
{
    Q_OBJECT

private slots:
    void jsonRoundTrip();
    void valueConversions();
    void mergePreservesDefaultsAndUserValues();
    void reasoningBudgetLifecycle();
    void parametersModelRolesAndUpdates();
};

void TestRequestProfile::jsonRoundTrip()
{
    QJsonObject temp{{QStringLiteral("order"), 1}, {QStringLiteral("name"), QStringLiteral("temperature")}, {QStringLiteral("value"), 0.25}};
    QJsonObject think{
        {QStringLiteral("order"), 2},
        {QStringLiteral("name"), QStringLiteral("mode")},
        {QStringLiteral("value"), QStringLiteral("fast")},
        {QStringLiteral("choices"),
         QJsonArray{
             QJsonObject{{QStringLiteral("label"), QStringLiteral("Fast")}, {QStringLiteral("value"), QStringLiteral("fast")}},
             QJsonObject{{QStringLiteral("label"), QStringLiteral("Deep")}, {QStringLiteral("value"), QStringLiteral("deep")}},
         }},
    };
    QJsonObject root{{QStringLiteral("id"), QStringLiteral("demo")}, {QStringLiteral("parameters"), QJsonArray{think, temp}}};

    QString err;
    const RequestProfile parsed = RequestProfile::fromJson(root, err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(parsed.id, QStringLiteral("demo"));
    QCOMPARE(parsed.parameters.size(), 2);
    QCOMPARE(parsed.parameters.at(0).name, QStringLiteral("temperature"));
    QCOMPARE(parsed.parameters.at(1).choices.size(), 2);

    const RequestProfile reparsed = RequestProfile::fromJson(parsed.toJson(), err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(reparsed, parsed);
}

void TestRequestProfile::valueConversions()
{
    QVariant out;
    QVERIFY(RequestProfile::textToValue(QStringLiteral("0.75"), RequestValueKind::Number, out));
    QCOMPARE(out.toDouble(), 0.75);
    QVERIFY(!RequestProfile::textToValue(QStringLiteral("nan"), RequestValueKind::Number, out));
    QVERIFY(RequestProfile::textToValue(QStringLiteral("TRUE"), RequestValueKind::Boolean, out));
    QCOMPARE(out.toBool(), true);
    QVERIFY(RequestProfile::textToValue(QStringLiteral("a, b, , c"), RequestValueKind::StringList, out));
    QCOMPARE(out.toStringList(), QStringList({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}));
    QCOMPARE(RequestProfile::valueToText(out), QStringLiteral("a, b, c"));
}

void TestRequestProfile::mergePreservesDefaultsAndUserValues()
{
    QString err;
    const RequestProfile defaults = RequestProfile::fromJson(
        QJsonObject{
            {QStringLiteral("parameters"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("order"), 1}, {QStringLiteral("name"), QStringLiteral("temperature")}, {QStringLiteral("value"), 0.2}, {QStringLiteral("description"), QStringLiteral("d")}}}}},
        err);
    const RequestProfile user =
        RequestProfile::fromJson(QJsonObject{{QStringLiteral("parameters"),
                                              QJsonArray{
                                                  QJsonObject{{QStringLiteral("order"), 9}, {QStringLiteral("name"), QStringLiteral("temperature")}, {QStringLiteral("value"), 0.8}},
                                                  QJsonObject{{QStringLiteral("order"), 2}, {QStringLiteral("name"), QStringLiteral("extra")}, {QStringLiteral("value"), true}},
                                              }}},
                                 err);
    QVERIFY2(err.isEmpty(), qPrintable(err));

    const RequestProfile merged = RequestProfile::merge(defaults, user);
    QCOMPARE(merged.parameters.size(), 2);
    QCOMPARE(merged.parameters.at(0).name, QStringLiteral("temperature"));
    QCOMPARE(merged.parameters.at(0).order, 1);
    QCOMPARE(merged.parameters.at(0).value.toDouble(), 0.8);
    QCOMPARE(merged.parameters.at(0).description, QStringLiteral("d"));
    QCOMPARE(merged.parameters.at(1).name, QStringLiteral("extra"));
}

void TestRequestProfile::reasoningBudgetLifecycle()
{
    QList<RequestParameter> params;
    setReasoningBudget(params, 512, true);
    QCOMPARE(params.size(), 1);
    QCOMPARE(params.first().name, QString::fromLatin1(kReasoningBudgetParameter));
    QCOMPARE(params.first().value.toDouble(), 512.0);

    setReasoningBudget(params, 0, true);
    QCOMPARE(params.size(), 1);
    QCOMPARE(params.first().value.toDouble(), 0.0);

    setReasoningBudget(params, 256, false);
    QVERIFY(params.isEmpty());
}

void TestRequestProfile::parametersModelRolesAndUpdates()
{
    QString err;
    const RequestProfile profile = RequestProfile::fromJson(QJsonObject{{QStringLiteral("parameters"),
                                                                         QJsonArray{QJsonObject{
                                                                             {QStringLiteral("order"), 1},
                                                                             {QStringLiteral("name"), QStringLiteral("mode")},
                                                                             {QStringLiteral("value"), QStringLiteral("fast")},
                                                                             {QStringLiteral("choices"),
                                                                              QJsonArray{
                                                                                  QJsonObject{{QStringLiteral("label"), QStringLiteral("Fast")}, {QStringLiteral("value"), QStringLiteral("fast")}},
                                                                                  QJsonObject{{QStringLiteral("label"), QStringLiteral("Deep")}, {QStringLiteral("value"), QStringLiteral("deep")}},
                                                                              }},
                                                                         }}}},
                                                            err);
    QVERIFY2(err.isEmpty(), qPrintable(err));

    RequestParametersModel model;
    model.resetFrom(profile.parameters);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), RequestParametersModel::ChoiceIndexRole).toInt(), 0);
    QVERIFY(!model.data(model.index(0, 1), RequestParametersModel::NameRole).isValid());
    QCOMPARE(model.roleNames().value(RequestParametersModel::NameRole), QByteArray("name"));

    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    QVERIFY(model.setValue(0, QStringLiteral("deep")));
    QCOMPARE(model.data(model.index(0, 0), RequestParametersModel::ChoiceIndexRole).toInt(), 1);
    QCOMPARE(changed.size(), 1);
}

QTEST_GUILESS_MAIN(TestRequestProfile)
#include "test_request_profile.moc"
