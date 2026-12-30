#pragma once

namespace gladllm {

enum class RuntimeError : int {
    None = 0,
    Unknown,
    RuntimeMissing,
    ModelMissing,
    DownloadFailed,
    PortBusy,
    NotEnoughMemory,
    BackendUnavailable,
    ModelRejected,
    InstanceRunning,
    AutostartOff,
    ServerStartFailed,
    NoAnswer,
    RequestRejected,
    SecretUnavailable,
    Canceled,
    InvalidConfiguration,
};

inline const char *runtimeErrorKey(RuntimeError error)
{
    switch (error) {
    case RuntimeError::None:
        return "none";
    case RuntimeError::RuntimeMissing:
        return "runtimeMissing";
    case RuntimeError::ModelMissing:
        return "modelMissing";
    case RuntimeError::DownloadFailed:
        return "downloadFailed";
    case RuntimeError::PortBusy:
        return "portBusy";
    case RuntimeError::NotEnoughMemory:
        return "notEnoughMemory";
    case RuntimeError::BackendUnavailable:
        return "backendUnavailable";
    case RuntimeError::ModelRejected:
        return "modelRejected";
    case RuntimeError::InstanceRunning:
        return "instanceRunning";
    case RuntimeError::AutostartOff:
        return "autostartOff";
    case RuntimeError::ServerStartFailed:
        return "serverStartFailed";
    case RuntimeError::NoAnswer:
        return "noAnswer";
    case RuntimeError::RequestRejected:
        return "requestRejected";
    case RuntimeError::SecretUnavailable:
        return "secretUnavailable";
    case RuntimeError::Canceled:
        return "canceled";
    case RuntimeError::InvalidConfiguration:
        return "invalidConfiguration";
    case RuntimeError::Unknown:
        break;
    }
    return "unknown";
}

}  // namespace gladllm
