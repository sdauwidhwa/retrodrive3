#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/game_data_note.hpp"
#include "pch.hpp"
#include <optional>
#include <variant>

using structure_part_id = uint32_t;
struct structure_part_definition;
using part_kind = catalog_index<structure_part_definition>;
template <>
auto catalog_size<structure_part_definition>() noexcept -> size_t;

// Each piece is a closed convex polyhedron with outward-wound faces, in part coordinates.
struct convex_piece {
    std::vector<glm::vec3>             vertices;
    std::vector<std::vector<unsigned>> faces;
};
// Where parts snap together. Hull ends meet face to face; a plug sits inside a port, flush with
// the wall, with the same outward normal.
enum class part_mount_kind : uint8_t { hull_end,
                                       port,
                                       plug,
                                       count };
struct part_mount {
    part_mount_kind kind{};
    glm::vec3       position{}, normal{}, up{};
};
constexpr auto game_data_notes(const part_mount*) {
    return std::array{
        game_data_note{"position", "m", ""                       },
        game_data_note{"normal",   "",  "Points out of the part."}
    };
}
// Floor and ceiling span the full width; the side walls stand between them.
struct corridor_section {
    float width{}, height{}, wall_thickness{};
};
constexpr auto game_data_notes(const corridor_section*) {
    return std::array{
        game_data_note{"width",          "m", ""},
        game_data_note{"height",         "m", ""},
        game_data_note{"wall_thickness", "m", ""},
    };
}
// Runs along z, centred on the part origin, open at both ends.
struct straight_corridor_shape {
    corridor_section section;
    float            length_minimum{}, length_maximum{};
};
constexpr auto game_data_notes(const straight_corridor_shape*) {
    return std::array{
        game_data_note{"length_minimum", "m", ""},
        game_data_note{"length_maximum", "m", ""},
    };
}
// Turns about the vertical axis; the part origin lies midway along the centre line.
struct bent_corridor_shape {
    corridor_section section;
    float            bend_radius{};
    float            angle_minimum{}, angle_maximum{};
};
constexpr auto game_data_notes(const bent_corridor_shape*) {
    return std::array{
        game_data_note{"bend_radius",   "m", "Of the centre line."},
        game_data_note{"angle_minimum", "°", ""                   },
        game_data_note{"angle_maximum", "°", ""                   },
    };
}
constexpr auto serial_tag(const straight_corridor_shape*) -> std::string_view { return "straight_corridor"; }
constexpr auto serial_tag(const bent_corridor_shape*) -> std::string_view { return "bent_corridor"; }
using part_shape_kind = std::variant<straight_corridor_shape, bent_corridor_shape>;
// A part either writes out its pieces or names a shape kind built into the engine, whose pieces and
// mounts follow the part's parameters (docs/construction.md#parametric-parts). Pieces taken from
// glTF meshes are planned; every consumer reads the resolved geometry.
struct part_shape {
    std::vector<convex_piece>      pieces;
    std::optional<part_shape_kind> kind;
};
constexpr auto game_data_notes(const part_shape*) {
    return std::array{
        game_data_note{"kind", "", "Leaves pieces and mounts to the engine."}
    };
}
// A part's resolved pieces and mounts.
struct part_geometry {
    std::vector<convex_piece> pieces;
    std::vector<part_mount>   mounts;
    float                     radius{}; // The farthest vertex from the part origin.
    float                     volume{};
};

// How a part is drawn until parts come with glTF materials.
struct part_appearance {
    glm::vec4 color{1};
    float     metalness{}, roughness{1};
};
constexpr auto game_data_notes(const part_appearance*) {
    return std::array{
        game_data_note{"color",     "", "Red, green, blue and opacity, 0 to 1."},
        game_data_note{"metalness", "", "0 to 1."                              },
        game_data_note{"roughness", "", "0 to 1."                              }
    };
}

// Pipes, cables and shafts (docs/pipes_and_cables.md). Pipes and shafts are solid; cables add mass only.
struct connection_kind_definition;
using connection_kind = catalog_index<connection_kind_definition>;
template <>
auto catalog_size<connection_kind_definition>() noexcept -> size_t;
enum class connection_form : uint8_t { pipe,
                                       cable,
                                       shaft,
                                       count };
enum class power_current : uint8_t { dc,
                                     ac,
                                     count };
