#include "gameplay/terrain_checkpoint.hpp"
#include "build_identity.hpp"
#if defined(__clang__) && __has_include(<clang_reflection.hpp>)
#include <clang_reflection.hpp>
#define RETRODRIVE_SAVE_REFLECTION 1
#else
#define RETRODRIVE_SAVE_REFLECTION 0
#endif
#include <bit>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace terrain_system {
namespace {
constexpr std::array<uint8_t, 8> magic{'R', 'D', 'T', 'E', 'R', 'R', 'N', 0};
constexpr size_t                 max_edits      = 65536;
constexpr size_t                 header_bytes   = 8 + 4 + 4 + 4 + 8 + 4 + build_identity::id.size();
constexpr size_t                 edit_bytes     = 4 * 8 + 2;
constexpr size_t                 max_file_bytes = 4u * 1024u * 1024u;

struct writer {
    std::vector<uint8_t> bytes;
    void                 integer(uint64_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i)
            bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
    void real(double value) { integer(std::bit_cast<uint64_t>(value), 8); }
};
struct reader {
    std::span<const uint8_t> bytes;
    size_t                   offset{};
    auto                     integer(unsigned count) -> uint64_t {
        if (count > bytes.size() - offset)
            throw std::runtime_error("truncated terrain checkpoint");
        uint64_t value{};
        for (unsigned i = 0; i < count; ++i)
            value |= uint64_t{bytes[offset++]} << (i * 8);
        return value;
    }
    auto real() -> double { return std::bit_cast<double>(integer(8)); }
    auto take(size_t count) -> reader {
        if (count > bytes.size() - offset)
            throw std::runtime_error("truncated terrain checkpoint");
        reader result{bytes.subspan(offset, count)};
        offset += count;
        return result;
    }
    void finish() const {
        if (offset != bytes.size())
            throw std::runtime_error("trailing terrain checkpoint data");
    }
};
// This archive only traverses the explicit save records below. Scalars, orientations and
// collection lengths have one representation on disk on every supported compiler.
template <class A, class T>
void field(A& stream, T& value) {
    using V                = std::remove_cv_t<T>;
    constexpr bool reading = std::is_same_v<A, reader>;
    if constexpr (std::is_integral_v<V> || std::is_enum_v<V>) {
        if constexpr (reading)
            value = static_cast<V>(stream.integer(sizeof(V)));
        else
            stream.integer(static_cast<uint64_t>(value), sizeof(V));
    } else if constexpr (std::is_floating_point_v<V>) {
        using bits = std::conditional_t<sizeof(V) == 8, uint64_t, uint32_t>;
        if constexpr (reading)
            value = std::bit_cast<V>(static_cast<bits>(stream.integer(sizeof(V))));
        else
            stream.integer(std::bit_cast<bits>(value), sizeof(V));
    } else if constexpr (std::is_same_v<V, glm::quat>) {
        field(stream, value.w);
        field(stream, value.x);
        field(stream, value.y);
        field(stream, value.z);
    } else if constexpr (std::is_same_v<V, glm::vec3> || std::is_same_v<V, glm::dvec3>) {
        field(stream, value.x);
        field(stream, value.y);
        field(stream, value.z);
    } else if constexpr (std::is_same_v<V, owner_key>) {
        for (auto& byte : value)
            field(stream, byte);
    } else if constexpr (std::is_same_v<V, std::vector<structure_part>> || std::is_same_v<V, std::vector<saved_vessel>>) {
        constexpr auto limit = std::is_same_v<V, std::vector<structure_part>> ? max_structure_parts : k_max_vessels;
        if constexpr (reading) {
            const auto count = stream.integer(4);
            if (count > limit)
                throw std::runtime_error("invalid save collection size");
            value.resize(static_cast<size_t>(count));
        } else {
            if (value.size() > limit)
                throw std::runtime_error("invalid save collection size");
            stream.integer(value.size(), 4);
        }
        for (auto& item : value)
            field(stream, item);
    } else {
        static_assert(std::is_same_v<V, structure_part> || std::is_same_v<V, structure_rigid_group> ||
                      std::is_same_v<V, saved_vessel> || std::is_same_v<V, vessel_checkpoint>);
#if RETRODRIVE_SAVE_REFLECTION
        [&]<size_t... I>(std::index_sequence<I...>) {
            (field(stream, reflection<V>::template ref<I>(value)), ...);
        }(std::make_index_sequence<reflection<V>::variable_count>{});
#else
        // Stock C++ builds use the same declaration order as the reflection preset.
        auto visit = [&](auto&... member) { (field(stream, member), ...); };
        if constexpr (std::is_same_v<V, structure_part>) {
            auto& [id, parent, kind, position, rotation] = value;
            visit(id, parent, kind, position, rotation);
        } else if constexpr (std::is_same_v<V, structure_rigid_group>) {
            auto& [revision, parts] = value;
            visit(revision, parts);
        } else if constexpr (std::is_same_v<V, saved_vessel>) {
            auto& [id, owner, key, pos, rot, linear, angular, group] = value;
            visit(id, owner, key, pos, rot, linear, angular, group);
        } else {
            auto& [tick, next_vessel, next_player, time, origin, vessels] = value;
            visit(tick, next_vessel, next_player, time, origin, vessels);
        }
#endif
    }
}
auto checksum(std::span<const uint8_t> bytes) -> uint64_t {
    uint64_t hash = 14695981039346656037ull;
    for (auto byte : bytes)
        hash = (hash ^ byte) * 1099511628211ull;
    return hash;
}
void validate_edit(const terrain_edit& edit) {
    const double limit = (static_cast<double>(INT32_MAX) - 32) * k_junction_grid_cell_size;
    if (!std::isfinite(edit.radius) || edit.radius <= 0 || edit.radius > chunk_span_in_meters(15) ||
        (edit.operation != terraform_operation::add_solid && edit.operation != terraform_operation::remove_solid))
        throw std::runtime_error("invalid terrain checkpoint edit");
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(edit.center[axis]) || std::abs(edit.center[axis]) + edit.radius > limit)
            throw std::runtime_error("invalid terrain checkpoint edit position");
}
auto read_edit(reader& in, uint64_t id) -> terrain_edit {
    const double x = in.real(), y = in.real(), z = in.real(), radius = in.real();
    const auto   operation = in.integer(1), material = in.integer(1);
    terrain_edit edit{
        id,
        static_cast<terraform_operation>(operation),
        {x, y, z},
        radius,
        static_cast<uint8_t>(material)
    };
    validate_edit(edit);
    return edit;
}
void require_cells(uint64_t cells) {
    if (cells != k_chunk_size_in_cells)
        throw std::runtime_error("terrain checkpoint chunk size is incompatible (stored " + std::to_string(cells) + ", required " + std::to_string(k_chunk_size_in_cells) + ")");
}
}

