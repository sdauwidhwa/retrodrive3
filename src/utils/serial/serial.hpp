#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <clang_reflection.hpp>
#include <concepts>
#include <cstdint>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_double3.hpp>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// Reflection-driven serialization shared by every format. Aggregates are serialized member by
// member in declaration order. Types customize it with hooks found by ADL next to the type:
//   auto serial_valid(const T&) -> bool                          checked on write and after read
//   constexpr auto serial_skip(const T*) -> std::array<std::string_view, N>   members left out
// Enum values must be declared enumerators. One named `count` is a bound, not a value.
namespace serial {
struct error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <class T>
constexpr auto type_name() -> std::string_view {
    constexpr std::string_view name  = __PRETTY_FUNCTION__;
    constexpr auto             start = name.find("[T = ") + 5;
    return name.substr(start, name.rfind(']') - start);
}

template <class T>
struct glm_traits : std::false_type {};
template <glm::length_t L, class T, glm::qualifier Q>
struct glm_traits<glm::vec<L, T, Q>> : std::true_type {
    using element                = T;
    static constexpr size_t size = L;
};
template <class T, glm::qualifier Q>
struct glm_traits<glm::qua<T, Q>> : std::true_type {
    using element                = T;
    static constexpr size_t size = 4;
};

template <class T>
struct std_array_traits : std::false_type {};
template <class T, size_t N>
struct std_array_traits<std::array<T, N>> : std::true_type {};

template <class T, template <class...> class Template>
struct specialization_of : std::false_type {};
template <template <class...> class Template, class... A>
struct specialization_of<Template<A...>, Template> : std::true_type {};

template <class T>
concept boolean = std::is_same_v<T, bool>;
template <class T>
concept integer = std::is_integral_v<T> && !boolean<T>;
template <class T>
concept text = std::is_same_v<T, std::string>;
template <class T>
concept text_view = std::is_same_v<T, std::string_view> || std::is_same_v<T, const char*>;
template <class T>
concept fixed_sequence = glm_traits<T>::value || std_array_traits<T>::value || std::is_array_v<T>;
template <class T>
concept vector = specialization_of<T, std::vector>::value;
template <class T>
concept optional = specialization_of<T, std::optional>::value;
// Keyed by text, in key order.
template <class T>
concept text_map = specialization_of<T, std::map>::value && text<typename T::key_type>;
template <class T>
concept shared = specialization_of<T, std::shared_ptr>::value;
template <class T>
concept variant = specialization_of<T, std::variant>::value;
template <class T>
concept object = std::is_class_v<T> && std::is_aggregate_v<T> && !fixed_sequence<T>;

template <fixed_sequence T>
constexpr size_t fixed_size = [] {
    if constexpr (glm_traits<T>::value)
        return glm_traits<T>::size;
    else if constexpr (std::is_array_v<T>)
        return std::extent_v<T>;
    else
        return std::tuple_size_v<T>;
}();
template <class T>
    requires fixed_sequence<std::remove_const_t<T>>
constexpr auto element(T& value, size_t i) -> decltype(auto) {
    if constexpr (glm_traits<std::remove_const_t<T>>::value)
        return value[static_cast<glm::length_t>(i)];
    else
        return value[i];
}

// Arithmetic data whose memory is already the little-endian wire form.
template <class T>
constexpr bool bulk = std::endian::native == std::endian::little && std::is_arithmetic_v<T> && !boolean<T>;
template <class T>
constexpr bool bulk_array = std::is_array_v<T> && bulk<std::remove_all_extents_t<T>>;

template <class E>
struct enumerator {
    E                value{};
    std::string_view name;
};
template <class E>
constexpr bool has_count = requires { E::count; };
template <class E>
constexpr auto enumerators = []<size_t... I>(std::index_sequence<I...>) {
    constexpr std::array<enumerator<E>, sizeof...(I)> listed{
        enumerator<E>{enum_reflection<E>::template enumerator_value<I>, enum_reflection<E>::template enumerator_name<I>}
        ...
    };
    std::array<enumerator<E>, sizeof...(I) - has_count<E>> values{};
    std::ranges::copy_if(listed, values.begin(), [](const auto& item) { return item.name != "count"; });
    return values;
}(std::make_index_sequence<enum_reflection<E>::enumerator_count>{});
template <class E>
auto check_enum(E value) -> const enumerator<E>& {
    const auto found = std::ranges::find(enumerators<E>, value, &enumerator<E>::value);
    if (found == enumerators<E>.end())
        throw error("invalid " + std::string(type_name<E>()));
    return *found;
}

// Variants whose alternatives all name a tag with
//   constexpr auto serial_tag(const T*) -> std::string_view
// are written in JSON as the alternative's object with a leading "type" member.
template <class T>
concept tagged = requires { { serial_tag(static_cast<const T*>(nullptr)) } -> std::convertible_to<std::string_view>; };
template <class T>
struct tagged_alternatives : std::false_type {};
template <class... A>
struct tagged_alternatives<std::variant<A...>> : std::bool_constant<(tagged<A> && ...)> {};
template <class T>
concept tagged_variant = variant<T> && tagged_alternatives<T>::value;

template <class T>
auto check(const T& value) -> void {
    if constexpr (requires { { serial_valid(value) } -> std::convertible_to<bool>; })
        if (!serial_valid(value))
            throw error("invalid " + std::string(type_name<T>()));
}

template <class T>
constexpr auto skipped() {
    if constexpr (requires { serial_skip(static_cast<const T*>(nullptr)); })
        return serial_skip(static_cast<const T*>(nullptr));
    else
        return std::array<std::string_view, 0>{};
}
template <class T, size_t I>
constexpr bool included = [] {
    for (auto name : skipped<T>())
        if (name == reflection<T>::template variable_name<I>)
            return false;
    return true;
}();
template <class T>
constexpr bool skips_exist = []<size_t... I>(std::index_sequence<I...>) {
    for (auto name : skipped<T>())
        if (!((name == reflection<T>::template variable_name<I>) || ...))
            return false;
    return true;
}(std::make_index_sequence<reflection<T>::variable_count>{});
template <class T>
constexpr size_t member_count = []<size_t... I>(std::index_sequence<I...>) {
    return (size_t{included<T, I>} + ... + 0);
}(std::make_index_sequence<reflection<T>::variable_count>{});

// Calls f(name, member) for every serialized member of an aggregate, in declaration order.
template <class T, class F>
constexpr auto for_each_member(T& value, F&& f) -> void {
    using V = std::remove_const_t<T>;
    static_assert(object<V>, "only aggregates are serialized member by member");
    static_assert(skips_exist<V>, "serial_skip names a member that does not exist");
    [&]<size_t... I>(std::index_sequence<I...>) {
        const auto visit = [&]<size_t N>() {
            if constexpr (included<V, N>)
                f(std::string_view{reflection<V>::template variable_name<N>}, reflection<V>::template ref<N>(value));
        };
        (visit.template operator()<I>(), ...);
    }(std::make_index_sequence<reflection<V>::variable_count>{});
}

// Calls f(name, a_member, b_member) for every serialized member of two values of one aggregate type.
template <class A, class B, class F>
constexpr auto for_each_member_pair(A& a, B& b, F&& f) -> void {
    using V = std::remove_const_t<A>;
    static_assert(std::is_same_v<V, std::remove_const_t<B>>);
    static_assert(object<V>, "only aggregates are serialized member by member");
    [&]<size_t... I>(std::index_sequence<I...>) {
        const auto visit = [&]<size_t N>() {
            if constexpr (included<V, N>)
                f(std::string_view{reflection<V>::template variable_name<N>}, reflection<V>::template ref<N>(a), reflection<V>::template ref<N>(b));
        };
        (visit.template operator()<I>(), ...);
    }(std::make_index_sequence<reflection<V>::variable_count>{});
}

// Calls f(value.emplace<index>()) for a runtime alternative index.
template <variant T, class F>
auto emplace_alternative(T& value, size_t index, F&& f) -> void {
    if (index >= std::variant_size_v<T>)
        throw error("invalid " + std::string(type_name<T>()) + " alternative");
    [&]<size_t... I>(std::index_sequence<I...>) {
        (void)((index == I && (f(value.template emplace<I>()), true)) || ...);
    }(std::make_index_sequence<std::variant_size_v<T>>{});
}

template <class>
constexpr bool unsupported = false;
}
