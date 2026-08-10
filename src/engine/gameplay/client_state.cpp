#include "pch.hpp"
#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/input/input_state.hpp"
#include "engine/world/terrain_topology.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

#include <glm/ext/vector_float3.hpp>
#include <glm/geometric.hpp>

#include <GLFW/glfw3.h>

namespace {

// Ends inside the coarsest terrain tier's guaranteed rendered coverage (~786km minimum from an
// arbitrary point in the focus chunk, now that radius_chunks_per_level's coarse tiers were raised
// from 4 to 6 — see that field's own comment). This exposes the vastly farther low-LOD horizon
// without letting the projection see past the last generated cubes into empty space. Reverse-Z
// keeps the near field precise across this range regardless of how far this value reaches — see
// camera_info::render_to_clip's own comment — so there's no precision cost to raising it alongside
// the view radius increase above.
constexpr float k_camera_far_z{750000.0f};
constexpr float k_sprint_multiplier{3.0f};
constexpr float k_look_sensitivity{0.0035f}; // radians per pixel of mouse delta
constexpr float k_pitch_limit{1.5533f};      // ~89 degrees — stays just short of vertical, where
                                             // cross(forward, world_up) would degenerate

// Mouse-wheel move-speed adjustment: multiplicative per scroll tick, not additive — the world
// spans meters near the surface to kilometers at the coarser LOD tiers (see the terrain LOD
// pyramid), so a fixed additive step would be unusable at one end or the other.
constexpr float k_scroll_speed_step{1.12f};
constexpr float k_min_move_speed{0.25f};
constexpr float k_max_move_speed{200000.0f};

const glm::vec3 k_world_up{0.0f, 1.0f, 0.0f};

auto forward_from_yaw_pitch(float yaw, float pitch) noexcept -> glm::vec3 {
    return glm::vec3{
        std::cos(pitch) * std::sin(yaw),
        std::sin(pitch),
        std::cos(pitch) * std::cos(yaw),
    };
}

// Finds the outermost air/solid transition along ray_direction from world origin, marching inward
// from far_distance (must be far enough out to be unambiguously air) toward near_distance (must be
// unambiguously solid). Used to place the spawn camera just outside the real, pyramid-displaced
// hub surface instead of a fixed radius guess — the topology pyramid can displace the nominal
// junction_hub_radius surface by as much as the sum of every pyramid level's amplitude (over 2km,
// once the coarsest levels are included), and a union with a cylinder happening to launch along
// this exact direction can push the true surface out further still, so a fixed offset can land
// embedded in solid rock (what was observed) or floating in open space depending on seed/direction.
// Pure topology depth only (classify_macro_material's cheap signal, no fbm cave carving) — caves
// are small near-surface pockets that would make "where is the general ground level" unstable to
// bracket. Returns nullopt if no transition was found in range (should not happen given the range
// this is called with, but a one-time startup calculation should never be allowed to loop forever
// or crash over a genuinely pathological seed/direction).
auto find_topology_surface_distance(const terrain_topology::topology_params& topology, glm::dvec3 ray_direction, double near_distance,
                                    double far_distance, double coarse_step) noexcept -> std::optional<double> {
    const int  level_count = static_cast<int>(topology.pyramid_levels.size());
    const auto wz_solid_at  = [&](double distance) noexcept -> bool {
        return terrain_topology::sample_topology(topology, ray_direction * distance, level_count).depth > 0.0;
    };

    double previous_distance = far_distance;
    bool     previous_solid    = wz_solid_at(previous_distance);
    for (double distance = far_distance - coarse_step; distance >= near_distance; distance -= coarse_step) {
        const bool solid = wz_solid_at(distance);
        if (solid && !previous_solid) {
            // Bracketed the outermost air(previous_distance) -> solid(distance) transition —
            // bisect a handful of times to refine it well below the coarse step size.
            double low = distance, high = previous_distance; // low: solid, high: air
            for (int iteration = 0; iteration < 24; ++iteration) {
                const double mid = 0.5 * (low + high);
                (wz_solid_at(mid) ? low : high) = mid;
            }
            return low;
        }
        previous_distance = distance;
        previous_solid     = solid;
    }
    return std::nullopt;
}

} // namespace

