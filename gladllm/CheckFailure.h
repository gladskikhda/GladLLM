#pragma once

#include "gladllm/RuntimeError.h"

namespace gladllm {

using CheckFailure = RuntimeError;

inline const char *checkFailureKey(CheckFailure failure)
{
    return runtimeErrorKey(failure);
}

}  // namespace gladllm
