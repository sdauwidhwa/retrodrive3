#pragma once
#include <array>
#include <cstdint>

using owner_key = std::array<uint8_t, 16>;
// Only the in-process transport may select the portable single-player seat.
inline constexpr owner_key local_owner_key{1};
