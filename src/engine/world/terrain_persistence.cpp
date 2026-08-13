#include "pch.hpp"
#include "engine/world/terrain_persistence.hpp"
#include "engine/exception.hpp"
#include "engine/log/log.hpp"
#include "engine/world/terrain_build_tag.hpp"

#include <fstream>
#include <type_traits>

#include <fmt/format.h>

namespace terrain_persistence {

namespace {

// Arbitrary sentinels, distinct from each other — just enough to tell "not one of our files at
// all" (saved_game_magic_mismatch) apart from "one of our files, wrong build" (the build_tag
// check, only meaningful for world.meta).
constexpr std::uint64_t k_world_meta_magic = 0x52545257524C4432ULL;
constexpr std::uint64_t k_edit_log_magic   = 0x5254524544474C31ULL;

auto world_meta_path(const std::filesystem::path& terrain_dir) -> std::filesystem::path {
    return terrain_dir / "world.meta";
}

auto edit_log_path(const std::filesystem::path& terrain_dir, glm::i64vec3 coord) -> std::filesystem::path {
    return terrain_dir / "macro" / fmt::format("{}_{}_{}.editlog", coord.x, coord.y, coord.z);
}

} // namespace

auto save_terrain_world_meta(const std::filesystem::path& terrain_dir, const terrain_world_meta& meta) -> void {
    static_assert(std::is_trivially_copyable_v<terrain_layout_params>);

    std::error_code ec;
    std::filesystem::create_directories(terrain_dir / "macro", ec);
    if (ec)
        throw engine_exception(engine_error_code::saved_game_directory_create_failed, terrain_dir.string());

    const std::filesystem::path path = world_meta_path(terrain_dir);
    std::ofstream                 file(path, std::ios::binary | std::ios::trunc);
    if (!file)
        throw engine_exception(engine_error_code::saved_game_open_failed, path.string());

    const std::uint64_t magic = k_world_meta_magic;
    file.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    file.write(reinterpret_cast<const char*>(&meta.build_tag), sizeof(meta.build_tag));
    file.write(reinterpret_cast<const char*>(&meta.seed), sizeof(meta.seed));
    file.write(reinterpret_cast<const char*>(&meta.layout), sizeof(meta.layout));
    if (!file)
        throw engine_exception(engine_error_code::saved_game_write_failed, path.string());
}

auto load_terrain_world_meta(const std::filesystem::path& terrain_dir) -> terrain_world_meta {
    static_assert(std::is_trivially_copyable_v<terrain_layout_params>);

    const std::filesystem::path path = world_meta_path(terrain_dir);
    std::ifstream                 file(path, std::ios::binary);
    if (!file)
        throw engine_exception(engine_error_code::saved_game_open_failed, path.string());

    std::uint64_t magic{0};
    file.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    if (!file || magic != k_world_meta_magic)
        throw engine_exception(engine_error_code::saved_game_magic_mismatch, path.string());

    terrain_world_meta meta;
    file.read(reinterpret_cast<char*>(&meta.build_tag), sizeof(meta.build_tag));
    file.read(reinterpret_cast<char*>(&meta.seed), sizeof(meta.seed));
    file.read(reinterpret_cast<char*>(&meta.layout), sizeof(meta.layout));
    if (!file)
        throw engine_exception(engine_error_code::saved_game_read_failed, path.string());

    // The entire policy: no migration, no partial trust. See this file's own header comment.
    if (meta.build_tag != k_terrain_build_tag)
        throw engine_exception(
            engine_error_code::saved_game_version_unsupported,
            fmt::format("terrain save build tag {:#018x} != current build tag {:#018x}", meta.build_tag, k_terrain_build_tag));
    return meta;
}

auto append_terrain_edit_record(const std::filesystem::path& terrain_dir, glm::i64vec3 macro_chunk_coord, const terrain_edit_record& record)
    -> bool {
    static_assert(std::is_trivially_copyable_v<terrain_edit_record>);

    const std::filesystem::path path = edit_log_path(terrain_dir, macro_chunk_coord);
    std::error_code                ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        log_error("terrain: failed to create edit log directory {}: {}", path.parent_path().string(), ec.message());
        return false;
    }

    const bool     wz_new_file = !std::filesystem::exists(path);
    std::ofstream file(path, std::ios::binary | std::ios::app);
    if (!file) {
        log_error("terrain: failed to open edit log {} for append", path.string());
        return false;
    }
    if (wz_new_file) {
        const std::uint64_t magic = k_edit_log_magic;
        file.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    }
    file.write(reinterpret_cast<const char*>(&record), sizeof(record));
    if (!file) {
        log_error("terrain: failed to append edit record to {}", path.string());
        return false;
    }
    return true;
}

auto load_terrain_edit_log(const std::filesystem::path& terrain_dir, glm::i64vec3 macro_chunk_coord) -> std::vector<terrain_edit_record> {
    static_assert(std::is_trivially_copyable_v<terrain_edit_record>);

    const std::filesystem::path path = edit_log_path(terrain_dir, macro_chunk_coord);
    if (!std::filesystem::exists(path))
        return {}; // never edited -- the normal case for the overwhelming majority of chunks

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        log_warn("terrain: failed to open edit log {}, ignoring", path.string());
        return {};
    }

    std::uint64_t magic{0};
    file.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    if (!file || magic != k_edit_log_magic) {
        log_warn("terrain: edit log {} has a bad header, ignoring", path.string());
        return {};
    }

    std::vector<terrain_edit_record> log;
    terrain_edit_record                record;
    while (file.read(reinterpret_cast<char*>(&record), sizeof(record)))
        log.push_back(record);
    return log;
}

} // namespace terrain_persistence
