#pragma once
#include "webassembly/webassembly_runtime.hpp"

// The SDK's retrodrive_sin and its siblings, backed by deterministic_math.
auto webassembly_math_functions() -> std::vector<webassembly_host_function>;
