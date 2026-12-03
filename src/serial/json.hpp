#pragma once
#include "serial/serial.hpp"
#include <charconv>
#include <cmath>
#include <limits>

// JSON. Objects are keyed by member name; unknown keys are skipped, missing members keep their
// defaults, and empty optionals are omitted. Enums are integers, variants are [index, value],
// and non-finite floats are written as null and read back as NaN.
namespace serial {
struct json_reader {
    std::string_view text;
    size_t           offset{};
    unsigned         depth{};

    [[noreturn]] auto fail(std::string_view what) const -> void {
        throw error("invalid JSON at offset " + std::to_string(offset) + ": " + std::string(what));
    }
    auto skip_space() -> void {
        while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t' || text[offset] == '\n' || text[offset] == '\r'))
            ++offset;
    }
    auto peek() -> char {
        skip_space();
        return offset < text.size() ? text[offset] : '\0';
    }
    auto consume(char c) -> bool {
        if (peek() != c)
            return false;
        ++offset;
        return true;
    }
    auto expect(char c) -> void {
        if (!consume(c))
            fail(std::string("expected '") + c + "'");
    }
    auto literal(std::string_view word) -> bool {
        skip_space();
        if (!text.substr(offset).starts_with(word))
            return false;
        offset += word.size();
        return true;
    }
    auto enter() -> void {
        if (++depth > 256)
            fail("nesting too deep");
    }
    auto number() -> std::string_view {
        skip_space();
        const auto start = offset;
        while (offset < text.size() && std::string_view{"+-0123456789.eE"}.contains(text[offset]))
            ++offset;
        if (start == offset)
            fail("expected a number");
        return text.substr(start, offset - start);
    }
    auto hex4() -> uint32_t {
        if (text.size() - offset < 4)
            fail("truncated escape");
        uint32_t   value{};
        const auto end = text.data() + offset + 4;
        if (std::from_chars(text.data() + offset, end, value, 16).ptr != end)
            fail("invalid escape");
        offset += 4;
        return value;
    }
    auto string() -> std::string {
        expect('"');
        std::string out;
        while (true) {
            if (offset >= text.size())
                fail("unterminated string");
            const char c = text[offset++];
            if (c == '"')
                return out;
            if (static_cast<uint8_t>(c) < 0x20)
                fail("control character in string");
            if (c != '\\') {
                out += c;
                continue;
            }
            if (offset >= text.size())
                fail("truncated escape");
            switch (const char e = text[offset++]) {
            case '"':
            case '\\':
            case '/':
                out += e;
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u': {
                uint32_t code = hex4();
                if (code >= 0xD800 && code < 0xDC00) {
                    if (!text.substr(offset).starts_with("\\u"))
                        fail("unpaired surrogate");
                    offset += 2;
                    const auto low = hex4();
                    if (low < 0xDC00 || low >= 0xE000)
                        fail("unpaired surrogate");
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                } else if (code >= 0xDC00 && code < 0xE000)
                    fail("unpaired surrogate");
                if (code < 0x80)
                    out += static_cast<char>(code);
                else if (code < 0x800) {
                    out += static_cast<char>(0xC0 | (code >> 6));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                } else if (code < 0x10000) {
                    out += static_cast<char>(0xE0 | (code >> 12));
                    out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                } else {
                    out += static_cast<char>(0xF0 | (code >> 18));
                    out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                }
                break;
            }
            default:
                fail("invalid escape");
            }
        }
    }
    // Reads '[' or '{' items until the closing bracket, calling item() for each.
    template <class F>
    auto list(char open, char close, F&& item) -> void {
        expect(open);
        enter();
        if (!consume(close)) {
            do
                item();
            while (consume(','));
            expect(close);
        }
        --depth;
    }
    auto skip() -> void {
        switch (peek()) {
        case '{':
            list('{', '}', [&] {
                string();
                expect(':');
                skip();
            });
            break;
        case '[':
            list('[', ']', [&] { skip(); });
            break;
        case '"':
            string();
            break;
        default:
            if (!literal("true") && !literal("false") && !literal("null"))
                number();
        }
    }
};

