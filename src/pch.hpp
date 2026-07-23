#pragma once

// Precompiled header: stable, broadly-used third-party/system headers only. Injected as an
// implicit first include for every translation unit in the `client` target (see
// target_precompile_headers in CMakeLists.txt) — no source file needs to include this directly.
//
// Deliberately excluded, and why:
//  - <stb_image.h>, <stb_image_write.h>, <cgltf.h>: each is a single-header library where exactly
//    one .cpp defines an IMPLEMENTATION macro immediately before including it. If pulled in here
//    first (without that macro), the header's own include guard would make that later
//    #define ..._IMPLEMENTATION + #include a no-op, silently dropping the implementation and
//    failing at link time. They're only used by one file each anyway, so nothing is lost.
//  - <dxc/dxcapi.h>: only used by shader_manager.cpp; no cross-TU benefit from precompiling it.
//  - Any project-owned header (render_common.hpp, pipeline_primary.hpp, ...): these change during
//    active development, and a PCH containing frequently-edited headers gets invalidated (and
//    rebuilt in full) on every such edit, which can cost more than it saves.

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <vulkan/vulkan.h>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
