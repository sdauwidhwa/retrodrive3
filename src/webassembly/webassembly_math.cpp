#include "webassembly/webassembly_math.hpp"
#include "utils/deterministic_math.hpp"

namespace {
// About what the function costs in WebAssembly instructions.
constexpr uint64_t k_math_fuel = 100;

template <double (*Function)(double)>
auto unary(std::string name) -> webassembly_host_function {
    return make_webassembly_host_function("retrodrive", std::move(name), [](webassembly_caller& caller, double x) {
        caller.charge(k_math_fuel);
        return Function(x);
    });
}
} // namespace

auto webassembly_math_functions() -> std::vector<webassembly_host_function> {
    std::vector<webassembly_host_function> functions;
    functions.push_back(unary<deterministic_math::sin>("sin"));
    functions.push_back(unary<deterministic_math::cos>("cos"));
    functions.push_back(unary<deterministic_math::asin>("asin"));
    functions.push_back(unary<deterministic_math::acos>("acos"));
    functions.push_back(unary<deterministic_math::exp>("exp"));
    functions.push_back(unary<deterministic_math::log>("log"));
    functions.push_back(make_webassembly_host_function("retrodrive", "atan2", [](webassembly_caller& caller, double y, double x) {
        caller.charge(k_math_fuel);
        return deterministic_math::atan2(y, x);
    }));
    return functions;
}
