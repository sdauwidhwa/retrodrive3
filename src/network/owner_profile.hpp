#pragma once
#include "gameplay/player_identity.hpp"
#include <filesystem>

namespace net {
auto profile_for_server(const std::filesystem::path& config, std::string_view endpoint) -> owner_key;
}