namespace detail {
inline auto write_string(std::string& out, std::string_view value) -> void {
    constexpr char hex[] = "0123456789abcdef";
    out                 += '"';
    for (const char c : value) {
        const auto byte = static_cast<uint8_t>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n')
            out += "\\n";
        else if (c == '\t')
            out += "\\t";
        else if (byte < 0x20) {
            out += "\\u00";
            out += hex[byte >> 4];
            out += hex[byte & 0xF];
        } else
            out += c;
    }
    out += '"';
}
template <class T>
auto write_number(std::string& out, T value) -> void {
    char buffer[64];
    out.append(buffer, std::to_chars(buffer, buffer + sizeof buffer, value).ptr);
}
template <class T>
constexpr auto omitted(const T& value) -> bool {
    if constexpr (optional<T> || shared<T>)
        return !value;
    else
        return false;
}

template <class T>
auto write_json(std::string& out, const T& value) -> void {
    serial::check(value);
    if constexpr (boolean<T>)
        out += value ? "true" : "false";
    else if constexpr (std::is_enum_v<T>) {
        serial::check_enum(value);
        detail::write_number(out, std::to_underlying(value));
    } else if constexpr (integer<T>)
        detail::write_number(out, value);
    else if constexpr (std::is_floating_point_v<T>) {
        if (std::isfinite(value))
            detail::write_number(out, value);
        else
            out += "null";
    } else if constexpr (text<T> || std::is_same_v<T, std::string_view>)
        detail::write_string(out, value);
    else if constexpr (std::is_same_v<T, const char*>)
        detail::write_string(out, value ? value : "");
    else if constexpr (fixed_sequence<T> || vector<T>) {
        out += '[';
        const auto item = [&](const auto& element) {
            if (out.back() != '[')
                out += ',';
            detail::write_json(out, element);
        };
        if constexpr (vector<T>)
            for (const auto& element : value)
                item(element);
        else
            for (size_t i = 0; i < fixed_size<T>; ++i)
                item(serial::element(value, i));
        out += ']';
    } else if constexpr (optional<T> || shared<T>) {
        if (value)
            detail::write_json(out, *value);
        else
            out += "null";
    } else if constexpr (variant<T>) {
        if (value.valueless_by_exception())
            throw error("valueless " + std::string(type_name<T>()));
        out += '[';
        detail::write_number(out, value.index());
        out += ',';
        std::visit([&](const auto& alternative) { detail::write_json(out, alternative); }, value);
        out += ']';
    } else if constexpr (object<T>) {
        out += '{';
        serial::for_each_member(value, [&](std::string_view name, const auto& member) {
            if (detail::omitted(member))
                return;
            if (out.back() != '{')
                out += ',';
            detail::write_string(out, name);
            out += ':';
            detail::write_json(out, member);
        });
        out += '}';
    } else
        static_assert(unsupported<T>, "type is not serializable");
}

template <class T>
auto read_number(json_reader& in, T& value) -> void {
    const auto token  = in.number();
    const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc{} || result.ptr != token.data() + token.size())
        in.fail("number out of range for " + std::string(type_name<T>()));
}

template <class T>
auto read_json(json_reader& in, T& value) -> void {
    if constexpr (boolean<T>) {
        if (in.literal("true"))
            value = true;
        else if (in.literal("false"))
            value = false;
        else
            in.fail("expected a bool");
    } else if constexpr (std::is_enum_v<T>) {
        std::underlying_type_t<T> raw{};
        detail::read_number(in, raw);
        value = static_cast<T>(raw);
        serial::check_enum(value);
    } else if constexpr (integer<T>)
        detail::read_number(in, value);
    else if constexpr (std::is_floating_point_v<T>) {
        if (in.literal("null"))
            value = std::numeric_limits<T>::quiet_NaN();
        else
            detail::read_number(in, value);
    } else if constexpr (text<T>)
        value = in.string();
    else if constexpr (text_view<T>)
        static_assert(unsupported<T>, "views cannot be read; use std::string");
    else if constexpr (fixed_sequence<T>) {
        size_t count{};
        in.list('[', ']', [&] {
            if (count == fixed_size<T>)
                in.fail("too many elements");
            detail::read_json(in, serial::element(value, count++));
        });
        if (count != fixed_size<T>)
            in.fail("too few elements");
    } else if constexpr (vector<T>) {
        value.clear();
        in.list('[', ']', [&] { detail::read_json(in, value.emplace_back()); });
    } else if constexpr (optional<T> || shared<T>) {
        value.reset();
        if (in.literal("null"))
            return;
        if constexpr (optional<T>)
            detail::read_json(in, value.emplace());
        else {
            auto item = std::make_shared<std::remove_const_t<typename T::element_type>>();
            detail::read_json(in, *item);
            value = std::move(item);
        }
    } else if constexpr (variant<T>) {
        in.expect('[');
        in.enter();
        size_t index{};
        detail::read_number(in, index);
        in.expect(',');
        serial::emplace_alternative(value, index, [&](auto& alternative) { detail::read_json(in, alternative); });
        in.expect(']');
        --in.depth;
    } else if constexpr (object<T>) {
        in.list('{', '}', [&] {
            const auto key = in.string();
            in.expect(':');
            bool found{};
            serial::for_each_member(value, [&](std::string_view name, auto& member) {
                if (!found && name == key) {
                    found = true;
                    detail::read_json(in, member);
                }
            });
            if (!found)
                in.skip();
        });
    } else
        static_assert(unsupported<T>, "type is not serializable");
    serial::check(value);
}
}

template <class T>
auto append_json(std::string& out, const T& value) -> void { detail::write_json(out, value); }
template <class T>
auto to_json(const T& value) -> std::string {
    std::string out;
    detail::write_json(out, value);
    return out;
}
template <class T>
auto from_json(std::string_view text) -> T {
    json_reader in{text};
    T           value{};
    detail::read_json(in, value);
    if (in.peek() != '\0' || in.offset != text.size())
        in.fail("trailing data");
    return value;
}
}
