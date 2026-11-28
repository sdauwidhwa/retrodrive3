// simple_json.hpp - a small JSON serializer built on <clang_reflection.hpp>.
//
// simple_json::to_json(value) supports:
//   - bool, integers and floating point (NaN and infinity become null)
//   - enums, written as their underlying integer
//   - char, std::string, std::string_view, char arrays and C strings
//   - std::optional (empty becomes null)
//   - ranges such as std::vector and C arrays, written as arrays
//   - any other struct or class, written as an object whose keys are its
//     public data members in declaration order
//
// Requires the reflection-enabled clang and C++17.

#ifndef SIMPLE_JSON_HPP
#define SIMPLE_JSON_HPP

#include <clang_reflection.hpp>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace simple_json {

template <class T>
void write(std::string& out, const T& value);

namespace detail {

template <class>
inline constexpr bool always_false = false;

template <class T>
struct is_optional : std::false_type {};
template <class T>
struct is_optional<std::optional<T>> : std::true_type {};

template <class T, class = void>
struct is_range : std::false_type {};
template <class T>
struct is_range<T, std::void_t<decltype(std::begin(std::declval<const T&>())), decltype(std::end(std::declval<const T&>()))>>
    : std::true_type {};

inline void write_string(std::string& out, std::string_view text) {
    static constexpr char hex[]  = "0123456789abcdef";
    out                         += '"';
    for (char ch : text) {
        auto byte = static_cast<unsigned char>(ch);
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (byte < 0x20) {
                out += "\\u00";
                out += hex[byte >> 4];
                out += hex[byte & 0xF];
            } else {
                out += ch;
            }
        }
    }
    out += '"';
}

template <class T>
void write_number(std::string& out, T value) {
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value)) { // JSON has no NaN or Infinity.
            out += "null";
            return;
        }
    }
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    out.append(buffer, result.ptr);
}

// Writes the value of member I. A bit-field has no ref, so it is copied out
// with get; every other member is read in place.
template <std::size_t I, class T>
void write_member(std::string& out, const T& object) {
    using R = reflection<T>;
    if constexpr (R::template is_bit_field<I>)
        write(out, R::template get<I>(object));
    else
        write(out, R::template ref<I>(object));
}

// Writes {"name":value,...}. Each element of Is is one public member, so the
// fold expression expands to one name/value pair per member.
template <class T, std::size_t... Is>
void write_object(std::string& out, const T& object, std::index_sequence<Is...>) {
    using R  = reflection<T>;
    out     += '{';
    ((out += (Is == 0 ? "" : ","),
      write_string(out, R::template variable_name<Is>),
      out += ':',
      write_member<Is>(out, object)),
     ...);
    out += '}';
}

} // namespace detail

template <class T>
void write(std::string& out, const T& value) {
    if constexpr (std::is_same_v<T, bool>) {
        out += value ? "true" : "false";
    } else if constexpr (std::is_same_v<T, char>) {
        detail::write_string(out, std::string_view(&value, 1));
    } else if constexpr (std::is_arithmetic_v<T>) {
        detail::write_number(out, value);
    } else if constexpr (std::is_enum_v<T>) {
        detail::write_number(out, static_cast<std::underlying_type_t<T>>(value));
    } else if constexpr (std::is_array_v<T> &&
                         std::is_same_v<std::remove_extent_t<T>, char>) {
        // A char array holds a string up to its first null character.
        std::size_t length = 0;
        while (length < std::extent_v<T> && value[length] != '\0')
            ++length;
        detail::write_string(out, std::string_view(value, length));
    } else if constexpr (std::is_same_v<T, const char*> ||
                         std::is_same_v<T, char*>) {
        if (value)
            detail::write_string(out, value);
        else
            out += "null";
    } else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
        detail::write_string(out, value);
    } else if constexpr (detail::is_optional<T>::value) {
        if (value)
            write(out, *value);
        else
            out += "null";
    } else if constexpr (detail::is_range<T>::value) {
        out        += '[';
        bool first  = true;
        for (const auto& element : value) {
            if (!first)
                out += ',';
            first = false;
            write(out, element);
        }
        out += ']';
    } else if constexpr (std::is_class_v<T>) {
        detail::write_object(
            out,
            value,
            std::make_index_sequence<reflection<T>::variable_count>{});
    } else {
        static_assert(detail::always_false<T>, "simple_json: unsupported type");
    }
}

template <class T>
std::string to_json(const T& value) {
    std::string out;
    write(out, value);
    return out;
}

} // namespace simple_json

#endif // SIMPLE_JSON_HPP
