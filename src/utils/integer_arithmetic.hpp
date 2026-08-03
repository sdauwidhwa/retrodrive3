#pragma once

#include <cstdint>
#include <limits>

namespace integer_arithmetic {

// Every division helper requires positive_divisor > 0. Keeping validation at public/domain
// boundaries lets these remain constexpr/noexcept in inner coordinate loops.
constexpr auto floor_divide(std::int64_t value, std::int64_t positive_divisor) noexcept -> std::int64_t {
    const std::int64_t quotient  = value / positive_divisor;
    const std::int64_t remainder = value % positive_divisor;
    return remainder < 0 ? quotient - 1 : quotient;
}

constexpr auto floor_modulo(std::int64_t value, std::int64_t positive_divisor) noexcept -> std::int64_t {
    const std::int64_t remainder = value % positive_divisor;
    return remainder < 0 ? remainder + positive_divisor : remainder;
}

constexpr auto ceil_divide(std::int64_t value, std::int64_t positive_divisor) noexcept -> std::int64_t {
    const std::int64_t quotient  = value / positive_divisor;
    const std::int64_t remainder = value % positive_divisor;
    return remainder > 0 ? quotient + 1 : quotient;
}

// On failure, checked operations leave result unchanged.
constexpr auto checked_add(std::int64_t  left,
                           std::int64_t  right,
                           std::int64_t& result) noexcept -> bool {
    if ((right > 0 && left > std::numeric_limits<std::int64_t>::max() - right) ||
        (right < 0 && left < std::numeric_limits<std::int64_t>::min() - right))
        return false;
    result = left + right;
    return true;
}

constexpr auto checked_multiply(std::int64_t  left,
                                std::int64_t  right,
                                std::int64_t& result) noexcept -> bool {
    if (left == 0 || right == 0) {
        result = 0;
        return true;
    }
    if (left == -1 && right == std::numeric_limits<std::int64_t>::min())
        return false;
    if (right == -1 && left == std::numeric_limits<std::int64_t>::min())
        return false;

    if (left > 0) {
        if (right > 0) {
            if (left > std::numeric_limits<std::int64_t>::max() / right)
                return false;
        } else if (right < std::numeric_limits<std::int64_t>::min() / left) {
            return false;
        }
    } else if (right > 0) {
        if (left < std::numeric_limits<std::int64_t>::min() / right)
            return false;
    } else if (left < std::numeric_limits<std::int64_t>::max() / right) {
        return false;
    }

    result = left * right;
    return true;
}

constexpr auto unsigned_magnitude(std::int64_t value) noexcept -> std::uint64_t {
    if (value >= 0)
        return static_cast<std::uint64_t>(value);
    return static_cast<std::uint64_t>(-(value + 1)) + 1u;
}

constexpr auto squared_sum_saturated(std::uint64_t x,
                                     std::uint64_t y,
                                     std::uint64_t z) noexcept -> std::uint64_t {
    std::uint64_t       result{};
    const std::uint64_t components[]{x, y, z};
    for (const std::uint64_t component : components) {
        if (component != 0 && component > std::numeric_limits<std::uint64_t>::max() / component)
            return std::numeric_limits<std::uint64_t>::max();
        const std::uint64_t square = component * component;
        if (square > std::numeric_limits<std::uint64_t>::max() - result)
            return std::numeric_limits<std::uint64_t>::max();
        result += square;
    }
    return result;
}

constexpr auto squared_length_saturated(std::int64_t x,
                                        std::int64_t y,
                                        std::int64_t z) noexcept -> std::uint64_t {
    return squared_sum_saturated(unsigned_magnitude(x),
                                 unsigned_magnitude(y),
                                 unsigned_magnitude(z));
}

constexpr auto integer_square_root(std::uint64_t value) noexcept -> std::uint64_t {
    std::uint64_t result{};
    std::uint64_t bit = std::uint64_t{1} << 62u;
    while (bit > value)
        bit >>= 2u;

    while (bit != 0) {
        if (value >= result + bit) {
            value  -= result + bit;
            result  = (result >> 1u) + bit;
        } else {
            result >>= 1u;
        }
        bit >>= 2u;
    }
    return result;
}

// Requires min <= max. Returning uint64 represents the full distance between INT64_MIN and
// INT64_MAX without overflow.
constexpr auto distance_to_closed_interval(std::int64_t value,
                                           std::int64_t min,
                                           std::int64_t max) noexcept -> std::uint64_t {
    if (value < min)
        return static_cast<std::uint64_t>(min) - static_cast<std::uint64_t>(value);
    if (value > max)
        return static_cast<std::uint64_t>(value) - static_cast<std::uint64_t>(max);
    return 0;
}

} // namespace integer_arithmetic
