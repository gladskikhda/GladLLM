#pragma once

#include <QString>

#include "gladllm/ModelDescriptor.h"

class QJsonObject;

namespace gladllm {

ModelModule parseModelModule(const QJsonObject &object, QString *error = nullptr);
ModelFiles parseModelFiles(const QJsonObject &root, const QString &profileId, QString *error = nullptr);
ModelMemoryCard parseModelMemoryCard(const QJsonObject &root);
ModelDescriptor parseModelDescriptor(const QJsonObject &root, QString *error = nullptr);

}  // namespace gladllm
