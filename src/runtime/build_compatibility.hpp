#pragma once
#include "build_identity.hpp"
#include <string_view>

// The source-content hash is the only compatibility ID. Peers and saves are compatible only within
// one build, so nothing else (protocol revision, chunk size, generation version) is compared.
inline auto same_build(std::string_view build) noexcept -> bool { return build == build_identity::id; }
