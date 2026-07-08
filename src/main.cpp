#include "engine/renderer.hpp"
#include <exception>
#include <fmt/format.h>

auto main() -> int {
    try {
        renderer app;
        app.run();
        return 0;
    } catch (const std::exception& error) {
        fmt::print(stderr, "RetroDrive failed: {}\n", error.what());
        return 1;
    }
}
