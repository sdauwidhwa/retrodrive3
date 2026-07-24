#include "app.hpp"
#include "utils/defer.hpp"
#include <exception>
#include <fmt/format.h>

auto main(int argc, const char** argv) -> int {
    try {
        application& app = application::initialize(argc, argv);

        defer defer1([] {
            application::shutdown();
        });


        app.run();
        return 0;
    } catch (const std::exception& error) {
        fmt::print(stderr, "RetroDrive failed: {}\n", error.what());
        return 1;
    }
}
