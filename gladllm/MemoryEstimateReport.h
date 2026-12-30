#pragma once

#include <QString>
#include <QVariantMap>

#include "gladllm/ModelMemoryEstimator.h"

namespace gladllm {

QVariantMap buildMemoryEstimateReport(const ModelMemoryShape &shape, const ModelMemoryBudget &budget, bool valid, const QString &error, bool cpuOffload, double memoryBudgetFactor = 0.9);

}  // namespace gladllm
