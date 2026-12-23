#include "gameplay/player_identity.hpp"
#include "utils/utf8.hpp"
#include <algorithm>

auto valid_player_profile(std::string_view profile) -> bool {
    if (profile.empty() || profile.size() > k_player_profile_bytes_maximum)
        return false;
    const auto decoded = to_u32string(profile);
    return to_utf8(decoded) == profile && std::ranges::none_of(decoded, [](char32_t c) { return c < 0x20 || (c >= 0x7f && c < 0xa0); });
}
