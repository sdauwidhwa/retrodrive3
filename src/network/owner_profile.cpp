#include "network/owner_profile.hpp"
#include <fmt/format.h>
#include <fstream>
#include <random>

namespace net {
auto profile_for_server(const std::filesystem::path& config, std::string_view endpoint) -> owner_key {
    uint64_t address = 14695981039346656037ull;
    for (unsigned char c : endpoint)
        address = (address ^ c) * 1099511628211ull;
    const auto directory = config / "owners";
    const auto path      = directory / fmt::format("{:016x}.key", address);
    std::filesystem::create_directories(directory);
    if (!std::filesystem::exists(path)) {
        owner_key                               key{};
        std::random_device                      random;
        std::uniform_int_distribution<unsigned> byte(0, 255);
        do {
            for (auto& b : key)
                b = static_cast<uint8_t>(byte(random));
        } while (key == owner_key{} || key == local_owner_key);
        const auto    temporary = directory / fmt::format("{:016x}-{:08x}.tmp", address, random());
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        std::filesystem::permissions(temporary, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        out.write(reinterpret_cast<const char*>(key.data()), key.size());
        out.close();
        if (!out)
            throw std::runtime_error("could not write player profile");
        // Publish complete credentials exactly once, including simultaneous client launches.
        std::error_code error;
        std::filesystem::create_hard_link(temporary, path, error);
        std::filesystem::remove(temporary);
        if (error && !std::filesystem::exists(path))
            throw std::filesystem::filesystem_error("publish player profile", path, error);
    }
    owner_key     key{};
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(key.data()), key.size());
    if (!in || in.peek() != std::char_traits<char>::eof() || key == owner_key{} || key == local_owner_key)
        throw std::runtime_error("invalid player profile: " + path.string());
    return key;
}
}
