#include "app.hpp"
#include <exception>
#include <fmt/format.h>

auto main() -> int {
    try {
        application::instance().run();
        return 0;
    } catch (const std::exception& error) {
        fmt::print(stderr, "RetroDrive failed: {}\n", error.what());
        return 1;
    }
}
