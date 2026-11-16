#include "runtime/headless.hpp"
#include <cstdio>
#include <exception>
auto main(int argc, const char** argv) -> int {
    try {
        if (const auto result = handle_headless_cli(argc, argv))
            return *result;
        std::fputs("Usage: server --build-id | --headless-simulate <ticks>\nNetwork transport is not implemented yet.\n", stderr);
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "RetroDrive headless failed: %s\n", error.what());
        return 1;
    }
}
