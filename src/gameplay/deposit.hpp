#pragma once
#include "gameplay/inventory.hpp"
#include <compare>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_double3.hpp>

// See docs/resources.md. Deposits are not terrain: digging never changes them and extracting never
// changes the terrain. Where a deposit lies follows from the seed and the unedited terrain, so it
// never moves; only how much was taken is state.

// Append only: saves and the wire store the number.
enum class deposit_resource : uint8_t { coal,
                                        white_metal,
                                        count };
// A finite deposit sits half buried at the surface and is emptied by hand. A core is a large body
// buried in rock that a core drill extracts without end.
enum class deposit_class : uint8_t { finite,
                                     core,
                                     count };

inline constexpr double   k_deposit_cell_finite         = 40.0;
inline constexpr double   k_deposit_cell_core           = 3000.0;
inline constexpr double   k_deposit_hand_reach          = 2.5;  // From the character's centre to the deposit's surface.
inline constexpr uint64_t k_deposit_hand_ticks_per_unit = 30;   // Half a second per unit by hand.
inline constexpr double   k_core_drill_reach            = 60.0; // From the drill to the core's surface.
inline constexpr uint64_t k_core_drill_ticks_per_unit   = 60;
inline constexpr float    k_core_drill_rest_speed       = 1.0f; // The vessel drills only below this speed.

// One deposit per grid cell at most, so the cell names it.
struct deposit_id {
    deposit_class kind{};
    int64_t       x{}, y{}, z{};
    auto          operator<=>(const deposit_id&) const = default;
};
struct deposit {
    deposit_id       id;
    deposit_resource resource{};
    glm::dvec3       center{};
    glm::quat        rotation{1, 0, 0, 0}; // Local +Y along the surface normal.
    float            radius{};             // Of the drawn body, metres.
    uint32_t         amount{};             // Units at creation; zero for a core, which never runs out.
};

[[nodiscard]] auto deposit_cell_size(deposit_class kind) noexcept -> double;
[[nodiscard]] auto deposit_at(uint64_t seed, deposit_id id) -> std::optional<deposit>;
// Every cell whose box comes within radius of position, nearest first.
[[nodiscard]] auto deposit_cells_near(glm::dvec3 position, double radius, deposit_class kind) -> std::vector<deposit_id>;
[[nodiscard]] auto deposit_item(deposit_resource resource) noexcept -> item_kind;
[[nodiscard]] auto deposit_name(deposit_resource resource, deposit_class kind) noexcept -> std::string_view;
inline auto        serial_valid(const deposit_id& id) noexcept -> bool {
    return std::to_underlying(id.kind) < std::to_underlying(deposit_class::count);
}

// Taken units of a finite deposit, by the authority. revision orders changes for replicas.
struct deposit_state {
    deposit_id id;
    uint32_t   taken{};
    uint64_t   revision{};
};
inline auto serial_valid(const deposit_state& state) noexcept -> bool { return serial_valid(state.id) && state.id.kind == deposit_class::finite && state.revision; }
