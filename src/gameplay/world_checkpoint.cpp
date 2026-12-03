#include "gameplay/world_checkpoint.hpp"
#include "build_identity.hpp"
#include "serial/binary.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <string>

// File layout: magic | build ID | world_checkpoint as untagged serial binary | FNV-1a checksum.
// The magic, build ID and trailing checksum stay in place in every build, so any build can
// recognise an intact checkpoint from another one. game_state::restore_world checks gameplay rules.
namespace {
constexpr std::array<uint8_t, 8> magic{'R', 'D', 'W', 'O', 'R', 'L', 'D', 0};
constexpr size_t                 prefix_bytes   = magic.size() + build_identity::id.size();
constexpr size_t                 checksum_bytes = 8;
constexpr size_t                 max_file_bytes = 4u * 1024u * 1024u;

auto checksum(std::span<const uint8_t> bytes) -> uint64_t {
    uint64_t hash = 14695981039346656037ull;
    for (auto byte : bytes)
        hash = (hash ^ byte) * 1099511628211ull;
    return hash;
}
}

auto read_world_checkpoint(const std::filesystem::path& path) -> world_checkpoint {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("cannot open world checkpoint: " + path.string());
    const auto length = file.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(max_file_bytes))
        throw std::runtime_error("invalid world checkpoint file size");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        throw std::runtime_error("world checkpoint read failed");
    if (bytes.size() < prefix_bytes + checksum_bytes || !std::equal(magic.begin(), magic.end(), bytes.begin()))
        throw std::runtime_error("not a world checkpoint: " + path.string());
    const auto body = std::span<const uint8_t>{bytes}.first(bytes.size() - checksum_bytes);
    if (serial::from_binary<uint64_t>(std::span<const uint8_t>{bytes}.last(checksum_bytes)) != checksum(body))
        throw std::runtime_error("world checkpoint checksum mismatch");
    const auto build = body.subspan(magic.size(), build_identity::id.size());
    if (!std::equal(build.begin(), build.end(), build_identity::id.begin(), build_identity::id.end()))
        throw checkpoint_build_mismatch("saved game requires a different game build (current " + std::string(build_identity::id) + ")");
    return serial::from_binary<world_checkpoint>(body.subspan(prefix_bytes));
}

auto write_world_checkpoint(const std::filesystem::path& path, const world_checkpoint& checkpoint) -> void {
    std::vector<uint8_t> bytes(magic.begin(), magic.end());
    bytes.insert(bytes.end(), build_identity::id.begin(), build_identity::id.end());
    serial::append_binary(bytes, checkpoint);
    serial::append_binary(bytes, checksum(bytes));
    if (bytes.size() > max_file_bytes)
        throw std::runtime_error("world checkpoint too large");
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.flush();
    if (!file)
        throw std::runtime_error("world checkpoint write failed");
    file.close();
    if (!file)
        throw std::runtime_error("world checkpoint close failed");
}
