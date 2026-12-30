#pragma once

#include <QString>

#include "gladllm/RuntimeError.h"

namespace gladllm {

class LlamaServerProcess;

namespace ServerDiagnostics {

bool isLoopbackHost(QString host);
RuntimeError classifyServerError(const QString &line);
QString translateServerError(const QString &line);
QString describeServerFailure(const LlamaServerProcess *server);

}  // namespace ServerDiagnostics

}  // namespace gladllm
