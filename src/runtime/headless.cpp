#include "runtime/headless.hpp"
#include "gameplay/game_state.hpp"
#include "runtime/build_compatibility.hpp"
#include <charconv>
#include <fmt/format.h>

static_assert(terrain_system::k_chunk_size_in_cells == build_identity::chunk_cells);

auto handle_headless_cli(int argc, const char** argv) -> std::optional<int> {
    if (argc == 2 && std::string_view{argv[1]} == "--build-id") {
        fmt::print("{}\n", build_identity::id);
        return 0;
    }
    if (argc >= 2 && std::string_view{argv[1]} == "--headless-simulate") {
        uint64_t ticks = 0;
        if (argc != 3)
            throw std::invalid_argument("--headless-simulate requires a tick count");
        const std::string_view value{argv[2]};
        const auto             parsed = std::from_chars(value.data(), value.data() + value.size(), ticks);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
            throw std::invalid_argument("invalid headless tick count");
        game_state state(0xC0FFEE1234ULL);
        for (uint64_t tick = 0; tick < ticks; ++tick)
            gameplay_tick(state, 1.0f / 60.0f);
        fmt::print("Headless simulation: {} ticks, {}-cell chunks, build {}\n", state.tick_number(), build_identity::chunk_cells, build_identity::id);
        return 0;
    }
    return std::nullopt;
}
