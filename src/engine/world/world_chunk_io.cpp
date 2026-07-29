#include "engine/world/world_chunk_io.hpp"
#include "engine/exception.hpp"

#include <array>
#include <cstdint>
#include <fstream>

namespace {

constexpr std::uint32_t k_world_chunk_save_format_version{3}; // v3: size_x/y/z now the storage (halo-inclusive) resolution

struct chunk_file_header {
    std::array<char, 4> magic{'R', 'D', 'W', 'C'};
    std::uint32_t        version{k_world_chunk_save_format_version};
    std::uint32_t        lod{static_cast<std::uint32_t>(world_chunk_lod::lod1)};
    std::uint32_t        size_x{k_world_chunk_sample_resolution};
    std::uint32_t        size_y{k_world_chunk_sample_resolution};
    std::uint32_t        size_z{k_world_chunk_sample_resolution};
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

    const chunk_file_header header{.lod = static_cast<std::uint32_t>(chunk.lod)};
    if (!file.write(reinterpret_cast<const char*>(&header), sizeof(header)))
        throw engine_exception(engine_error_code::saved_game_write_failed, path.string());

    const auto density_bytes = static_cast<std::streamsize>(chunk.world_gen_density.size() * sizeof(float));
    if (!file.write(reinterpret_cast<const char*>(chunk.world_gen_density.data()), density_bytes))
        throw engine_exception(engine_error_code::saved_game_write_failed, path.string());

    const auto material_bytes = static_cast<std::streamsize>(chunk.material.size() * sizeof(terrain_material));
    if (!file.write(reinterpret_cast<const char*>(chunk.material.data()), material_bytes))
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
    // Day-1 has no resizing logic — any declared size other than the one fixed
    // k_world_chunk_sample_resolution this build understands is a hard error rather than
    // something to adapt to. Same treatment for an out-of-range lod.
    if (header.size_x != k_world_chunk_sample_resolution || header.size_y != k_world_chunk_sample_resolution ||
        header.size_z != k_world_chunk_sample_resolution)
        throw engine_exception(engine_error_code::saved_game_chunk_size_mismatch, path.string());
    if (header.lod > static_cast<std::uint32_t>(world_chunk_lod::lod2))
        throw engine_exception(engine_error_code::saved_game_chunk_size_mismatch, path.string());

    out_chunk.lod = static_cast<world_chunk_lod>(header.lod);

    const auto voxel_count = static_cast<std::size_t>(header.size_x) * header.size_y * header.size_z;
    out_chunk.world_gen_density.resize(voxel_count);
    out_chunk.material.resize(voxel_count);

    const auto density_bytes = static_cast<std::streamsize>(out_chunk.world_gen_density.size() * sizeof(float));
    if (!file.read(reinterpret_cast<char*>(out_chunk.world_gen_density.data()), density_bytes))
        throw engine_exception(engine_error_code::saved_game_read_failed, path.string());

    const auto material_bytes = static_cast<std::streamsize>(out_chunk.material.size() * sizeof(terrain_material));
    if (!file.read(reinterpret_cast<char*>(out_chunk.material.data()), material_bytes))
        throw engine_exception(engine_error_code::saved_game_read_failed, path.string());
}

auto create_saved_game(const std::filesystem::path& save_dir) -> void {
    world_chunk lod2_chunk;
    lod2_chunk.generate(world_chunk_lod::lod2, nullptr, 1);

    world_chunk lod1_chunk;
    lod1_chunk.generate(world_chunk_lod::lod1, &lod2_chunk, 2);

    save_world_chunk(save_dir, lod1_chunk);
}
