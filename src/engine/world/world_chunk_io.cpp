#include "engine/world/world_chunk_io.hpp"
#include "engine/exception.hpp"

#include <array>
#include <cstdint>
#include <fstream>

namespace {

constexpr std::uint32_t k_world_chunk_save_format_version{1};

struct chunk_file_header {
    std::array<char, 4> magic{'R', 'D', 'W', 'C'};
    std::uint32_t        version{k_world_chunk_save_format_version};
    std::uint32_t        size_x{k_world_chunk_size};
    std::uint32_t        size_y{k_world_chunk_size};
    std::uint32_t        size_z{k_world_chunk_size};
};

auto chunk_file_path(const std::filesystem::path& save_dir) -> std::filesystem::path {
    // Coordinate-addressed filename previews (without implementing) a future multi-chunk layout —
    // day-1 only ever writes/reads chunk (0,0,0), but a future loader already knows where to look.
    return save_dir / "world" / "chunk_0_0_0.bin";
}

} // namespace

auto save_world_chunk(const std::filesystem::path& save_dir, const world_chunk& chunk) -> void {
    const std::filesystem::path path = chunk_file_path(save_dir);

    std::error_code error_code;
    std::filesystem::create_directories(path.parent_path(), error_code);
    if (error_code)
        throw engine_exception(engine_error_code::saved_game_directory_create_failed, path.parent_path().string());

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
        throw engine_exception(engine_error_code::saved_game_open_failed, path.string());

    const chunk_file_header header;
    if (!file.write(reinterpret_cast<const char*>(&header), sizeof(header)))
        throw engine_exception(engine_error_code::saved_game_write_failed, path.string());

    const auto density_bytes = static_cast<std::streamsize>(chunk.density.size() * sizeof(float));
    if (!file.write(reinterpret_cast<const char*>(chunk.density.data()), density_bytes))
        throw engine_exception(engine_error_code::saved_game_write_failed, path.string());
}

auto load_world_chunk(const std::filesystem::path& save_dir, world_chunk& out_chunk) -> void {
    const std::filesystem::path path = chunk_file_path(save_dir);

    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw engine_exception(engine_error_code::saved_game_open_failed, path.string());

    chunk_file_header header{};
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)))
        throw engine_exception(engine_error_code::saved_game_read_failed, path.string());

    if (header.magic != chunk_file_header{}.magic)
        throw engine_exception(engine_error_code::saved_game_magic_mismatch, path.string());
    if (header.version != k_world_chunk_save_format_version)
        throw engine_exception(engine_error_code::saved_game_version_unsupported, path.string());
    // Day-1 has no resizing logic — any declared size other than the one fixed k_world_chunk_size
    // this build understands is a hard error rather than something to adapt to.
    if (header.size_x != k_world_chunk_size || header.size_y != k_world_chunk_size || header.size_z != k_world_chunk_size)
        throw engine_exception(engine_error_code::saved_game_chunk_size_mismatch, path.string());

    out_chunk.density.resize(static_cast<std::size_t>(header.size_x) * header.size_y * header.size_z);
    const auto density_bytes = static_cast<std::streamsize>(out_chunk.density.size() * sizeof(float));
    if (!file.read(reinterpret_cast<char*>(out_chunk.density.data()), density_bytes))
        throw engine_exception(engine_error_code::saved_game_read_failed, path.string());
}

auto create_saved_game(const std::filesystem::path& save_dir) -> void {
    world_chunk chunk;
    chunk.fill_default();
    save_world_chunk(save_dir, chunk);
}
