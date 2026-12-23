#pragma once
#include "runtime/launch.hpp"

// The headless-simulate smoke run: deterministic simulation hashes and gameplay checks, printed.
auto run_headless_simulate(const launch_headless_simulate& command, const path_config& paths) -> int;