auto read_terrain_checkpoint(const std::filesystem::path& path) -> terrain_checkpoint {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("cannot open terrain checkpoint: " + path.string());
    const auto length = file.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(max_file_bytes))
        throw std::runtime_error("invalid terrain checkpoint file size");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        throw std::runtime_error("terrain checkpoint read failed");
    if (bytes.size() < magic.size() || !std::equal(magic.begin(), magic.end(), bytes.begin()))
        throw std::runtime_error("unversioned or unsupported terrain checkpoint");
    reader in{bytes};
    in.take(magic.size());
    if (in.integer(4) != k_checkpoint_format_version)
        throw std::runtime_error("unsupported terrain checkpoint format version");
    if (in.integer(4) != k_world_generation_version)
        throw std::runtime_error("terrain checkpoint world generation version is incompatible");
    require_cells(in.integer(4));
    terrain_checkpoint result{.seed = in.integer(8)};
    const auto         count   = in.integer(4);
    const auto         version = in.take(build_identity::id.size()).bytes;
    if (!std::equal(version.begin(), version.end(), build_identity::id.begin()))
        throw std::runtime_error("saved game requires a different game version (current " + std::string(build_identity::id) + ")");
    if (count > max_edits || bytes.size() < header_bytes + count * edit_bytes + 8)
        throw std::runtime_error("invalid terrain checkpoint edit count or size");
    reader footer{std::span<const uint8_t>{bytes}.last(8)};
    if (footer.integer(8) != checksum(std::span<const uint8_t>{bytes}.first(bytes.size() - 8)))
        throw std::runtime_error("terrain checkpoint checksum mismatch");
    result.edits.reserve(static_cast<size_t>(count));
    for (size_t i = 0; i < count; ++i)
        result.edits.push_back(read_edit(in, i + 1));
    field(in, result.simulation);
    in.integer(8);
    in.finish();
    return result;
}

auto write_terrain_checkpoint(const std::filesystem::path& path, uint64_t seed, std::span<const terrain_edit> edits, const vessel_checkpoint& simulation) -> void {
    if (edits.size() > max_edits)
        throw std::runtime_error("terrain checkpoint edit limit exceeded");
    writer out;
    out.bytes.insert(out.bytes.end(), magic.begin(), magic.end());
    out.integer(k_checkpoint_format_version, 4);
    out.integer(k_world_generation_version, 4);
    out.integer(k_chunk_size_in_cells, 4);
    out.integer(seed, 8);
    out.integer(edits.size(), 4);
    out.bytes.insert(out.bytes.end(), build_identity::id.begin(), build_identity::id.end());
    for (const auto& edit : edits) {
        validate_edit(edit);
        out.real(edit.center.x);
        out.real(edit.center.y);
        out.real(edit.center.z);
        out.real(edit.radius);
        out.integer(static_cast<uint8_t>(edit.operation), 1);
        out.integer(edit.material, 1);
    }
    field(out, simulation);
    out.integer(checksum(out.bytes), 8);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(out.bytes.data()), static_cast<std::streamsize>(out.bytes.size()));
    file.flush();
    if (!file)
        throw std::runtime_error("terrain checkpoint write failed");
    file.close();
    if (!file)
        throw std::runtime_error("terrain checkpoint close failed");
}
}
