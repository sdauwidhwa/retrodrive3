#pragma once
#include "utils/serial/serial.hpp"
#include <cstring>
#include <limits>
#include <span>

// Little-endian binary. Untagged: members in declaration order, so both sides must be the same
// build. Tagged: each member carries a key (hash of its name) and a byte length, so readers skip
// unknown members and keep defaults for missing ones. Variant alternatives are indices in both.
// Fixed across builds: variant index (1 byte), string/sequence length (4 bytes) and their layout.
namespace serial {
struct binary_reader {
    std::span<const uint8_t> bytes;
    size_t                   offset{};

    auto remaining() const -> size_t { return bytes.size() - offset; }
    auto take(size_t count) -> std::span<const uint8_t> {
        if (count > remaining())
            throw error("truncated binary data");
        const auto result  = bytes.subspan(offset, count);
        offset            += count;
        return result;
    }
    auto integer(unsigned count) -> uint64_t {
        uint64_t value{};
        for (unsigned i = 0; auto byte : take(count))
            value |= uint64_t{byte} << (8 * i++);
        return value;
    }
    auto finish() const -> void {
        if (offset != bytes.size())
            throw error("trailing binary data");
    }
};

namespace detail {
constexpr auto key(std::string_view name) -> uint32_t {
    uint32_t hash = 2166136261u;
    for (const char c : name)
        hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
    return hash;
}
template <class T>
constexpr bool unique_keys = []<size_t... I>(std::index_sequence<I...>) {
    constexpr std::array<uint32_t, sizeof...(I)> keys{detail::key(reflection<T>::template variable_name<I>)...};
    for (size_t a = 0; a < keys.size(); ++a)
        for (size_t b = a + 1; b < keys.size(); ++b)
            if (keys[a] == keys[b])
                return false;
    return true;
}(std::make_index_sequence<reflection<T>::variable_count>{});

template <class T>
using bits = std::conditional_t<sizeof(T) == 8, uint64_t, uint32_t>;

inline auto put(std::vector<uint8_t>& out, uint64_t value, unsigned count) -> void {
    for (unsigned i = 0; i < count; ++i)
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
inline auto put_length(std::vector<uint8_t>& out, size_t length) -> void {
    if (length > std::numeric_limits<uint32_t>::max())
        throw error("binary sequence too long");
    detail::put(out, length, 4);
}
inline auto put_raw(std::vector<uint8_t>& out, const void* data, size_t size) -> void {
    const auto* begin = static_cast<const uint8_t*>(data);
    out.insert(out.end(), begin, begin + size);
}
inline auto get_length(binary_reader& in, size_t element_size) -> size_t {
    const auto length = in.integer(4);
    if (length > in.remaining() / element_size)
        throw error("invalid binary sequence length");
    return static_cast<size_t>(length);
}

template <bool tagged, class T>
auto write(std::vector<uint8_t>& out, const T& value) -> void {
    serial::check(value);
    if constexpr (boolean<T>)
        detail::put(out, value, 1);
    else if constexpr (std::is_enum_v<T>) {
        serial::check_enum(value);
        detail::put(out, static_cast<std::make_unsigned_t<std::underlying_type_t<T>>>(std::to_underlying(value)), sizeof(T));
    } else if constexpr (integer<T>)
        detail::put(out, static_cast<std::make_unsigned_t<T>>(value), sizeof(T));
    else if constexpr (std::is_floating_point_v<T>)
        detail::put(out, std::bit_cast<bits<T>>(value), sizeof(T));
    else if constexpr (text<T> || text_view<T>) {
        const std::string_view view = value;
        detail::put_length(out, view.size());
        detail::put_raw(out, view.data(), view.size());
    } else if constexpr (bulk_array<T>)
        detail::put_raw(out, &value, sizeof(T));
    else if constexpr (fixed_sequence<T>)
        for (size_t i = 0; i < fixed_size<T>; ++i)
            detail::write<tagged>(out, serial::element(value, i));
    else if constexpr (vector<T>) {
        detail::put_length(out, value.size());
        if constexpr (bulk<typename T::value_type>)
            detail::put_raw(out, value.data(), value.size() * sizeof(typename T::value_type));
        else
            for (const auto& item : value)
                detail::write<tagged>(out, item);
    } else if constexpr (text_map<T>) {
        detail::put_length(out, value.size());
        for (const auto& [key, element] : value) {
            detail::write<tagged>(out, key);
            detail::write<tagged>(out, element);
        }
    } else if constexpr (optional<T> || shared<T>) {
        detail::put(out, static_cast<bool>(value), 1);
        if (value)
            detail::write<tagged>(out, *value);
    } else if constexpr (variant<T>) {
        static_assert(std::variant_size_v<T> <= 256);
        if (value.valueless_by_exception())
            throw error("valueless " + std::string(type_name<T>()));
        detail::put(out, value.index(), 1);
        std::visit([&](const auto& alternative) { detail::write<tagged>(out, alternative); }, value);
    } else if constexpr (object<T>) {
        if constexpr (tagged) {
            static_assert(unique_keys<T>);
            detail::put(out, member_count<T>, 4);
            serial::for_each_member(value, [&](std::string_view name, const auto& member) {
                detail::put(out, detail::key(name), 4);
                const auto length = out.size();
                detail::put(out, 0, 4);
                detail::write<tagged>(out, member);
                const auto size = out.size() - length - 4;
                if (size > std::numeric_limits<uint32_t>::max())
                    throw error("binary member too long");
                for (unsigned i = 0; i < 4; ++i)
                    out[length + i] = static_cast<uint8_t>(size >> (8 * i));
            });
        } else
            serial::for_each_member(value, [&](std::string_view, const auto& member) { detail::write<tagged>(out, member); });
    } else
        static_assert(unsupported<T>, "type is not serializable");
}

template <bool tagged, class T>
auto read(binary_reader& in, T& value) -> void {
    if constexpr (boolean<T>) {
        const auto byte = in.integer(1);
        if (byte > 1)
            throw error("invalid bool");
        value = byte != 0;
    } else if constexpr (std::is_enum_v<T>) {
        value = static_cast<T>(static_cast<std::underlying_type_t<T>>(in.integer(sizeof(T))));
        serial::check_enum(value);
    } else if constexpr (integer<T>)
        value = static_cast<T>(in.integer(sizeof(T)));
    else if constexpr (std::is_floating_point_v<T>)
        value = std::bit_cast<T>(static_cast<bits<T>>(in.integer(sizeof(T))));
    else if constexpr (text<T>) {
        const auto data = in.take(detail::get_length(in, 1));
        value.assign(reinterpret_cast<const char*>(data.data()), data.size());
    } else if constexpr (text_view<T>)
        static_assert(unsupported<T>, "views cannot be read; use std::string");
    else if constexpr (bulk_array<T>)
        std::memcpy(&value, in.take(sizeof(T)).data(), sizeof(T));
    else if constexpr (fixed_sequence<T>)
        for (size_t i = 0; i < fixed_size<T>; ++i)
            detail::read<tagged>(in, serial::element(value, i));
    else if constexpr (vector<T>) {
        using E = typename T::value_type;
        static_assert(!boolean<E> && !std::is_empty_v<E>);
        const auto length = detail::get_length(in, bulk<E> ? sizeof(E) : 1);
        value.clear();
        value.resize(length);
        if constexpr (bulk<E>)
            std::memcpy(value.data(), in.take(length * sizeof(E)).data(), length * sizeof(E));
        else
            for (auto& item : value)
                detail::read<tagged>(in, item);
    } else if constexpr (text_map<T>) {
        const auto length = detail::get_length(in, 1);
        value.clear();
        for (size_t i = 0; i < length; ++i) {
            typename T::key_type key;
            detail::read<tagged>(in, key);
            const auto [element, wz_inserted] = value.try_emplace(std::move(key));
            if (!wz_inserted)
                throw error("repeated key " + element->first);
            detail::read<tagged>(in, element->second);
        }
    } else if constexpr (optional<T> || shared<T>) {
        bool present{};
        detail::read<tagged>(in, present);
        value.reset();
        if (!present)
            return;
        if constexpr (optional<T>)
            detail::read<tagged>(in, value.emplace());
        else {
            auto item = std::make_shared<std::remove_const_t<typename T::element_type>>();
            detail::read<tagged>(in, *item);
            value = std::move(item);
        }
    } else if constexpr (variant<T>)
        serial::emplace_alternative(value, in.integer(1), [&](auto& alternative) { detail::read<tagged>(in, alternative); });
    else if constexpr (object<T>) {
        if constexpr (tagged) {
            const auto count = in.integer(4);
            for (uint64_t i = 0; i < count; ++i) {
                const auto    wanted = static_cast<uint32_t>(in.integer(4));
                binary_reader member_in{in.take(static_cast<size_t>(in.integer(4)))};
                serial::for_each_member(value, [&](std::string_view name, auto& member) {
                    if (detail::key(name) != wanted)
                        return;
                    detail::read<tagged>(member_in, member);
                    member_in.finish();
                });
            }
        } else
            serial::for_each_member(value, [&](std::string_view, auto& member) { detail::read<tagged>(in, member); });
    } else
        static_assert(unsupported<T>, "type is not serializable");
    serial::check(value);
}
}

template <class T>
auto append_binary(std::vector<uint8_t>& out, const T& value) -> void { detail::write<false>(out, value); }
template <class T>
auto read_binary(binary_reader& in, T& value) -> void { detail::read<false>(in, value); }
template <class T>
auto to_binary(const T& value) -> std::vector<uint8_t> {
    std::vector<uint8_t> out;
    detail::write<false>(out, value);
    return out;
}
template <class T>
auto from_binary(std::span<const uint8_t> bytes) -> T {
    binary_reader in{bytes};
    T             value{};
    detail::read<false>(in, value);
    in.finish();
    return value;
}

template <class T>
auto to_tagged_binary(const T& value) -> std::vector<uint8_t> {
    std::vector<uint8_t> out;
    detail::write<true>(out, value);
    return out;
}
template <class T>
auto from_tagged_binary(std::span<const uint8_t> bytes) -> T {
    binary_reader in{bytes};
    T             value{};
    detail::read<true>(in, value);
    in.finish();
    return value;
}
}
