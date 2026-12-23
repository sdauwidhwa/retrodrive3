#pragma once
#include "runtime/launch.hpp"

// Console loops until Ctrl+C or SIGTERM, in either executable.
auto run_headless_server(const launch_headless_server& command) -> int;
auto run_headless_observer(const launch_multiplayer_join& command, const path_config& paths) -> int;
