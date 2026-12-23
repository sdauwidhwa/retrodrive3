#include "gameplay/world_checkpoint.hpp"
#include "build_identity.hpp"
#include "gameplay/game_content.hpp"
#include "utils/serial/binary.hpp"
#include <algorithm>
#include <array>
#include <fmt/format.h>
#include <fstream>
#include <span>
#include <string>

// File layout: magic | build ID | header size (u64) | world_checkpoint_header | world_checkpoint |
// FNV-1a checksum, all untagged serial binary. The magic, build ID and trailing checksum stay in
// place in every build, so any build can recognise an intact checkpoint from another one.
// game_state::restore_world checks gameplay rules.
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

// Terrain volumes: magic | build ID | terrain_volumes as untagged serial binary. The file name
// carries the FNV-1a checksum of all of it, so a world refers to exactly one version.
constexpr std::array<uint8_t, 8> volumes_magic{'R', 'D', 'V', 'O', 'L', 'U', 'M', 0};
constexpr size_t                 max_volumes_bytes = size_t{1} << 30;

auto read_file(const std::filesystem::path& path, size_t limit) -> std::vector<uint8_t> {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("cannot open " + path.string());
    const auto length = file.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(limit))
        throw std::runtime_error("invalid file size: " + path.string());
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        throw std::runtime_error("read failed: " + path.string());
    return bytes;
}

auto write_file(const std::filesystem::path& path, std::span<const uint8_t> bytes) -> void {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.flush();
    if (!file)
        throw std::runtime_error("write failed: " + path.string());
    file.close();
    if (!file)
        throw std::runtime_error("close failed: " + path.string());
}
}

auto terrain_volumes_file_name(uint64_t checksum) -> std::string { return fmt::format("terrain-{:016x}.bin", checksum); }

auto write_terrain_volumes(const std::filesystem::path& directory, const terrain_system::terrain_volumes& volumes) -> uint64_t {
    std::vector<uint8_t> bytes(volumes_magic.begin(), volumes_magic.end());
    bytes.insert(bytes.end(), build_identity::id.begin(), build_identity::id.end());
    serial::append_binary(bytes, volumes);
    if (bytes.size() > max_volumes_bytes)
        throw std::runtime_error("terrain volumes too large");
    const auto sum  = checksum(bytes);
    const auto path = directory / terrain_volumes_file_name(sum);
    if (std::filesystem::exists(path))
        return sum;
    const auto staged = directory / (terrain_volumes_file_name(sum) + ".tmp");
    write_file(staged, bytes);
    std::filesystem::rename(staged, path);
    return sum;
}

auto read_terrain_volumes(const std::filesystem::path& directory, uint64_t sum) -> terrain_system::terrain_volumes {
    const auto bytes = read_file(directory / terrain_volumes_file_name(sum), max_volumes_bytes);
    if (checksum(bytes) != sum)
        throw std::runtime_error("terrain volumes checksum mismatch");
    constexpr size_t prefix = volumes_magic.size() + build_identity::id.size();
    if (bytes.size() < prefix || !std::equal(volumes_magic.begin(), volumes_magic.end(), bytes.begin()) ||
        !std::equal(bytes.begin() + volumes_magic.size(), bytes.begin() + prefix, build_identity::id.begin(), build_identity::id.end()))
        throw std::runtime_error("terrain volumes from another build");
    return serial::from_binary<terrain_system::terrain_volumes>(std::span<const uint8_t>{bytes}.subspan(prefix));
}

namespace {
// The header and the checkpoint, after checking the file is an intact checkpoint of this build.
auto read_checkpoint_parts(const std::filesystem::path& path) -> std::pair<world_checkpoint_header, std::vector<uint8_t>> {
    auto bytes = read_file(path, max_file_bytes);
    if (bytes.size() < prefix_bytes + 8 + checksum_bytes || !std::equal(magic.begin(), magic.end(), bytes.begin()))
        throw std::runtime_error("not a world checkpoint: " + path.string());
    const auto body = std::span<const uint8_t>{bytes}.first(bytes.size() - checksum_bytes);
    if (serial::from_binary<uint64_t>(std::span<const uint8_t>{bytes}.last(checksum_bytes)) != checksum(body))
        throw std::runtime_error("world checkpoint checksum mismatch");
    const auto build = body.subspan(magic.size(), build_identity::id.size());
    if (!std::equal(build.begin(), build.end(), build_identity::id.begin(), build_identity::id.end()))
        throw checkpoint_build_mismatch("saved game requires a different game build (current " + std::string(build_identity::id) + ")");
    const auto header_size = serial::from_binary<uint64_t>(body.subspan(prefix_bytes, 8));
    if (header_size > body.size() - prefix_bytes - 8)
        throw std::runtime_error("invalid world checkpoint header");
    auto header = serial::from_binary<world_checkpoint_header>(body.subspan(prefix_bytes + 8, header_size));
    return {std::move(header), std::vector<uint8_t>(body.begin() + static_cast<std::ptrdiff_t>(prefix_bytes + 8 + header_size), body.end())};
}
}

auto read_world_checkpoint_header(const std::filesystem::path& path) -> world_checkpoint_header { return read_checkpoint_parts(path).first; }

auto read_world_checkpoint(const std::filesystem::path& path) -> world_checkpoint {
    const auto [header, checkpoint] = read_checkpoint_parts(path);
    if (header.game_content != game_content().hash)
        throw checkpoint_build_mismatch(fmt::format("saved game requires different game data (saved {:016x}, current {:016x})", header.game_content, game_content().hash));
    return serial::from_binary<world_checkpoint>(checkpoint);
}

auto write_world_checkpoint(const std::filesystem::path& path, const world_checkpoint& checkpoint) -> void {
    std::vector<uint8_t> bytes(magic.begin(), magic.end());
    bytes.insert(bytes.end(), build_identity::id.begin(), build_identity::id.end());
    const auto& content = game_content();
    const auto  header  = serial::to_binary(world_checkpoint_header{
        .data_patches      = content.data_patches,
        .game_content      = content.hash,
        .options           = checkpoint.options,
        .tick              = checkpoint.simulation.tick,
        .vessels           = checkpoint.simulation.vessels.size(),
        .character_walkers = checkpoint.simulation.character_walkers.size(),
        .cargo_crates      = checkpoint.simulation.cargo_crates.size(),
    });
    serial::append_binary(bytes, uint64_t{header.size()});
    bytes.insert(bytes.end(), header.begin(), header.end());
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
