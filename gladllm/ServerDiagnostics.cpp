#include "gladllm/ServerDiagnostics.h"

#include <QCoreApplication>

#include "gladllm/LlamaServerProcess.h"

namespace gladllm::ServerDiagnostics {

bool isLoopbackHost(QString host)
{
    host = host.trimmed();
    if (host.startsWith(QLatin1Char('['))) {
        const int close = host.indexOf(QLatin1Char(']'));
        if (close > 0)
            host = host.mid(1, close - 1);
    } else if (host.count(QLatin1Char(':')) == 1) {
        host.truncate(host.indexOf(QLatin1Char(':')));
    }
    return host.compare(QLatin1String("127.0.0.1"), Qt::CaseInsensitive) == 0 || host.compare(QLatin1String("::1"), Qt::CaseInsensitive) == 0 ||
           host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0;
}

RuntimeError classifyServerError(const QString &line)
{
    if (line.contains(QStringLiteral("address already in use")) || line.contains(QStringLiteral("failed to bind")) || line.contains(QStringLiteral("cannot bind")))
        return RuntimeError::PortBusy;
    if (line.contains(QStringLiteral("cudaMalloc failed")) || line.contains(QStringLiteral("buffer_type_alloc_buffer")))
        return RuntimeError::NotEnoughMemory;
    if (line.contains(QStringLiteral("cudart64")) || line.contains(QStringLiteral("libvulkan.so.1")))
        return RuntimeError::BackendUnavailable;
    if (line.contains(QStringLiteral("failed to load model")) || line.contains(QStringLiteral("no such file")))
        return RuntimeError::ModelMissing;
    if (line.contains(QStringLiteral("unknown model architecture")))
        return RuntimeError::ModelRejected;
    return RuntimeError::ServerStartFailed;
}

QString translateServerError(const QString &line)
{
    if (line.isEmpty())
        return QString();
    if (line.contains(QStringLiteral("address already in use")) || line.contains(QStringLiteral("failed to bind")) || line.contains(QStringLiteral("cannot bind")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "Port is busy. Change the port or enable auto-pick");
    if (line.contains(QStringLiteral("unknown argument")) || line.contains(QStringLiteral("invalid argument")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "The server rejected an argument that is not supported by your build");
    if (line.contains(QStringLiteral("failed to load model")) || line.contains(QStringLiteral("no such file")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "Model file not found. Re-check the model path in Settings");
    if (line.contains(QStringLiteral("cudaMalloc failed")) || line.contains(QStringLiteral("buffer_type_alloc_buffer")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "Not enough VRAM. Lower --n-gpu-layers or --ctx-size");
    if (line.contains(QStringLiteral("cudart64")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "CUDA runtime not installed. Install the CUDA archive or pick CPU/Vulkan");
    if (line.contains(QStringLiteral("libvulkan.so.1")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "Vulkan is unavailable; pick a different backend");
    if (line.contains(QStringLiteral("unknown model architecture")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "This GGUF format is not supported by your llama.cpp build");
    if (line.contains(QStringLiteral("did not answer /health")))
        return QCoreApplication::translate("gladllm::ServerDiagnostics", "Server did not respond in time; see the log below");
    return line;
}

QString describeServerFailure(const LlamaServerProcess *server)
{
    QString msg = server ? translateServerError(server->lastError()) : QString();
    const QString tail = server ? server->ringBuffer(20).join(QStringLiteral("\n")) : QString();
    if (!tail.isEmpty()) {
        if (msg.isEmpty())
            msg = QCoreApplication::translate("gladllm::ServerDiagnostics", "Server failed");
        msg += QStringLiteral("\n\n") + tail;
    }
    return msg;
}

}  // namespace gladllm::ServerDiagnostics
