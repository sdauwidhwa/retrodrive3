#include "utils/serial/binary.hpp"
#include "utils/serial/json.hpp"
#include <cstdlib>
#include <fmt/format.h>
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
auto rejects(F&& f) -> bool {
    try {
        f();
    } catch (const serial::error&) {
        return true;
    }
    return false;
}

enum class bounded : uint8_t { first,
                               second,
                               count };
enum class sparse : int16_t { low  = -300,
                              zero = 0,
                              high = 500,
                              top  = high };
enum unscoped { plain = 7 };

struct record {
    bounded             kind{};
    std::vector<sparse> values;
};

static_assert(serial::enumerators<bounded>.size() == 2);
static_assert(serial::enumerators<sparse>.size() == 4);

auto test_binary() -> void {
    check(serial::to_binary(sparse::low) == std::vector<uint8_t>{0xD4, 0xFE}, "an enum is its underlying integer");
    check(serial::from_binary<sparse>(serial::to_binary(sparse::high)) == sparse::high, "sparse values round-trip");
    check(serial::from_tagged_binary<record>(serial::to_tagged_binary(record{bounded::second, {sparse::low}})).values.front() == sparse::low, "tagged binary round-trips");
    check(rejects([] { (void)serial::from_binary<bounded>(std::array<uint8_t, 1>{2}); }), "count is not a value");
    check(rejects([] { (void)serial::from_binary<sparse>(std::array<uint8_t, 2>{1, 0}); }), "undeclared values are not read");
    check(rejects([] { (void)serial::to_binary(static_cast<sparse>(1)); }), "undeclared values are not written");
}

auto test_json() -> void {
    check(serial::to_json(record{
              bounded::second,
              {sparse::low, sparse::high}
    }) == R"({"kind":"second","values":["low","high"]})",
          "enums are written by name");
    check(serial::to_json(plain) == R"("plain")", "unscoped enums are written by name");
    const auto read = serial::from_json<record>(R"({"kind":1,"values":["low",-300,"top",500]})");
    check(read.kind == bounded::second && read.values == std::vector{sparse::low, sparse::low, sparse::high, sparse::high}, "names and integers are read");
    for (const auto* text : {R"("missing")", R"("count")", "2", "256", "-1", "0.5", "true"})
        check(rejects([&] { (void)serial::from_json<bounded>(text); }), text);
    check(rejects([] { (void)serial::to_json(bounded::count); }), "count is not written");
}
}

auto main() -> int {
    test_binary();
    test_json();
    fmt::print("{}\n", failures ? fmt::format("{} checks failed", failures) : "All serial checks passed");
    return failures ? 1 : 0;
}
