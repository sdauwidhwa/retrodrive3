#pragma once

#include "gameplay/structure.hpp"

// The first shaft solve (docs/simulation.md#shafts-and-wheels-plan): every rule between speeds is
// rigid, so each transmission turns at one speed and each of its members at a fixed multiple of it.
struct shaft_rotor {
    structure_part_id part{};
    float             factor{}; // The rotor's speed over the transmission's.
    uint32_t          socket{}; // Its rotor socket, into the transmission's.
};
enum class shaft_link : uint8_t { root,
                                  rotor,      // Port-less sockets of one part.
                                  gearbox,    // Ports of one gearbox.
                                  connection, // A shaft.
                                  count };
struct shaft_transmission {
    structure_socket              root;        // Its lowest socket, whose speed is the transmission's.
    std::vector<structure_socket> v_sockets;   // In order.
    std::vector<float>            v_factors;   // Each socket's speed about its outward direction, over the transmission's.
    std::vector<shaft_rotor>      v_rotors;    // In part order.
    float                         inertia{};   // Of every member, referred to the transmission's speed.
    bool                          wz_jammed{}; // Ratios around a loop that do not multiply to one hold it still.
    // A spanning tree from the root, by socket index, which carries the torques; links closing a
    // loop carry none.
    std::vector<uint32_t>         v_parents;
    std::vector<shaft_link>       v_links;    // What joins each socket to its parent.
    std::vector<uint32_t>         v_order;    // Parents before children.
    std::vector<float>            v_inertias; // At each socket, referred to the transmission's speed.
    uint32_t                      jam{};      // While jammed, a socket where a loop's ratios disagree.
    auto                          factor_of(structure_socket socket) const -> std::optional<float>;
};
// Transmissions of the shaft sockets in the layout, by their roots.
auto shaft_transmissions(const structure_layout& layout) -> std::vector<shaft_transmission>;
// The first of the part's shaft sockets without a port.
auto rotor_socket(const structure_part_definition& definition) -> std::optional<uint16_t>;

// Speeds and winds of a vessel's shaft parts, as the authority keeps and sends them.
struct shaft_speed {
    structure_socket root;
    float            speed{}; // rad/s of the transmission with this root.
    auto             operator==(const shaft_speed&) const -> bool = default;
};
struct spring_wind {
    structure_part_id part{};
    float             angle{}; // Radians wound.
    auto              operator==(const spring_wind&) const -> bool = default;
};
struct vessel_shafts {
    std::vector<shaft_speed> speeds; // Of turning transmissions, by root.
    std::vector<spring_wind> winds;  // Of wound springs, by part.
    auto                     operator==(const vessel_shafts&) const -> bool = default;
};
// rad/s of the part's rotor about its rotor socket's outward direction; none when it has no rotor.
auto        rotor_speed(const structure_layout& layout, const vessel_shafts& shafts, structure_part_id part) -> std::optional<float>;
inline auto serial_valid(const vessel_shafts& value) -> bool {
    return std::ranges::all_of(value.speeds, [](const shaft_speed& item) { return std::isfinite(item.speed); }) && std::ranges::all_of(value.winds, [](const spring_wind& item) { return std::isfinite(item.angle); });
}
