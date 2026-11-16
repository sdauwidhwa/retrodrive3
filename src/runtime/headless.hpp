#pragma once
#include "runtime/launch.hpp"
#include <optional>
// Shared non-graphical startup/dispatch. A missing result asks the caller to open presentation.
auto run_shared_launch(launch_configuration& configuration) -> std::optional<int>;
