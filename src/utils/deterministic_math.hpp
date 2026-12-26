#pragma once
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

// musl's implementations in src/third-party/musl. The platforms' math libraries round some results
// differently, so code outside target-client calls these instead of <cmath>'s and glm's
// trigonometry, exponentials and logarithms (docs/simulation.md#deterministic-math).
extern "C" {
float  musl_sinf(float);
float  musl_cosf(float);
float  musl_asinf(float);
float  musl_acosf(float);
float  musl_atan2f(float, float);
float  musl_expf(float);
float  musl_logf(float);
double musl_sin(double);
double musl_cos(double);
double musl_asin(double);
double musl_acos(double);
double musl_atan2(double, double);
double musl_exp(double);
double musl_log(double);
}

namespace deterministic_math {

[[nodiscard]] inline auto sin(float x) -> float { return musl_sinf(x); }
[[nodiscard]] inline auto cos(float x) -> float { return musl_cosf(x); }
[[nodiscard]] inline auto asin(float x) -> float { return musl_asinf(x); }
[[nodiscard]] inline auto acos(float x) -> float { return musl_acosf(x); }
[[nodiscard]] inline auto atan2(float y, float x) -> float { return musl_atan2f(y, x); }
[[nodiscard]] inline auto exp(float x) -> float { return musl_expf(x); }
[[nodiscard]] inline auto log(float x) -> float { return musl_logf(x); }
[[nodiscard]] inline auto sin(double x) -> double { return musl_sin(x); }
[[nodiscard]] inline auto cos(double x) -> double { return musl_cos(x); }
[[nodiscard]] inline auto asin(double x) -> double { return musl_asin(x); }
[[nodiscard]] inline auto acos(double x) -> double { return musl_acos(x); }
[[nodiscard]] inline auto atan2(double y, double x) -> double { return musl_atan2(y, x); }
[[nodiscard]] inline auto exp(double x) -> double { return musl_exp(x); }
[[nodiscard]] inline auto log(double x) -> double { return musl_log(x); }

// glm::angleAxis and glm::slerp with the functions above.
[[nodiscard]] inline auto angle_axis(float angle, glm::vec3 axis) -> glm::quat {
    const float half = angle * 0.5f;
    const float s    = sin(half);
    return {cos(half), axis.x * s, axis.y * s, axis.z * s};
}

[[nodiscard]] inline auto slerp(glm::quat from, glm::quat to, float fraction) -> glm::quat {
    float cos_theta = glm::dot(from, to);
    if (cos_theta < 0) {
        to        = -to;
        cos_theta = -cos_theta;
    }
    if (cos_theta > 1 - glm::epsilon<float>())
        return {glm::mix(from.w, to.w, fraction), glm::mix(from.x, to.x, fraction), glm::mix(from.y, to.y, fraction), glm::mix(from.z, to.z, fraction)};
    const float angle = acos(cos_theta);
    return (sin((1 - fraction) * angle) * from + sin(fraction * angle) * to) / sin(angle);
}

} // namespace deterministic_math
