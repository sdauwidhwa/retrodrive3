#include "app.hpp"
#include <exception>
#include <fmt/format.h>

auto main(int argc, const char** argv) -> int {
    try {
        auto& app = application::instance();
        app.parse_and_save_process_args(argc, argv);
        app.run();
        return 0;
    } catch (const std::exception& error) {
        fmt::print(stderr, "RetroDrive failed: {}\n", error.what());
        return 1;
    }
}
