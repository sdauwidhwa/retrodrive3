#include "utils/deterministic_math.hpp"
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <type_traits>

namespace {

// Every platform must compute exactly these result bits (docs/simulation.md#deterministic-math).
constexpr uint64_t k_expected_hash = 0xf161c3413a583093ULL;

uint64_t g_hash     = 0xcbf29ce484222325ULL;
int      g_failures = 0;

template <class T>
auto check(const char* name, double input, T result, T platform) -> void {
    using bits_type   = std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>;
    using signed_type = std::make_signed_t<bits_type>;
    const auto bits   = std::bit_cast<bits_type>(result);
    for (size_t i = 0; i < sizeof bits; ++i)
        g_hash = (g_hash ^ ((bits >> (8 * i)) & 0xff)) * 0x100000001b3ULL;
    // Each library is within one unit in the last place of the exact result, so they differ by at most two.
    const auto ordered = [](T value) {
        const auto b = std::bit_cast<signed_type>(value);
        return b < 0 ? std::numeric_limits<signed_type>::min() - b : b;
    };
    const auto distance = ordered(result) - ordered(platform);
    if ((distance > 2 || distance < -2) && g_failures++ < 10)
        std::printf("%s(%a): %a, the platform's %a\n", name, input, static_cast<double>(result), static_cast<double>(platform));
}

template <class T>
auto check_all(T x, T y, T unit, T positive) -> void {
    namespace math = deterministic_math;
    check("sin", x, math::sin(x), std::sin(x));
    check("cos", x, math::cos(x), std::cos(x));
    check("asin", unit, math::asin(unit), std::asin(unit));
    check("acos", unit, math::acos(unit), std::acos(unit));
    check("atan2", x, math::atan2(y, x), std::atan2(y, x));
    check("exp", y, math::exp(y), std::exp(y));
    check("log", positive, math::log(positive), std::log(positive));
}

} // namespace

auto main() -> int {
    for (int i = 0; i < 20000; ++i) {
        const double t        = (i + 0.5) / 20000;
        const double x        = (t - 0.5) * (i % 97 == 0 ? 2e7 : 200.0);
        const double y        = (0.5 - t * t) * 80.0;
        const double unit     = 2 * t - 1;
        const double positive = std::ldexp(1 + t, i % 61 - 30);
        check_all(x, y, unit, positive);
        check_all(static_cast<float>(x), static_cast<float>(y), static_cast<float>(unit), static_cast<float>(positive));
    }
    if (g_hash != k_expected_hash) {
        std::printf("result hash %016llx, expected %016llx\n", static_cast<unsigned long long>(g_hash), static_cast<unsigned long long>(k_expected_hash));
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
