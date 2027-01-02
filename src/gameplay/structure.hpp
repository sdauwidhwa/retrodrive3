#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/game_data_note.hpp"
#include "gameplay/inventory.hpp"
#include "gameplay/tree.hpp"
#include "pch.hpp"
#include <optional>
#include <variant>

using structure_part_id = uint32_t;
struct structure_part_definition;
using part_kind = catalog_index<structure_part_definition>;
template <>
auto catalog_size<structure_part_definition>() noexcept -> size_t;
struct seat_kind_definition;
using seat_kind = catalog_index<seat_kind_definition>;
template <>
auto catalog_size<seat_kind_definition>() noexcept -> size_t;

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
// Two halves along z either side of a vertical hinge at the part origin; the second half turns by
// the angle, positive about +y. Unless built rigid, a motor holds the angle a character on its
// seat sets.
struct hinged_corridor_shape {
    corridor_section section;
    float            half_length{};
    float            angle_minimum{}, angle_maximum{};
    float            motor_torque{};
};
constexpr auto game_data_notes(const hinged_corridor_shape*) {
    return std::array{
        game_data_note{"half_length",   "m",   ""                                   },
        game_data_note{"angle_minimum", "°",   ""                                   },
        game_data_note{"angle_maximum", "°",   "At most 180° above the minimum."    },
        game_data_note{"motor_torque",  "N·m", "The most the hinge's motor applies."},
    };
}
// A solid cube centred on the part origin, its edge the part's parameter.
struct cube_shape {
    float edge_minimum{}, edge_maximum{};
};
constexpr auto game_data_notes(const cube_shape*) {
    return std::array{
        game_data_note{"edge_minimum", "m", "More than 0.02."},
        game_data_note{"edge_maximum", "m", ""               },
    };
}
// A solid twelve-sided cylinder from the part origin up +Y; its parameters are the length and radius.
struct cylinder_shape {
    float length_minimum{}, length_maximum{}, radius_minimum{}, radius_maximum{};
};
constexpr auto game_data_notes(const cylinder_shape*) {
    return std::array{
        game_data_note{"length_minimum", "m", "More than 0.02."},
        game_data_note{"length_maximum", "m", ""               },
        game_data_note{"radius_minimum", "m", "More than 0.02."},
        game_data_note{"radius_maximum", "m", ""               },
    };
}
// A tree crown from the part origin up +Y, drawn as trees are drawn: a cone, or a round body widest
// a quarter of the way up. Its parameters are the height and radius.
struct crown_shape {
    tree_canopy_shape canopy{tree_canopy_shape::round};
    float             height_minimum{}, height_maximum{}, radius_minimum{}, radius_maximum{};
};
constexpr auto game_data_notes(const crown_shape*) {
    return std::array{
        game_data_note{"height_minimum", "m", "More than 0.02."},
        game_data_note{"height_maximum", "m", ""               },
        game_data_note{"radius_minimum", "m", "More than 0.02."},
        game_data_note{"radius_maximum", "m", ""               },
    };
}
constexpr auto serial_tag(const straight_corridor_shape*) -> std::string_view { return "straight_corridor"; }
constexpr auto serial_tag(const bent_corridor_shape*) -> std::string_view { return "bent_corridor"; }
constexpr auto serial_tag(const hinged_corridor_shape*) -> std::string_view { return "hinged_corridor"; }
constexpr auto serial_tag(const cube_shape*) -> std::string_view { return "cube"; }
constexpr auto serial_tag(const cylinder_shape*) -> std::string_view { return "cylinder"; }
constexpr auto serial_tag(const crown_shape*) -> std::string_view { return "crown"; }
using part_shape_kind = std::variant<straight_corridor_shape, bent_corridor_shape, hinged_corridor_shape, cube_shape, cylinder_shape, crown_shape>;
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
// In part coordinates, at the angle the part was built with. Angles are in degrees.
struct part_hinge {
    glm::vec3 point{}, axis{};
    float     angle{}, minimum{}, maximum{}, motor_torque{};
};
// An enclosed space that carries what is inside it, as a box in part coordinates. Its local -Y
// is down; docs/simulation.md#carry.
struct compartment_box {
    glm::vec3 center{}, half_extents{};
    glm::quat rotation{1, 0, 0, 0};
    uint8_t   segment{};
};
// A part's resolved pieces and mounts. A part is one rigid segment, or two either side of a hinge.
struct part_geometry {
    std::vector<convex_piece>    pieces;
    std::vector<part_mount>      mounts;
    std::vector<compartment_box> compartments;
    std::vector<uint8_t>         piece_segments, mount_segments; // The segment of each piece and mount.
    std::optional<part_hinge>    hinge;
    float                        radius{};                       // The farthest vertex from the part origin.
    float                        volume{};
    std::array<float, 2>         segment_volumes{};
    std::array<glm::vec3, 2>     segment_centroids{};
    glm::vec3                    bounds_minimum{}, bounds_maximum{}; // Of the pieces, as built.
    auto                         segments() const -> uint8_t { return hinge ? 2 : 1; }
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
    std::optional<float>          torque_rating;
};
constexpr auto game_data_notes(const connection_kind_definition*) {
    return std::array{
        game_data_note{"category",            "",     "Groups the kind in the Build window."                  },
        game_data_note{"radius",              "m",    ""                                                      },
        game_data_note{"bend_radius_minimum", "m",    "Zero for shafts."                                      },
        game_data_note{"length_maximum",      "m",    ""                                                      },
        game_data_note{"linear_density",      "kg/m", ""                                                      },
        game_data_note{"power",               "",     "Cables only."                                          },
        game_data_note{"joint_angle_maximum", "°",    "Shafts only; they don't bend between their joints."    },
        game_data_note{"torque_rating",       "N·m",  "Shafts only; above it a shaft wears and at last snaps."},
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
    float     zero_thrust_airspeed{};
};
constexpr auto game_data_notes(const thruster_module*) {
    return std::array{
        game_data_note{"force",                "N",   ""                                                                                                                       },
        game_data_note{"application_point",    "m",   ""                                                                                                                       },
        game_data_note{"wz_operated",          "",    "Live only while a character is on one of the part's seats."                                                             },
        game_data_note{"wz_air_breathing",     "",    "Thrust scales with air density."                                                                                        },
        game_data_note{"zero_thrust_airspeed", "m/s", "Thrust falls linearly with airspeed along the thrust to none at this speed, as a propeller's does; 0 keeps it constant."},
    };
}
// See docs/flight.md#seats.
inline constexpr size_t k_seat_axes    = 4;
inline constexpr size_t k_seat_buttons = 4;
// What a seated character's player feeds the generic seat slots; bit i of buttons is button i.
struct seat_input_values {
    std::array<float, k_seat_axes> axes{}; // Each -1..1.
    uint8_t                        buttons{};
    auto                           operator==(const seat_input_values&) const -> bool = default;
};
// A positive axis turns the hinge's target towards its minimum.
struct seat_behaviour_turn_hinge {
    uint8_t axis{};
    float   degrees_per_second{};
};
constexpr auto game_data_notes(const seat_behaviour_turn_hinge*) {
    return std::array{
        game_data_note{"axis",               "",    "Into the seat kind's axes."},
        game_data_note{"degrees_per_second", "°/s", "At full deflection."       },
    };
}
constexpr auto serial_tag(const seat_behaviour_turn_hinge*) -> std::string_view { return "turn_hinge"; }
// See docs/flight.md#vessel-commands.
enum class vessel_command_axis : uint8_t { pitch,
                                           yaw,
                                           roll,
                                           throttle,
                                           buoyancy };
struct seat_vessel_command {
    vessel_command_axis command{};
    uint8_t             axis{};
};
constexpr auto game_data_notes(const seat_vessel_command*) {
    return std::array{
        game_data_note{"axis", "", "Into the seat kind's axes."},
    };
}
// Momentary commands take the axis; maintained ones move by it.
struct seat_behaviour_command_vessel {
    std::vector<seat_vessel_command> commands;
    float                            maintained_per_second{};
};
constexpr auto game_data_notes(const seat_behaviour_command_vessel*) {
    return std::array{
        game_data_note{"maintained_per_second", "1/s", "How fast throttle and buoyancy move at full deflection, from 0 to 1."},
    };
}
constexpr auto serial_tag(const seat_behaviour_command_vessel*) -> std::string_view { return "command_vessel"; }
// The part's hand crank pushes by the axis, forward while positive.
struct seat_behaviour_turn_crank {
    uint8_t axis{};
};
constexpr auto game_data_notes(const seat_behaviour_turn_crank*) {
    return std::array{
        game_data_note{"axis", "", "Into the seat kind's axes."},
    };
}
constexpr auto serial_tag(const seat_behaviour_turn_crank*) -> std::string_view { return "turn_crank"; }
using seat_behaviour = std::variant<seat_behaviour_turn_hinge, seat_behaviour_command_vessel, seat_behaviour_turn_crank>;
struct seat_kind_definition {
    std::string                 id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                 editor_name;                 // Renamable; never referenced.
    std::string                 engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                 name;
    std::vector<std::string>    axes;
    std::vector<std::string>    buttons;
    std::vector<seat_behaviour> behaviours;
};
constexpr auto game_data_notes(const seat_kind_definition*) {
    return std::array{
        game_data_note{"axes",       "", "Names of seat axis 1 to 4, which the seated player's keys feed."  },
        game_data_note{"buttons",    "", "Names of seat button 1 to 4, which the seated player's keys feed."},
        game_data_note{"behaviours", "", "Built into the engine; run while the seat is operated."           },
    };
}
struct part_seat {
    glm::vec3                               handle{};
    catalog_reference<seat_kind_definition> kind;
};
constexpr auto game_data_notes(const part_seat*) { return std::array{
    game_data_note{"handle", "m", "The handle the seated character operates."},
    game_data_note{"kind",   "",  "A seat kind ID."                          }
 }; }
struct seat_module {
    std::vector<part_seat> seats;
};
constexpr auto game_data_notes(const seat_module*) { return std::array{
    game_data_note{"seats", "", "One character each."}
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
    float                     torque_rating{};
};
constexpr auto game_data_notes(const gearbox_module*) { return std::array{
    game_data_note{"torque_rating", "N·m", "At its most loaded port; above it the gearbox wears and at last breaks."}
 }; }
// For parts with written-out pieces; shape kinds make their own.
struct part_compartment {
    glm::vec3 center{}, half_extents{};
};
constexpr auto game_data_notes(const part_compartment*) {
    return std::array{
        game_data_note{"center",       "m", "In part coordinates; the part's -Y is down."},
        game_data_note{"half_extents", "m", ""                                           },
    };
}
struct compartment_module {
    std::vector<part_compartment> compartments;
};
// Holds its body still in the world, making its vessel a building; docs/construction.md.
struct foundation_module {};
// Pieces drawn in place of the part's own while it holds anything and at least fill of its
// capacity; the last step reached is drawn. Drawing only: collision and mass keep the part's pieces,
// and what is stored is never drawn (docs/furniture.md#fill-steps).
struct container_fill_step {
    float                     fill{};
    std::vector<convex_piece> pieces;
};
constexpr auto game_data_notes(const container_fill_step*) {
    return std::array{
        game_data_note{"fill", "", "Fraction of the capacity, from 0 for anything stored; steps rise."},
    };
}
// Storage: the part's inventories, held beside the vessel's layout (docs/furniture.md#storage).
struct gameplay_container_module {
    std::vector<inventory_definition> inventories;
    std::vector<container_fill_step>  fill_steps;
};
// The fill step to draw for what the part holds, if any.
auto container_fill_step_of(const gameplay_container_module& storage, std::span<const inventory_instance> held) -> std::optional<size_t>;
// An axe destroys the part into items once its strokes have done work_per_cubic_metre times the
// part's volume; each item's count is its per_cubic_metre times the volume, rounded down
// (docs/natural_resources.md#felling-and-cutting-up).
struct chopped_yield {
    catalog_reference<item_definition> item;
    float                              per_cubic_metre{};
};
struct choppable_module {
    float                      work_per_cubic_metre{};
    std::vector<chopped_yield> yields;
};
// How the part is stored as an item; without it, as a general item (docs/construction.md#assembled-parts).
struct part_item_module {
    item_category category{item_category::general};
};
struct core_drill_module {
    double reach{};
    float  seconds_per_unit{};
    float  rest_speed{};
    float  storage_reach{};
};
constexpr auto game_data_notes(const core_drill_module*) {
    return std::array{
        game_data_note{"reach",            "m",   "From the drill to a core's surface."                           },
        game_data_note{"seconds_per_unit", "s",   ""                                                              },
        game_data_note{"rest_speed",       "m/s", "The vessel drills only below this speed."                      },
        game_data_note{"storage_reach",    "m",   "From the drill to the centre of a part whose storage it fills."},
    };
}
// Holds a lifting gas whose temperature the vessel keeps, one for all its envelopes; see
// docs/flight.md#buoyancy.
struct lifting_gas_envelope_module {
    float gas_molar_mass{};
    float gas_specific_heat{};
    float cooling_seconds{};
    float maximum_temperature{};
    float lift_multiplier{};
};
constexpr auto game_data_notes(const lifting_gas_envelope_module*) {
    return std::array{
        game_data_note{"gas_molar_mass",      "kg/mol",   "0.02897 for hot air, as the air around it; 0.004 for helium."                             },
        game_data_note{"gas_specific_heat",   "J/(kg·K)", "At constant pressure."                                                                    },
        game_data_note{"cooling_seconds",     "s",        "Time constant of the gas cooling toward the air around it."                               },
        game_data_note{"maximum_temperature", "K",        "Burners heat the gas no further."                                                         },
        game_data_note{"lift_multiplier",     "",         "Scales the lift of the displaced air over the gas, in the players' favour: 1 is physical."},
    };
}
// Heats the vessel's envelope gas in proportion to the buoyancy command while its seat is manned.
struct burner_module {
    float heat_power{};
};
constexpr auto game_data_notes(const burner_module*) {
    return std::array{
        game_data_note{"heat_power", "W", "At full buoyancy command."},
    };
}
// A flat plate turned about its hinge by the vessel command its placement answers; see
// docs/flight.md#control-surfaces.
struct control_surface_module {
    glm::vec3 center{}, normal{}, hinge_axis{};
    float     area{};
    float     maximum_deflection{};
    float     normal_force_coefficient{};
};
constexpr auto game_data_notes(const control_surface_module*) {
    return std::array{
        game_data_note{"center",                   "m",  "Where the plate's force acts."                                                                           },
        game_data_note{"normal",                   "",   "Of the plate, undeflected."                                                                              },
        game_data_note{"hinge_axis",               "",   "The plate turns about it."                                                                               },
        game_data_note{"area",                     "m²", ""                                                                                                        },
        game_data_note{"maximum_deflection",       "°",  "At a full command."                                                                                      },
        game_data_note{"normal_force_coefficient", "",   "The force across the plate is this times the dynamic pressure, area and the sine of the angle of attack."},
    };
}
constexpr auto serial_tag(const thruster_module*) -> std::string_view { return "thruster"; }
constexpr auto serial_tag(const control_surface_module*) -> std::string_view { return "control_surface"; }
constexpr auto serial_tag(const lifting_gas_envelope_module*) -> std::string_view { return "lifting_gas_envelope"; }
constexpr auto serial_tag(const burner_module*) -> std::string_view { return "burner"; }
constexpr auto serial_tag(const seat_module*) -> std::string_view { return "seat"; }
constexpr auto serial_tag(const core_drill_module*) -> std::string_view { return "core_drill"; }
constexpr auto serial_tag(const gearbox_module*) -> std::string_view { return "gearbox"; }
constexpr auto serial_tag(const compartment_module*) -> std::string_view { return "compartment"; }
constexpr auto serial_tag(const foundation_module*) -> std::string_view { return "foundation"; }
constexpr auto serial_tag(const gameplay_container_module*) -> std::string_view { return "gameplay_container"; }
constexpr auto serial_tag(const part_item_module*) -> std::string_view { return "part_item"; }
constexpr auto serial_tag(const choppable_module*) -> std::string_view { return "choppable"; }
// Shaft parts (docs/simulation.md#shafts-and-wheels-plan). A part's rotor is its shaft sockets
// without a port, which turn together; its speed is about the first one's outward direction.
struct hand_crank_module {
    float inertia{};
    float stall_torque{};
    float free_speed{};
};
constexpr auto game_data_notes(const hand_crank_module*) {
    return std::array{
        game_data_note{"inertia",      "kg·m²", "Of the rotor."                                                           },
        game_data_note{"stall_torque", "N·m",   "What the character on its seat pushes with while the rotor stands still."},
        game_data_note{"free_speed",   "rad/s", "The push falls to nothing at this speed."                                },
    };
}
struct flywheel_module {
    float inertia{};
    float drag{};
};
constexpr auto game_data_notes(const flywheel_module*) {
    return std::array{
        game_data_note{"inertia", "kg·m²", "Of the rotor."                         },
        game_data_note{"drag",    "N·m·s", "Torque against its turning, per rad/s."},
    };
}
// Wound by turning its rotor, it pushes back by its stiffness times the angle wound.
struct torsion_spring_module {
    float inertia{};
    float stiffness{};
    float torque_rating{};
};
constexpr auto game_data_notes(const torsion_spring_module*) {
    return std::array{
        game_data_note{"inertia",       "kg·m²",   "Of the rotor."                                       },
        game_data_note{"stiffness",     "N·m/rad", "Torque per radian wound."                            },
        game_data_note{"torque_rating", "N·m",     "Wound past this torque, it wears and at last breaks."},
    };
}
// A propeller, or a windmill where the wind drives it (docs/simulation.md#wind): in still air its
// thrust and drag torque grow with the square of its rotor's speed.
struct shaft_propeller_module {
    float                     inertia{};
    float                     radius{};
    float                     pitch{};
    float                     thrust_coefficient{};
    float                     torque_coefficient{};
    glm::vec3                 thrust_direction{}, application_point{};
    glm::vec3                 head_axis{};
    // Drawn only: the solid shape stands still.
    std::vector<convex_piece> head_pieces, rotor_pieces;
};
constexpr auto game_data_notes(const shaft_propeller_module*) {
    return std::array{
        game_data_note{"inertia",            "kg·m²",       "Of the rotor."                                                                                                                         },
        game_data_note{"radius",             "m",           "Of the rotor."                                                                                                                         },
        game_data_note{"pitch",              "m/rad",       "How far it screws through the air per radian without pushing."                                                                         },
        game_data_note{"thrust_coefficient", "N·s²/rad²",   "Thrust over the rotor's speed squared, in still sea level air."                                                                        },
        game_data_note{"torque_coefficient", "N·m·s²/rad²", "Drag torque over the rotor's speed squared, in still sea level air."                                                                   },
        game_data_note{"thrust_direction",   "",            "Unit; thrust goes this way while the rotor turns forward."                                                                             },
        game_data_note{"application_point",  "m",           ""                                                                                                                                      },
        game_data_note{"head_axis",          "",            "Unit, through the part's origin and square to thrust_direction: the head turns about it to face the oncoming air. Zero keeps it fixed."},
        game_data_note{"head_pieces",        "m",           "Drawn turning with the head."                                                                                                          },
        game_data_note{"rotor_pieces",       "m",           "Drawn turning with the head and, about thrust_direction through application_point, with the shaft."                                    },
    };
}
struct propeller_load {
    float drive{};   // Torque the airflow gives the rotor.
    float damping{}; // Torque against its turning, per rad/s.
    float thrust{};  // Along thrust_direction.
};
// How the head stands in the part, the airflow given in the part's frame.
auto propeller_head(const shaft_propeller_module& propeller, glm::vec3 airflow) -> glm::quat;
// At a rotor speed, moving along thrust_direction through air of a density relative to sea level's.
auto propeller_load_of(const shaft_propeller_module& propeller, float speed, float advance, float density) -> propeller_load;
// Digs the nearest finite deposit within reach into the part's inventory while its shaft turns
// (docs/natural_resources.md#extraction).
struct excavator_module {
    float reach{};
    float work_per_unit{};
    float inertia{};
    float drag{};
    float load{};
};
constexpr auto game_data_notes(const excavator_module*) {
    return std::array{
        game_data_note{"reach",         "m",     "From the part to a deposit's surface."                                                         },
        game_data_note{"work_per_unit", "J",     "What its shaft must do to dig one unit."                                                       },
        game_data_note{"inertia",       "kg·m²", "Of the rotor."                                                                                 },
        game_data_note{"drag",          "N·m·s", "Torque against its turning, per rad/s, digging or not."                                        },
        game_data_note{"load",          "N·m·s", "Further torque while it digs, per rad/s; the power it takes, load × speed², goes into digging."},
    };
}
constexpr auto serial_tag(const excavator_module*) -> std::string_view { return "excavator"; }
// Runs the recipes of its crafting environment for the character on its seat, taking from the part's
// first inventory, the staging inventory, into its second (docs/crafting.md#powered-machines).
struct crafting_machine_module {
    catalog_reference<crafting_environment_definition> environment;
    float                                              inertia{};
    float                                              drag{};
    float                                              load{};
};
constexpr auto game_data_notes(const crafting_machine_module*) {
    return std::array{
        game_data_note{"environment", "",      "Of the recipes it runs."                                                                            },
        game_data_note{"inertia",     "kg·m²", "Of the rotor."                                                                                      },
        game_data_note{"drag",        "N·m·s", "Torque against its turning, per rad/s, working or not."                                             },
        game_data_note{"load",        "N·m·s", "Further torque while it works, per rad/s; the power it takes, load × speed², is work on the recipe."},
    };
}
constexpr auto serial_tag(const crafting_machine_module*) -> std::string_view { return "crafting_machine"; }
constexpr auto serial_tag(const hand_crank_module*) -> std::string_view { return "hand_crank"; }
constexpr auto serial_tag(const flywheel_module*) -> std::string_view { return "flywheel"; }
constexpr auto serial_tag(const torsion_spring_module*) -> std::string_view { return "torsion_spring"; }
constexpr auto serial_tag(const shaft_propeller_module*) -> std::string_view { return "shaft_propeller"; }
using part_module = std::variant<thruster_module, seat_module, core_drill_module, gearbox_module, compartment_module, foundation_module, gameplay_container_module, lifting_gas_envelope_module, burner_module, control_surface_module, crafting_environment_module, part_item_module, choppable_module, hand_crank_module, flywheel_module, torsion_spring_module, shaft_propeller_module, crafting_machine_module, excavator_module>;

struct structure_part_definition {
    std::string                          id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                          editor_name;                 // Renamable; never referenced.
    std::string                          engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                          name, category, description;
    float                                density{};
    float                                drag_coefficient{};
    float                                impact_rating{};
    part_shape                           shape;
    part_appearance                      appearance;
    std::vector<part_mount>              mounts;
    std::vector<part_socket>             sockets;
    std::vector<part_module>             modules;
    material_use                         use{};
    std::shared_ptr<const part_geometry> geometry; // Compiled, for records without a shape kind.
};
constexpr auto serial_skip(const structure_part_definition*) { return std::array<std::string_view, 1>{"geometry"}; }
constexpr auto game_data_notes(const structure_part_definition*) {
    return std::array{
        game_data_note{"category",         "",      "Groups the part in the Build window; empty keeps it out."                                                                  },
        game_data_note{"density",          "kg/m³", "Of the part's pieces."                                                                                                     },
        game_data_note{"drag_coefficient", "",      "Of the area its bounding box shows the airflow; docs/flight.md#drag. Parts inside a hull drag too."                        },
        game_data_note{"impact_rating",    "m/s",   "A hit faster than this along the contact damages the part, and one twice as fast destroys it; 0 takes no damage from hits."},
        game_data_note{"use",              "",      "Parts made of metal get qualities from it, mostly as machines; none has no qualities."                                     }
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
// The inventories of a part's gameplay container module; none without one.
auto part_inventory_definitions(part_kind kind) -> std::span<const inventory_definition>;
// Whether crafting, building and extraction may use the part's storage: a crafting machine's holds
// what was chosen for it.
auto wz_shared_storage(part_kind kind) -> bool;

// One float per parameter of the part's shape kind, in this order.
struct part_parameter {
    std::string_view name, unit;
    float            minimum{}, maximum{}, increment{};
};
auto part_parameters(part_kind kind) -> std::vector<part_parameter>;
auto minimum_part_parameters(part_kind kind) -> std::vector<float>;

// Positions and rotations are as built: where each part sits with every hinge at the angle it was
// built with. A body's pose maps them to the world (docs/construction.md#bodies-and-joints).
struct structure_part {
    structure_part_id  id{};
    part_kind          kind{};
    glm::vec3          position{};
    glm::quat          rotation{1, 0, 0, 0};
    std::vector<float> parameters; // Finite, within the kind's ranges, never −0.
    bool               wz_rigid{}; // Hinged parts only: built not to turn.
    float              damage{};   // The fraction destroyed, from 0 below 1; chopping adds to it.
    item_material      material;   // Given by the authority when it is built.
};

auto part_geometry_of(part_kind kind, std::span<const float> parameters) -> std::shared_ptr<const part_geometry>;
auto part_geometry_of(const structure_part& part) -> std::shared_ptr<const part_geometry>;
auto part_density(const structure_part& part) -> float;
auto part_mass(const structure_part& part) -> float;
struct structure_socket {
    structure_part_id part{};
    uint16_t          socket{}; // Index into the part's sockets.
    auto              operator<=>(const structure_socket&) const = default;
};
struct structure_connection {
    std::array<structure_socket, 2> ends;
    float                           damage{}; // The fraction worn, from 0 below 1; only shafts wear, by torque.
    auto                            operator==(const structure_connection&) const -> bool = default;
};
struct structure_segment {
    structure_part_id part{};
    uint8_t           segment{};
    auto              operator<=>(const structure_segment&) const = default;
};
// Recorded for every segment a part touched when it was welded; the first end is on the later part.
struct structure_weld {
    std::array<structure_segment, 2> ends;
    auto                             operator<=>(const structure_weld&) const = default;
};
// Every part reaches every other through welds and hinges; welds may form loops. The authority
// keeps the origin at body 0's centre of mass.
struct structure_layout {
    uint32_t                          revision{1};
    std::vector<structure_part>       parts;       // In creation order.
    std::vector<structure_weld>       welds;
    std::vector<structure_connection> connections; // At most one per socket, between sockets of one kind on different parts.
};
// Bodies are the sets of segments that welds join, also across the segments of a part unless it
// is a hinged part not built rigid. Body 0 is the heaviest by its parts, ties going to the one
// with the lowest part; the others follow by their first segment.
struct structure_body_map {
    std::vector<structure_segment> v_segments; // Every segment, in order.
    std::vector<uint32_t>          v_bodies;   // The body of each segment.
    std::vector<bool>              v_fixed;    // Per body: whether it holds a foundation.
    uint32_t                       count{};
    auto                           body_of(structure_segment segment) const -> uint32_t;
    auto                           body_of(structure_part_id part) const -> uint32_t { return body_of({part, 0}); }
};
auto map_structure_bodies(const structure_layout& layout) -> structure_body_map;
// Hinged parts whose segments lie in different bodies.
auto turning_hinges(const structure_layout& layout, const structure_body_map& bodies) -> std::vector<structure_part_id>;
// Maps a body's as-built coordinates into body 0's.
struct structure_body_pose {
    glm::vec3 position{};
    glm::quat rotation{1, 0, 0, 0};
};
// The layout as it stands: each part moved by its body's pose, and each turning hinge's angle
// parameter set to its current angle within its limits. Poses hold one per body, body 0's first.
auto        posed_layout(const structure_layout& layout, const structure_body_map& bodies, std::span<const structure_body_pose> poses) -> structure_layout;
// A hinge's current angle from its two bodies' poses, in degrees, unclamped.
auto        hinge_angle(const structure_part& part, const structure_body_pose& first, const structure_body_pose& second) -> float;
auto        valid_part_pose(const structure_part& part) -> bool;
auto        valid_structure(const structure_layout& layout) -> bool;
inline auto serial_valid(const structure_layout& layout) -> bool { return valid_structure(layout); }
auto        structure_radius(const structure_layout& layout) -> float;
// Axis-aligned bounds of every part piece, in structure coordinates.
auto        structure_bounds(const structure_layout& layout) -> std::pair<glm::vec3, glm::vec3>;
auto        overlaps_structure(const structure_part& part, glm::dvec3 origin, glm::quat rotation, const structure_layout& other, glm::dvec3 other_origin, glm::quat other_rotation) -> bool;
// The welds a candidate with its new ID would make: none if it overlaps a part or a connection or
// touches nothing.
auto        weld_contacts(const structure_layout& layout, const structure_part& candidate) -> std::vector<structure_weld>;
inline auto can_weld(const structure_layout& layout, const structure_part& candidate) -> bool { return !weld_contacts(layout, candidate).empty(); }
// Whether each weld's segments touch and no two segments of one body overlap, as built.
auto        valid_welds(const structure_layout& layout) -> bool;
// Whether the other parts would all still reach each other without the part.
auto        can_remove(const structure_layout& layout, structure_part_id part) -> bool;
// The parts still welded together once the part is gone, each piece's in ID order, the pieces in
// order of their lowest ID.
auto        structure_pieces_without(const structure_layout& layout, structure_part_id removed) -> std::vector<std::vector<structure_part_id>>;
// The parts, in ID order, with the welds and connections between them.
auto        structure_subset(const structure_layout& layout, std::span<const structure_part_id> parts) -> structure_layout;
// From a point in the layout's frame to the part's bounds.
auto        part_bounds_distance(const structure_part& part, glm::vec3 point) -> float;
// Cutting it up leaves the rest of the structure whole.
auto        wz_choppable(const structure_layout& layout, const structure_part& part) -> bool;
// Moves the origin to body 0's centre of mass and returns that point in the old coordinates.
auto        recenter_structure(structure_layout& layout) -> glm::vec3;

struct structure_hit {
    structure_part_id part{};
    float             distance{};
    glm::vec3         point{}, normal{}, face_center{};
};
auto pick_structure(const structure_layout& layout, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<structure_hit>;
// The candidate's kind, parameters and rotation are kept.
auto place_on_surface(const structure_hit& hit, const structure_part& candidate, bool center) -> structure_part;
// The part turned so the face nearest the layout lies flat against it, its twist about that face
// kept, and moved along the face's normal to touch; none if no face is within reach of the part.
auto flush_against(const structure_layout& layout, structure_part part, float reach) -> std::optional<structure_part>;
// Snaps a part to the compatible mount nearest the view ray, up to just behind the first surface
// hit. The twist of the candidate's rotation about its own mount normal picks one of four quarter turns.
auto snap_to_mount(const structure_layout& layout, glm::vec3 origin, glm::vec3 unit_direction, float reach, const structure_part& candidate) -> std::optional<structure_part>;
auto wz_requires_mount(part_kind kind) -> bool;

struct structure_mount {
    structure_part_id part{};
    uint16_t          mount{}; // Index into the part's mounts.
    auto              operator<=>(const structure_mount&) const = default;
};
struct structure_mount_pose {
    glm::vec3 position{}, normal{}, up{}; // In structure coordinates.
};
// The free hull end nearest the view ray, as snap_to_mount offers them.
auto pick_free_end(const structure_layout& layout, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<structure_mount>;
auto find_mount(const structure_layout& layout, structure_mount mount) -> std::optional<structure_mount_pose>;
// Poses a straight or bent corridor on the first mount, its length or angle solved to meet the
// second, or as near as its bounds allow. It meets it when it welds to the second mount's part.
auto fit_between_mounts(const structure_part& candidate, const structure_mount_pose& first, const structure_mount_pose& second) -> std::optional<structure_part>;
auto wz_fits_between_mounts(part_kind kind) -> bool;

struct structure_socket_pose {
    glm::vec3       position{}, direction{}; // In structure coordinates.
    connection_kind kind;
    bool            wz_port{};
};
auto find_socket(const structure_layout& layout, structure_socket socket) -> std::optional<structure_socket_pose>;
auto socket_taken(const structure_layout& layout, structure_socket socket) -> bool;
// The curve's centre line from the first end to the second, in structure coordinates. It leaves
// each socket along its direction.
auto connection_curve(const structure_layout& layout, const structure_connection& connection) -> std::vector<glm::vec3>;
auto connection_kind_of(const structure_layout& layout, const structure_connection& connection) -> connection_kind;
// Cables only; pipes weigh in through the vessel's collision shape.
auto cable_mass(const structure_layout& layout) -> float;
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
                                          across_hinge,
                                          count };
// The building rules of docs/pipes_and_cables.md for a connection not yet in the layout.
auto check_connection(const structure_layout& layout, const structure_connection& candidate, size_t connection_limit) -> connection_problem;
auto connection_problem_text(connection_problem problem) -> std::string_view;
// The nearest free socket of the kind within snap distance of the ray, not behind the first surface hit.
auto pick_socket(const structure_layout& layout, connection_kind kind, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<structure_socket>;
// The nearest connection of the kind on the ray, by index, and its distance.
auto pick_connection(const structure_layout& layout, connection_kind kind, glm::vec3 origin, glm::vec3 unit_direction, float reach) -> std::optional<std::pair<size_t, float>>;
// A seat's handle, in structure coordinates.
auto seat_position(const structure_part& part, uint16_t seat) -> std::optional<glm::vec3>;
// Null when the part has no such seat.
auto seat_kind_of(const structure_part& part, uint16_t seat) -> const seat_kind_definition*;
