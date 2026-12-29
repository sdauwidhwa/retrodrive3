#pragma once
#include "utils/utf8.hpp"
#include <algorithm>
#include <string_view>

// Chat lines, from players and from scripts (docs/main.md#chat).
inline constexpr size_t k_chat_text_bytes_maximum = 512;
// Valid UTF-8 of 1 to k_chat_text_bytes_maximum bytes, without control characters.
inline auto             valid_chat_text(std::string_view text) -> bool {
    if (text.empty() || text.size() > k_chat_text_bytes_maximum)
        return false;
    const auto decoded = to_u32string(text);
    return to_utf8(decoded) == text && std::ranges::none_of(decoded, [](char32_t c) { return c < 0x20 || (c >= 0x7f && c < 0xa0); });
}
