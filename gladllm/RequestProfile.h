#pragma once

#include <QList>
#include <QString>
#include <QVariant>

class QJsonArray;
class QJsonObject;

namespace gladllm {

inline constexpr const char *kReasoningBudgetParameter = "reasoning_budget_tokens";

enum class RequestValueKind {
    Number,
    Boolean,
    String,
    StringList,
};

struct RequestParameterChoice {
    QString label;
    QVariant value;

    bool operator==(const RequestParameterChoice &other) const { return label == other.label && value.typeId() == other.value.typeId() && value == other.value; }
};

struct RequestParameter {
    QString name;
    RequestValueKind kind = RequestValueKind::Number;
    QVariant value;
    int order = 0;
    QString description;
    QList<RequestParameterChoice> choices;

    bool operator==(const RequestParameter &other) const;
};

struct RequestProfile {
    QString id;
    QList<RequestParameter> parameters;

    static RequestProfile fromJson(const QJsonObject &root, QString &error);
    static QList<RequestProfile> profilesFromJson(const QJsonObject &root, QString &error);
    static QList<RequestParameter> parseParameters(const QJsonArray &array, QString &error, const QString &what);
    QJsonObject toJson() const;

    static RequestProfile merge(const RequestProfile &defaults, const RequestProfile &user);

    bool operator==(const RequestProfile &other) const;
    bool operator!=(const RequestProfile &other) const { return !(*this == other); }

    void sortByOrder();

    static bool valueFromJson(const QJsonValue &value, RequestValueKind &kind, QVariant &out);
    static QJsonValue valueToJson(const QVariant &value);
    static QString valueToText(const QVariant &value);
    static bool textToValue(const QString &text, RequestValueKind kind, QVariant &out);
};

void setReasoningBudget(QList<RequestParameter> &parameters, int budgetTokens, bool reasoningSupported);

}  // namespace gladllm