auto initialize_client_state(client_state& client, const game_state& state) -> void {
    // Terrain's junction lattice guarantees a hub fixed exactly at world origin (see
    // terrain_topology::junction_in_cell's special case for lattice cell {0,0,0}) specifically so
    // there's always something to spawn next to — real junction spacing elsewhere in this "vast
    // sponge/web" world is on the order of 100-400km, far outside any fixed, seed-independent spawn
    // point's streaming radius. Spawn just outside the hub's real (pyramid-displaced) surface,
    // found by raymarching rather than assuming a fixed offset from junction_hub_radius, looking
    // back at it.
    const terrain_topology::topology_params& topology       = state.terrain.generation().topology;
    const double                                hub_radius     = topology.junction_hub_radius;
    const glm::dvec3                            look_target{0.0, 0.0, 0.0};

    // Normalized *before* use as a ray direction — camera and look_target sit on the same radial
    // line through the hub center, so a distance measured along this direction is exactly the
    // radial distance from the hub. See find_topology_surface_distance's own comment for why the
    // search range extends more than 2km past the nominal hub_radius in both directions.
    const glm::dvec3 view_direction = glm::normalize(glm::dvec3{0.0, 0.2, 1.0});
    constexpr double  k_search_margin{2500.0};
    constexpr double  k_surface_clearance{5.0}; // meters of open air kept between the camera and the surface
    constexpr double  k_fallback_view_distance{300.0}; // matches this file's previous fixed-offset behavior

    const std::optional<double> surface_distance = find_topology_surface_distance(
        topology, view_direction, std::max(0.0, hub_radius - k_search_margin), hub_radius + k_search_margin, 20.0);
    const double view_distance =
        surface_distance ? *surface_distance + k_surface_clearance : hub_radius + k_fallback_view_distance;

    client.camera.position = look_target + view_direction * view_distance;
    client.camera.far_z    = k_camera_far_z;

    const glm::vec3 forward = glm::normalize(glm::vec3{look_target - client.camera.position});
    client.camera_pitch     = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
    client.camera_yaw       = std::atan2(forward.x, forward.z);
    client.camera.target    = client.camera.position + glm::dvec3{forward};
    client.camera.up        = k_world_up;
    client.render_origin.update(client.camera.position);

    client.previous_mouse_position = {};
}

auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void {
    const glm::vec2 mouse_position = input.mouse_position();
    const glm::vec2 mouse_delta    = mouse_position - client.previous_mouse_position;
    client.previous_mouse_position = mouse_position;
    // A fixed/cutscene camera may still be moved by another presentation system, so origin
    // maintenance belongs outside the spectator input-policy early-out.
    client.render_origin.update(client.camera.position);

    // game_state's policy gate: spectator navigation is only actually applied when currently
    // allowed. Still tracks previous_mouse_position above even when gated off, so a future frame
    // where spectator becomes allowed again doesn't see a stale, possibly huge accumulated delta.
    if (state.camera.mode != camera_mode::spectator)
        return;

    if (const float scroll_y = input.scroll_delta().y; scroll_y != 0.0f) {
        client.spectator_move_speed =
            std::clamp(client.spectator_move_speed * std::pow(k_scroll_speed_step, scroll_y), k_min_move_speed, k_max_move_speed);
    }

    if (input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_RIGHT)) {
        // Subtracting here (not adding) is deliberate: with forward_from_yaw_pitch's convention,
        // increasing yaw actually rotates the view toward its own left (d(forward)/d(yaw) points
        // opposite cross(forward, world_up), this class's own "right") — so dragging the mouse
        // right must *decrease* yaw for the view to turn right, matching everyday drag-to-look
        // expectations.
        client.camera_yaw   -= mouse_delta.x * k_look_sensitivity;
        client.camera_pitch  = std::clamp(client.camera_pitch - mouse_delta.y * k_look_sensitivity, -k_pitch_limit, k_pitch_limit);
    }

    const glm::vec3 forward = forward_from_yaw_pitch(client.camera_yaw, client.camera_pitch);
    const glm::vec3 right   = glm::normalize(glm::cross(forward, k_world_up));

    glm::vec3 move{0.0f};
    if (input.wz_key_down(GLFW_KEY_W))
        move += forward;
    if (input.wz_key_down(GLFW_KEY_S))
        move -= forward;
    if (input.wz_key_down(GLFW_KEY_D))
        move += right;
    if (input.wz_key_down(GLFW_KEY_A))
        move -= right;
    if (input.wz_key_down(GLFW_KEY_SPACE))
        move += k_world_up;
    if (input.wz_key_down(GLFW_KEY_LEFT_CONTROL))
        move -= k_world_up;

    if (glm::length(move) > 0.0f) {
        const float speed       = client.spectator_move_speed * (input.wz_key_down(GLFW_KEY_LEFT_SHIFT) ? k_sprint_multiplier : 1.0f);
        client.camera.position += glm::dvec3{glm::normalize(move) * speed * dt};
    }

    client.camera.target = client.camera.position + glm::dvec3{forward};
    client.render_origin.update(client.camera.position);
}