// docs/simulation.md#power-plan. DC standards have no phases.
struct power_standard {
    power_current current{};
    float         voltage{};
    uint8_t       phases{};
    float         reach{};
};
constexpr auto game_data_notes(const power_standard*) {
    return std::array{
        game_data_note{"voltage", "V", ""                                                     },
        game_data_note{"phases",  "",  "AC only."                                             },
        game_data_note{"reach",   "m", "The longest cable path between two parts of one grid."}
    };
}
struct connection_kind_definition {
    std::string                   id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                   editor_name;                 // Renamable; never referenced.
    std::string                   engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                   name, category, description;
    connection_form               form{};
    float                         radius{}, bend_radius_minimum{}, length_maximum{};
    float                         linear_density{};
    part_appearance               appearance;
    std::optional<power_standard> power;
    std::optional<float>          joint_angle_maximum;
};
constexpr auto game_data_notes(const connection_kind_definition*) {
    return std::array{
        game_data_note{"category",            "",     "Groups the kind in the Parts panel."               },
        game_data_note{"radius",              "m",    ""                                                  },
        game_data_note{"bend_radius_minimum", "m",    "Zero for shafts."                                  },
        game_data_note{"length_maximum",      "m",    ""                                                  },
        game_data_note{"linear_density",      "kg/m", ""                                                  },
        game_data_note{"power",               "",     "Cables only."                                      },
        game_data_note{"joint_angle_maximum", "°",    "Shafts only; they don't bend between their joints."},
    };
}
auto compile_connection_kind_definition(const connection_kind_definition& definition) -> void;
auto connection_kind_definition_of(connection_kind kind) -> const connection_kind_definition&;

// Where a connection attaches, in part coordinates. A part's sockets of one kind without a port
// are joined inside it, so such a part passes connections through.
struct part_socket {
    glm::vec3                                     position{}, direction{};
    catalog_reference<connection_kind_definition> kind;
    std::string                                   port;
};
constexpr auto game_data_notes(const part_socket*) {
    return std::array{
        game_data_note{"position",  "m", ""                               },
        game_data_note{"direction", "",  "Points outward."                },
        game_data_note{"kind",      "",  "A connection kind ID."          },
        game_data_note{"port",      "",  "The part module port it serves."},
    };
}

struct thruster_module {
    glm::vec3 force{}, application_point{};
    bool      wz_operated{};
    bool      wz_air_breathing{};
};
constexpr auto game_data_notes(const thruster_module*) {
    return std::array{
        game_data_note{"force",             "N", ""                                                     },
        game_data_note{"application_point", "m", ""                                                     },
        game_data_note{"wz_operated",       "",  "Live only while a character is on the part's station."},
        game_data_note{"wz_air_breathing",  "",  "Thrust scales with air density."                      },
    };
}
struct station_module {
    glm::vec3 handle{};
};
constexpr auto game_data_notes(const station_module*) { return std::array{
    game_data_note{"handle", "m", "The handle a character operates."}
 }; }
// Shaft sockets with these ports turn together inside the part.
struct gearbox_port {
    std::string port;
    float       speed{};
};
constexpr auto game_data_notes(const gearbox_port*) { return std::array{
    game_data_note{"speed", "", "Relative to the other ports; negative turns the other way."}
 }; }
struct gearbox_module {
    std::vector<gearbox_port> ports;
};
struct core_drill_module {
    double reach{};
    float  seconds_per_unit{};
    float  rest_speed{};
    float  crate_reach{};
};
constexpr auto game_data_notes(const core_drill_module*) {
    return std::array{
        game_data_note{"reach",            "m",   "From the drill to a core's surface."              },
        game_data_note{"seconds_per_unit", "s",   ""                                                 },
        game_data_note{"rest_speed",       "m/s", "The vessel drills only below this speed."         },
        game_data_note{"crate_reach",      "m",   "From the drill to the centre of a crate it fills."},
    };
}
constexpr auto serial_tag(const thruster_module*) -> std::string_view { return "thruster"; }
constexpr auto serial_tag(const station_module*) -> std::string_view { return "station"; }
constexpr auto serial_tag(const core_drill_module*) -> std::string_view { return "core_drill"; }
constexpr auto serial_tag(const gearbox_module*) -> std::string_view { return "gearbox"; }
using part_module = std::variant<thruster_module, station_module, core_drill_module, gearbox_module>;

