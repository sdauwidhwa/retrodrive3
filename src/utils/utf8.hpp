#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// UTF-8 to code points; malformed sequences become U+FFFD.
inline auto to_u32string(std::string_view utf8) -> std::u32string {
    std::u32string decoded;
    decoded.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const auto lead      = static_cast<unsigned char>(utf8[i++]);
        char32_t   codepoint = lead;
        int        remaining = 0;
        char32_t   minimum   = 0;
        if (lead >= 0xc2 && lead <= 0xdf) {
            codepoint = lead & 0x1f;
            remaining = 1;
            minimum   = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            codepoint = lead & 0x0f;
            remaining = 2;
            minimum   = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            codepoint = lead & 7;
            remaining = 3;
            minimum   = 0x10000;
        } else if (lead >= 0x80)
            codepoint = char32_t{0xfffd};
        bool valid = true;
        for (int continuation = 0; continuation < remaining; ++continuation) {
            if (i >= utf8.size() || (static_cast<unsigned char>(utf8[i]) & 0xc0) != 0x80) {
                valid = false;
                break;
            }
            codepoint = (codepoint << 6) | (static_cast<unsigned char>(utf8[i++]) & 0x3f);
        }
        if (!valid || codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
            codepoint = char32_t{0xfffd};
        decoded.push_back(codepoint);
    }
    return decoded;
}

// Code points to UTF-8; surrogates and values past U+10FFFF become U+FFFD.
inline auto to_utf8(std::u32string_view text) -> std::string {
    std::string encoded;
    encoded.reserve(text.size());
    for (char32_t codepoint : text) {
        if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
            codepoint = 0xfffd;
        if (codepoint < 0x80)
            encoded += static_cast<char>(codepoint);
        else if (codepoint < 0x800) {
            encoded += static_cast<char>(0xc0 | codepoint >> 6);
            encoded += static_cast<char>(0x80 | (codepoint & 0x3f));
        } else if (codepoint < 0x10000) {
            encoded += static_cast<char>(0xe0 | codepoint >> 12);
            encoded += static_cast<char>(0x80 | (codepoint >> 6 & 0x3f));
            encoded += static_cast<char>(0x80 | (codepoint & 0x3f));
        } else {
            encoded += static_cast<char>(0xf0 | codepoint >> 18);
            encoded += static_cast<char>(0x80 | (codepoint >> 12 & 0x3f));
            encoded += static_cast<char>(0x80 | (codepoint >> 6 & 0x3f));
            encoded += static_cast<char>(0x80 | (codepoint & 0x3f));
        }
    }
    return encoded;
}

// A path as UTF-8 whatever the system code page, which std::filesystem::path::string() uses.
// UTF-16 to code points; lone surrogates become U+FFFD.
template <typename TUnit>
    requires(sizeof(TUnit) == 2)
inline auto from_utf16(std::basic_string_view<TUnit> units) -> std::u32string {
    std::u32string decoded;
    decoded.reserve(units.size());
    for (std::size_t i = 0; i < units.size(); ++i) {
        char32_t unit = static_cast<std::uint16_t>(units[i]);
        if (unit >= 0xd800 && unit < 0xdc00 && i + 1 < units.size() && static_cast<std::uint16_t>(units[i + 1]) >= 0xdc00 && static_cast<std::uint16_t>(units[i + 1]) < 0xe000)
            unit = 0x10000 + ((unit - 0xd800) << 10) + (static_cast<std::uint16_t>(units[++i]) - 0xdc00);
        else if (unit >= 0xd800 && unit < 0xe000)
            unit = 0xfffd;
        decoded.push_back(unit);
    }
    return decoded;
}

// Never throws, unlike path::string() and path::u8string() on Windows.
inline auto path_utf8(const std::filesystem::path& path) -> std::string {
#ifdef _WIN32
    return to_utf8(from_utf16(std::wstring_view{path.native()}));
#else
    return path.native();
#endif
}
