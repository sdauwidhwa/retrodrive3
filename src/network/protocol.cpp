#include "network/protocol.hpp"
#include <bit>
#include <stdexcept>

namespace net {
namespace {
struct writer {
    packet bytes;
    void   integer(uint64_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i)
            bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
    void real(double value) { integer(std::bit_cast<uint64_t>(value), 8); }
    void vector(glm::dvec3 value) {
        real(value.x);
        real(value.y);
        real(value.z);
    }
    void text(std::string_view value) {
        if (value.size() > 1024)
            throw std::invalid_argument("protocol string too long");
        integer(value.size(), 2);
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void id(terrain_system::chunk_id value) {
        if (!valid_chunk_id(value))
            throw std::invalid_argument("invalid chunk address");
        integer(value.lod, 1);
        integer(std::bit_cast<uint64_t>(value.x), 8);
        integer(std::bit_cast<uint64_t>(value.y), 8);
        integer(std::bit_cast<uint64_t>(value.z), 8);
    }
};
struct reader {
    std::span<const uint8_t> bytes;
    size_t                   cursor{};
    auto                     integer(unsigned count) -> uint64_t {
        if (count > bytes.size() - cursor)
            throw std::invalid_argument("truncated protocol message");
        uint64_t value{};
        for (unsigned i = 0; i < count; ++i)
            value |= uint64_t{bytes[cursor++]} << (8 * i);
        return value;
    }
    auto real() -> double { return std::bit_cast<double>(integer(8)); }
    auto vector() -> glm::dvec3 {
        const double x = real(), y = real(), z = real();
        return {x, y, z};
    }
    auto text() -> std::string {
        const auto count = integer(2);
        if (count > 1024 || count > bytes.size() - cursor)
            throw std::invalid_argument("invalid protocol string");
        std::string value(reinterpret_cast<const char*>(bytes.data() + cursor), count);
        cursor += count;
        return value;
    }
    auto id() -> terrain_system::chunk_id {
        const auto               lod = integer(1);
        const auto               x = std::bit_cast<int64_t>(integer(8)), y = std::bit_cast<int64_t>(integer(8)), z = std::bit_cast<int64_t>(integer(8));
        terrain_system::chunk_id value{static_cast<int>(lod), z, y, x};
        if (!valid_chunk_id(value))
            throw std::invalid_argument("invalid chunk address");
        return value;
    }
};
void write_part(writer& out, const structure_part& p) {
    out.integer(p.id, 4);
    out.integer(p.welded_to, 4);
    out.integer(static_cast<uint8_t>(p.kind), 1);
    out.vector(glm::dvec3{p.position});
    out.real(p.rotation.w);
    out.real(p.rotation.x);
    out.real(p.rotation.y);
    out.real(p.rotation.z);
}
auto read_part(reader& in) -> structure_part {
    structure_part p;
    p.id        = static_cast<uint32_t>(in.integer(4));
    p.welded_to = static_cast<uint32_t>(in.integer(4));
    p.kind      = static_cast<part_kind>(in.integer(1));
    p.position  = glm::vec3{in.vector()};
    p.rotation  = glm::quat{float(in.real()), float(in.real()), float(in.real()), float(in.real())};
    return p;
}
void command(writer& out, const game_command& value) {

    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, terraform_command> || std::is_same_v<T, extract_terrain_command>) {
            out.integer(std::is_same_v<T, terraform_command> ? 0 : 1, 1);
            out.vector(v.center);
            out.real(v.radius);
            if constexpr (std::is_same_v<T, terraform_command>) {
                out.integer(static_cast<uint8_t>(v.operation), 1);
                out.integer(v.material, 1);
            } else
                out.integer(v.samples_per_axis, 4);
        } else if constexpr (std::is_same_v<T, spawn_vessel_command>) {
            out.integer(2, 1);
            out.vector(v.position);
        } else if constexpr (std::is_same_v<T, despawn_vessel_command>) {
            out.integer(3, 1);
            out.integer(v.vessel, 8);
        } else if constexpr (std::is_same_v<T, control_vessel_command>) {
            out.integer(4, 1);
            out.integer(v.vessel, 8);
            out.real(v.throttle);
        } else if constexpr (std::is_same_v<T, weld_part_command>) {
            out.integer(5, 1);
            out.integer(v.vessel, 8);
            out.integer(v.revision, 4);
            write_part(out, v.part);
        } else if constexpr (std::is_same_v<T, remove_part_command>) {
            out.integer(6, 1);
            out.integer(v.vessel, 8);
            out.integer(v.revision, 4);
            out.integer(v.part, 4);
        }
    },
               value);
}
auto command(reader& in) -> game_command {
    const auto kind = in.integer(1);
    if (kind == 2)
        return spawn_vessel_command{in.vector()};
    if (kind == 3)
        return despawn_vessel_command{in.integer(8)};
    if (kind == 4)
        return control_vessel_command{in.integer(8), float(in.real())};
    if (kind == 5)
        return weld_part_command{in.integer(8), static_cast<uint32_t>(in.integer(4)), read_part(in)};
    if (kind == 6)
        return remove_part_command{in.integer(8), static_cast<uint32_t>(in.integer(4)), static_cast<uint32_t>(in.integer(4))};
    if (kind > 1)
        throw std::invalid_argument("unknown gameplay command");
    const auto center = in.vector();
    const auto radius = in.real();
    if (kind == 0) {
        const auto operation = in.integer(1), material = in.integer(1);
        return terraform_command{center, radius, static_cast<terrain_system::terraform_operation>(operation), static_cast<uint8_t>(material)};
    }
    if (kind == 1)
        return extract_terrain_command{center, radius, static_cast<uint32_t>(in.integer(4))};
    throw std::invalid_argument("unknown gameplay command");
}
auto status(reader& in) -> command_status {
    const auto value = in.integer(1);
    if (value > static_cast<unsigned>(command_status::outside_physics_area))
        throw std::invalid_argument("invalid command status");
    return static_cast<command_status>(value);
}
}
auto valid_chunk_id(terrain_system::chunk_id id) noexcept -> bool {
    if (id.lod < 0 || id.lod > 15)
        return false;
    const int64_t span  = int64_t{1} << id.lod;
    // Keep generation inside the topology grid's supported coordinate range, with headroom.
    const auto    limit = static_cast<int64_t>((static_cast<double>(INT32_MAX) - 32) * terrain_system::k_junction_grid_cell_size / terrain_system::k_lod0_chunk_size_in_meters);
    for (const auto v : {id.x, id.y, id.z})
        if (v < -limit || v > limit - span || v % span != 0)
            return false;
    return true;
}
auto valid_region(const terrain_system::authoritative_region& r) noexcept -> bool {
    if (!r.revision)
        return false;
    const double limit = (static_cast<double>(INT32_MAX) - 32) * terrain_system::k_junction_grid_cell_size;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(r.minimum[i]) || !std::isfinite(r.maximum[i]) || r.minimum[i] > r.maximum[i] || std::abs(r.minimum[i]) > limit || std::abs(r.maximum[i]) > limit || r.maximum[i] - r.minimum[i] > 2 * terrain_system::chunk_span_in_meters(15))
            return false;
    return true;
}
auto encode(const message& value) -> packet {
    writer out;
    out.integer(value.index(), 1);
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, hello>) {
            out.integer(v.protocol, 4);
            out.text(v.build);
            out.integer(v.cells, 4);
            if (v.protocol >= 5)
                for (auto byte : v.credential)
                    out.integer(byte, 1);
        } else if constexpr (std::is_same_v<T, welcome>) {
            out.integer(v.player, 8);
            out.integer(v.seed, 8);
            out.integer(v.allowed_control_modes.spectator | (v.allowed_control_modes.piloting << 1) | (v.allowed_control_modes.rts << 2), 1);
        } else if constexpr (std::is_same_v<T, rejected>)
            out.text(v.reason);
        else if constexpr (std::is_same_v<T, terrain_system::authoritative_region>) {
            if (!valid_region(v))
                throw std::invalid_argument("invalid terrain region");
            out.integer(v.revision, 8);
            out.integer(v.tick, 8);
            out.vector(v.minimum);
            out.vector(v.maximum);
        } else if constexpr (std::is_same_v<T, chunk_request>)
            out.id(v.id);
        else if constexpr (std::is_same_v<T, terrain_system::authoritative_chunk>) {
            out.id(v.id);
            out.integer(v.revision, 8);
            out.integer(v.value.m_version, 8);
            out.integer(v.value.m_source_revision, 8);
            out.integer(static_cast<uint8_t>(v.value.m_content), 1);
            if (v.value.m_content == terrain_system::chunk_content::surface) {
                if (!v.value.m_surface)
                    throw std::invalid_argument("missing terrain payload");
                for (auto& plane : v.value.m_surface->signed_distance.data)
                    for (auto& row : plane)
                        for (auto x : row)
                            out.integer(std::bit_cast<uint16_t>(x), 2);
                for (auto& plane : v.value.m_surface->density.data)
                    for (auto& row : plane)
                        for (auto x : row)
                            out.integer(x, 1);
            }
        } else if constexpr (std::is_same_v<T, command_request>) {
            out.integer(v.sequence, 8);
            command(out, v.payload);
        } else if constexpr (std::is_same_v<T, receipt>) {
            out.integer(v.sequence, 8);
            out.integer(static_cast<uint8_t>(v.value.status), 1);
            out.integer(v.value.id, 8);
        } else if constexpr (std::is_same_v<T, command_result>) {
            out.integer(v.id, 8);
            out.integer(v.player, 8);
            out.integer(v.request_sequence, 8);
            out.integer(v.tick, 8);
            out.integer(static_cast<uint8_t>(v.status), 1);
            out.integer(v.edit, 8);
            out.integer(v.extraction.has_value(), 1);
            if (v.extraction) {
                out.integer(v.extraction->edit_id, 8);
                out.real(v.extraction->estimated_removed_volume_m3);
                out.real(v.extraction->sample_spacing_meters);
                out.integer(v.extraction->samples_inside_brush, 4);
            }
            out.integer(v.vessel, 8);
        } else if constexpr (std::is_same_v<T, vessel_layout>) {
            if (!v.vessel || !valid_structure(v.group))
                throw std::invalid_argument("invalid vessel layout");
            out.integer(v.vessel, 8);
            out.integer(v.group.revision, 4);
            out.integer(v.group.parts.size(), 2);
            for (const auto& part : v.group.parts)
                write_part(out, part);
        } else if constexpr (std::is_same_v<T, vessel_snapshot>) {
            if (!valid_vessel_snapshot(v))
                throw std::invalid_argument("invalid vessel snapshot");
            out.integer(v.tick, 8);
            out.real(v.time);
            out.integer(v.vessels.size(), 2);
            for (const auto& vessel : v.vessels) {
                out.integer(vessel.id, 8);
                out.integer(vessel.owner, 8);
                out.vector(vessel.position);
                out.real(vessel.rotation.w);
                out.real(vessel.rotation.x);
                out.real(vessel.rotation.y);
                out.real(vessel.rotation.z);
                out.vector(glm::dvec3{vessel.linear_velocity});
                out.vector(glm::dvec3{vessel.angular_velocity});
                out.integer(vessel.layout_revision, 4);
            }
        }
    },
               value);
    if (out.bytes.size() > max_packet_bytes)
        throw std::length_error("protocol message too large");
    return std::move(out.bytes);
}
auto decode(std::span<const uint8_t> bytes) -> message {
    if (bytes.empty() || bytes.size() > max_packet_bytes)
        throw std::invalid_argument("invalid protocol message length");
    reader     in{bytes};
    const auto kind   = in.integer(1);
    message    result = ready{};
    switch (kind) {
    case 0: {
        hello v;
        v.protocol = static_cast<uint32_t>(in.integer(4));
        v.build    = in.text();
        v.cells    = static_cast<uint32_t>(in.integer(4));
        if (v.protocol >= 5)
            for (auto& byte : v.credential)
                byte = static_cast<uint8_t>(in.integer(1));
        result = std::move(v);
        break;
    }
    case 1: {
        welcome v;
        v.player         = in.integer(8);
        v.seed           = in.integer(8);
        const auto flags = in.integer(1);
        if (flags > 7)
            throw std::invalid_argument("invalid player control mode flags");
        v.allowed_control_modes = {.spectator = bool(flags & 1), .piloting = bool(flags & 2), .rts = bool(flags & 4)};
        if (!v.player)
            throw std::invalid_argument("invalid server player");
        result = v;
        break;
    }
    case 2:
        break;
    case 3:
        result = rejected{in.text()};
        break;
    case 4: {
        terrain_system::authoritative_region v;
        v.revision = in.integer(8);
        v.tick     = in.integer(8);
        v.minimum  = in.vector();
        v.maximum  = in.vector();
        if (!valid_region(v))
            throw std::invalid_argument("invalid terrain region");
        result = v;
        break;
    }
    case 5:
        result = chunk_request{in.id()};
        break;
    case 6: {
        terrain_system::authoritative_chunk v;
        v.id                      = in.id();
        v.revision                = in.integer(8);
        v.value.m_version         = in.integer(8);
        v.value.m_source_revision = in.integer(8);
        const auto content        = in.integer(1);
        if (content > 2 || !v.value.m_version || (v.value.m_version >> 63))
            throw std::invalid_argument("invalid terrain snapshot");
        v.value.m_content = static_cast<terrain_system::chunk_content>(content);
        if (content == 2) {
            auto data = std::make_shared<terrain_system::chunk_surface_data>();
            for (auto& plane : data->signed_distance.data)
                for (auto& row : plane)
                    for (auto& x : row)
                        x = std::bit_cast<int16_t>(static_cast<uint16_t>(in.integer(2)));
            for (auto& plane : data->density.data)
                for (auto& row : plane)
                    for (auto& x : row)
                        x = static_cast<uint8_t>(in.integer(1));
            v.value.m_surface = std::move(data);
        }
        result = std::move(v);
        break;
    }
    case 7: {
        command_request v;
        v.sequence = in.integer(8);
        v.payload  = command(in);
        result     = std::move(v);
        break;
    }
    case 8: {
        receipt v;
        v.sequence     = in.integer(8);
        v.value.status = status(in);
        v.value.id     = in.integer(8);
        result         = v;
        break;
    }
    case 9: {
        command_result v{};
        v.id               = in.integer(8);
        v.player           = in.integer(8);
        v.request_sequence = in.integer(8);
        v.tick             = in.integer(8);
        v.status           = status(in);
        v.edit             = in.integer(8);
        const auto has     = in.integer(1);
        if (has > 1)
            throw std::invalid_argument("invalid extraction flag");
        if (has) {
            terrain_system::terrain_extraction_result e;
            e.edit_id                     = in.integer(8);
            e.estimated_removed_volume_m3 = in.real();
            e.sample_spacing_meters       = in.real();
            e.samples_inside_brush        = static_cast<uint32_t>(in.integer(4));
            if (!std::isfinite(e.estimated_removed_volume_m3) || !std::isfinite(e.sample_spacing_meters) || e.estimated_removed_volume_m3 < 0 || e.sample_spacing_meters <= 0)
                throw std::invalid_argument("invalid extraction result");
            v.extraction = e;
        }
        v.vessel = in.integer(8);
        result   = v;
        break;
    }
    case 10: {
        vessel_snapshot v;
        v.tick           = in.integer(8);
        v.time           = in.real();
        const auto count = in.integer(2);
        if (count > k_max_vessels)
            throw std::invalid_argument("too many vessels in snapshot");
        for (size_t i = 0; i < count; ++i) {
            vessel_state vessel;
            vessel.id               = in.integer(8);
            vessel.owner            = in.integer(8);
            vessel.position         = in.vector();
            vessel.rotation         = glm::quat{static_cast<float>(in.real()), static_cast<float>(in.real()), static_cast<float>(in.real()), static_cast<float>(in.real())};
            vessel.linear_velocity  = glm::vec3{in.vector()};
            vessel.angular_velocity = glm::vec3{in.vector()};
            vessel.layout_revision  = static_cast<uint32_t>(in.integer(4));
            v.vessels.push_back(vessel);
        }
        if (!valid_vessel_snapshot(v))
            throw std::invalid_argument("invalid vessel snapshot");
        result = std::move(v);
        break;
    }
    case 11: {
        vessel_layout layout;
        layout.vessel         = in.integer(8);
        layout.group.revision = static_cast<uint32_t>(in.integer(4));
        const auto count      = in.integer(2);
        if (!count || count > max_structure_parts)
            throw std::invalid_argument("invalid vessel part count");
        layout.group.parts.clear();
        for (size_t i = 0; i < count; ++i)
            layout.group.parts.push_back(read_part(in));
        if (!layout.vessel || !valid_structure(layout.group))
            throw std::invalid_argument("invalid vessel layout");
        result = std::move(layout);
        break;
    }
    default:
        throw std::invalid_argument("unknown protocol message");
    }
    if (in.cursor != bytes.size())
        throw std::invalid_argument("trailing protocol bytes");
    return result;
}
}
