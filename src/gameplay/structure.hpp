#pragma once
#include "pch.hpp"

using structure_part_id = uint32_t;
// Append only: saves and the wire store the number.
enum class part_kind : uint8_t { frame            = 0,
                                 main_engine      = 1,
                                 hull_section     = 2,
                                 hull_bulkhead    = 3,
                                 port_cover       = 4,
                                 propeller_engine = 5,
                                 control_surface  = 6,
                                 burner           = 7,
                                 gas_envelope     = 8,
                                 core_drill       = 9,
                                 count };
constexpr size_t max_structure_parts = 64;

// Each piece is a closed convex polyhedron with outward-wound faces, in part coordinates.
struct convex_piece {
    std::vector<glm::vec3>             vertices;
    std::vector<std::vector<unsigned>> faces;
};
// Where parts snap together. Hull ends meet face to face; a plug sits inside a port, flush with
// the wall, with the same outward normal.
enum class part_mount_kind : uint8_t { hull_end,
                                       port,
                                       plug };
struct part_mount {
    part_mount_kind kind{};
    glm::vec3       position{}, normal{}, up{};
};
struct structure_part_definition {
    std::string_view          name, category;
    std::vector<convex_piece> pieces;
    float                     density;
    glm::vec3                 thrust{}, application_point{}; // Newtons, metres in part coordinates
    std::vector<part_mount>   mounts;
    std::optional<glm::vec3>  station;                       // The handle a character operates, in part coordinates.
    bool                      wz_operated{};                 // Live only while a character is on its station.
    bool                      wz_air_breathing{};            // Thrust scales with air density.
};
auto part_definition(part_kind kind) -> const structure_part_definition&;
auto part_mass(part_kind kind) -> float;

struct structure_part {
    structure_part_id id{}, welded_to{};
    part_kind         kind{};
    glm::vec3         position{};
    glm::quat         rotation{1, 0, 0, 0};
};
struct structure_rigid_group {
    uint32_t                    revision{1};
    std::vector<structure_part> parts{{.id = 1}}; // Root followed by welded children in creation order.
};
auto        valid_part_pose(const structure_part& part) -> bool;
auto        valid_structure(const structure_rigid_group& group) -> bool;
inline auto serial_valid(const structure_rigid_group& group) -> bool { return valid_structure(group); }
auto        structure_radius(const structure_rigid_group& group) -> float;
// Axis-aligned bounds of every part piece, in structure coordinates.
auto        structure_bounds(const structure_rigid_group& group) -> std::pair<glm::vec3, glm::vec3>;
auto        overlaps_structure(const structure_part& part, glm::dvec3 origin, glm::quat rotation, const structure_rigid_group& other, glm::dvec3 other_origin, glm::quat other_rotation) -> bool;
auto        can_weld(const structure_rigid_group& group, const structure_part& candidate) -> bool;

struct structure_hit {
    structure_part_id part{};
    float             distance{};
    glm::vec3         point{}, normal{}, face_center{};
};
auto pick_structure(const structure_rigid_group& group, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<structure_hit>;
auto place_on_surface(const structure_hit& hit, part_kind kind, glm::quat rotation, bool center) -> structure_part;
// Snaps a part to the compatible mount nearest the view ray, up to just behind the first surface
// hit. The twist of rotation about the part's own mount normal picks one of four quarter turns.
auto snap_to_mount(const structure_rigid_group& group, glm::vec3 origin, glm::vec3 unit_direction, float reach, part_kind kind, glm::quat rotation) -> std::optional<structure_part>;
auto wz_requires_mount(part_kind kind) -> bool;
// The station handle of a part, in structure coordinates.
auto station_position(const structure_part& part) -> std::optional<glm::vec3>;