struct structure_part_definition {
    std::string                          id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                          editor_name;                 // Renamable; never referenced.
    std::string                          engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                          name, category, description;
    float                                density{};
    part_shape                           shape;
    part_appearance                      appearance;
    std::vector<part_mount>              mounts;
    std::vector<part_socket>             sockets;
    std::vector<part_module>             modules;
    std::shared_ptr<const part_geometry> geometry; // Compiled, for records without a shape kind.
};
constexpr auto serial_skip(const structure_part_definition*) { return std::array<std::string_view, 1>{"geometry"}; }
constexpr auto game_data_notes(const structure_part_definition*) {
    return std::array{
        game_data_note{"category", "",      "Groups the part in the Parts panel."},
        game_data_note{"density",  "kg/m³", "Of the part's pieces."              }
    };
}
template <class Module>
auto find_module(const structure_part_definition& definition) -> const Module* {
    for (const auto& module : definition.modules)
        if (const auto* p_module = std::get_if<Module>(&module))
            return p_module;
    return nullptr;
}
// Checks the record and fills its compiled fields; throws std::runtime_error naming the problem.
auto compile_part_definition(structure_part_definition& definition) -> void;
auto part_definition(part_kind kind) -> const structure_part_definition&;

// One float per parameter of the part's shape kind, in this order.
struct part_parameter {
    std::string_view name, unit;
    float            minimum{}, maximum{}, increment{};
};
auto part_parameters(part_kind kind) -> std::vector<part_parameter>;
auto minimum_part_parameters(part_kind kind) -> std::vector<float>;

struct structure_part {
    structure_part_id  id{}, welded_to{};
    part_kind          kind{};
    glm::vec3          position{};
    glm::quat          rotation{1, 0, 0, 0};
    std::vector<float> parameters; // Finite, within the kind's ranges, never −0.
};

auto part_geometry_of(part_kind kind, std::span<const float> parameters) -> std::shared_ptr<const part_geometry>;
auto part_geometry_of(const structure_part& part) -> std::shared_ptr<const part_geometry>;
auto part_mass(const structure_part& part) -> float;
struct structure_socket {
    structure_part_id part{};
    uint16_t          socket{}; // Index into the part's sockets.
    auto              operator<=>(const structure_socket&) const = default;
};
struct structure_connection {
    std::array<structure_socket, 2> ends;
    auto                            operator==(const structure_connection&) const -> bool = default;
};
struct structure_rigid_group {
    uint32_t                          revision{1};
    std::vector<structure_part>       parts{{.id = 1}}; // Root followed by welded children in creation order.
    std::vector<structure_connection> connections;      // At most one per socket, between sockets of one kind on different parts.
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
// The candidate's kind, parameters and rotation are kept.
auto place_on_surface(const structure_hit& hit, const structure_part& candidate, bool center) -> structure_part;
// Snaps a part to the compatible mount nearest the view ray, up to just behind the first surface
// hit. The twist of the candidate's rotation about its own mount normal picks one of four quarter turns.
auto snap_to_mount(const structure_rigid_group& group, glm::vec3 origin, glm::vec3 unit_direction, float reach, const structure_part& candidate) -> std::optional<structure_part>;
auto wz_requires_mount(part_kind kind) -> bool;

struct structure_socket_pose {
    glm::vec3       position{}, direction{}; // In structure coordinates.
    connection_kind kind;
    bool            wz_port{};
};
auto find_socket(const structure_rigid_group& group, structure_socket socket) -> std::optional<structure_socket_pose>;
auto socket_taken(const structure_rigid_group& group, structure_socket socket) -> bool;
// The curve's centre line from the first end to the second, in structure coordinates. It leaves
// each socket along its direction.
auto connection_curve(const structure_rigid_group& group, const structure_connection& connection) -> std::vector<glm::vec3>;
auto connection_kind_of(const structure_rigid_group& group, const structure_connection& connection) -> connection_kind;
// Cables only; pipes weigh in through the vessel's collision shape.
auto cable_mass(const structure_rigid_group& group) -> float;
enum class connection_problem : uint8_t { none,
                                          unknown_socket,
                                          socket_taken,
                                          same_part,
                                          different_kinds,
                                          too_many,
                                          too_long,
                                          too_tight,
                                          too_steep,
                                          blocked,
                                          beyond_reach,
                                          count };
// The building rules of docs/pipes_and_cables.md for a connection not yet in the group.
auto check_connection(const structure_rigid_group& group, const structure_connection& candidate, size_t connection_limit) -> connection_problem;
auto connection_problem_text(connection_problem problem) -> std::string_view;
// The nearest free socket of the kind within snap distance of the ray, not behind the first surface hit.
auto pick_socket(const structure_rigid_group& group, connection_kind kind, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<structure_socket>;
// The nearest connection of the kind on the ray, by index, and its distance.
auto pick_connection(const structure_rigid_group& group, connection_kind kind, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<std::pair<size_t, float>>;
// The station handle of a part, in structure coordinates.
auto station_position(const structure_part& part) -> std::optional<glm::vec3>;
