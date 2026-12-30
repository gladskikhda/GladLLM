#pragma once

#include <QString>

#include "gladllm/ConnectionConfig.h"
#include "gladllm/RuntimeError.h"

namespace gladllm {

struct ResolvedConnection {
    QString baseUrl;  // http://127.0.0.1:<port> or the external URL
    QString apiKey;   // from the secret provider (External) or the server's auth token (Managed)
    QString modelId;  // alias (Managed) or model name (External, per task)
    int connectionTimeoutMs = 0;
    int responseTimeoutMs = 0;
    int contextSize = 0;  // the server's context window; 0 = unknown
    int slotId = -1;      // parallel llama.cpp slot id; -1 = unassigned

    QString error;
    RuntimeError failure = RuntimeError::None;  // what the error means, for the UI

    ConnectionConfig toConnectionConfig() const
    {
        ConnectionConfig config;
        config.apiKey = apiKey;
        config.baseUrl = baseUrl;
        config.modelId = modelId;
        if (connectionTimeoutMs > 0)
            config.connectionTimeoutMs = connectionTimeoutMs;
        if (responseTimeoutMs > 0)
            config.responseTimeoutMs = responseTimeoutMs;
        config.slotId = slotId;
        return config;
    }
};

}  // namespace gladllm
