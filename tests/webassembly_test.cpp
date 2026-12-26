#include "utils/deterministic_math.hpp"
#include "webassembly/webassembly_math.hpp"
#include "webassembly/webassembly_runtime.hpp"
#include <fmt/format.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <source_location>

namespace {
int failures{};

auto check(bool ok, std::string_view what, std::source_location where = std::source_location::current()) -> void {
    if (ok)
        return;
    ++failures;
    fmt::print("FAILED line {}: {}\n", where.line(), what);
}

template <class F>
auto error_of(F&& f) -> std::string {
    try {
        f();
    } catch (const webassembly_error& error) {
        return error.what();
    }
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    if (argc != 2) {
        fmt::print("usage: webassembly_test <test_module.wasm>\n");
        return 2;
    }
    std::ifstream              file(argv[1], std::ios::binary);
    const std::vector<uint8_t> code{std::istreambuf_iterator<char>(file), {}};
    const webassembly_module   module(code);

    int  doubled = 0;
    auto hosts   = std::vector{
        make_webassembly_host_function("test", "twice", [&](int32_t value) {
            ++doubled;
            return value * 2;
        }),
        make_webassembly_host_function("test", "fail", [] { throw webassembly_error("host refused"); }),
        make_webassembly_host_function("test", "fill", [](webassembly_caller& caller, uint32_t address, uint32_t count) {
            std::vector<float> values(count);
            for (uint32_t i = 0; i < count; ++i)
                values[i] = static_cast<float>(i + 1);
            caller.write_array<float>(address, values);
        }),
        make_webassembly_host_function("test", "sum", [](webassembly_caller& caller, uint32_t address, uint32_t count) {
            float total = 0;
            for (const float value : caller.read_array<float>(address, count))
                total += value;
            return total;
        }),
        make_webassembly_host_function("test", "expensive", [](webassembly_caller& caller) { caller.charge(10'000); }),
    };
    for (auto& math : webassembly_math_functions())
        hosts.push_back(std::move(math));
    const webassembly_limits limits{.fuel = 1'000'000, .memory_bytes = 1 << 20};
    const auto               run = [&](std::string_view name, std::vector<webassembly_value> arguments) { return module.call(name, arguments, hosts, limits); };

    check(run("add", {int32_t{2}, int32_t{3}}) == std::vector<webassembly_value>{int32_t{5}}, "add");
    check(run("call_twice", {int32_t{20}}) == std::vector<webassembly_value>{int32_t{41}} && doubled == 1, "imports call the host");
    check(error_of([&] { (void)run("call_fail", {}); }).contains("host refused"), "a host exception traps the module");
    check(error_of([&] { (void)run("spin", {}); }).contains("ran out of fuel"), "fuel stops an endless loop");
    check(run("grow", {int32_t{1000}}) == std::vector<webassembly_value>{int32_t{-1}}, "memory stays within its limit");
    check(run("difference_bits", {std::numeric_limits<float>::infinity()}) == std::vector<webassembly_value>{int32_t{0x7FC00000}}, "NaNs are canonical");
    check(!error_of([&] { (void)run("halt", {}); }).empty(), "a trap is reported");
    check(error_of([&] { (void)run("add", {int32_t{1}}); }).contains("other parameters"), "a signature mismatch is reported");
    check(run("round_trip", {}) == std::vector<webassembly_value>{10.0f}, "the host writes and reads the module's memory");
    check(error_of([&] { (void)run("sum_outside", {}); }).contains("outside the module's memory"), "memory outside the module traps it");
    check(error_of([&] { (void)run("spend", {}); }).contains("ran out of fuel"), "host functions charge fuel");
    check(run("sine", {0.5}) == std::vector<webassembly_value>{deterministic_math::sin(0.5)}, "the game's maths reach modules");
    check(error_of([&] { (void)run("absent", {}); }).contains("no function"), "a missing export is reported");
    check(!error_of([] { webassembly_module invalid(std::vector<uint8_t>{1, 2, 3}); }).empty(), "invalid code is refused");

    if (failures == 0)
        fmt::print("webassembly: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
