#include "gameplay/shaft.hpp"
#include "gameplay/game_content.hpp"
#include <deque>
#include <map>

namespace {
constexpr float k_ratio_tolerance = 1e-4f;

auto shaft_socket(const part_socket& socket) -> bool { return connection_kind_definition_of(socket.kind.index).form == connection_form::shaft; }

auto rotor_inertia(const structure_part_definition& definition) -> float {
    float inertia{};
    for (const auto& module : definition.modules)
        std::visit(
            [&]<class M>(const M& value) {
                if constexpr (requires { value.inertia; })
                    inertia += value.inertia;
            },
            module);
    return inertia;
}
}

auto shaft_transmission::factor_of(structure_socket socket) const -> std::optional<float> {
    const auto found = std::ranges::lower_bound(v_sockets, socket);
    if (found == v_sockets.end() || *found != socket)
        return std::nullopt;
    return v_factors[found - v_sockets.begin()];
}

auto rotor_socket(const structure_part_definition& definition) -> std::optional<uint16_t> {
    for (uint16_t s = 0; s < definition.sockets.size(); ++s)
        if (definition.sockets[s].port.empty() && shaft_socket(definition.sockets[s]))
            return s;
    return std::nullopt;
}

auto shaft_transmissions(const structure_layout& layout) -> std::vector<shaft_transmission> {
    struct edge {
        size_t     to{};
        float      ratio{}; // The other end's speed over this one's.
        shaft_link link{};
    };
    std::vector<structure_socket>      v_nodes;
    std::map<structure_socket, size_t> v_index;
    for (const auto& part : layout.parts) {
        const auto& definition = part_definition(part.kind);
        for (uint16_t s = 0; s < definition.sockets.size(); ++s)
            if (shaft_socket(definition.sockets[s])) {
                v_index.emplace(structure_socket{part.id, s}, v_nodes.size());
                v_nodes.push_back({part.id, s});
            }
    }
    if (v_nodes.empty())
        return {};
    std::vector<std::vector<edge>> v_edges(v_nodes.size());
    const auto                     join = [&](structure_socket a, structure_socket b, float ratio, shaft_link link) {
        const auto from = v_index.at(a), to = v_index.at(b);
        v_edges[from].push_back({to, ratio, link});
        v_edges[to].push_back({from, 1 / ratio, link});
    };
    for (const auto& part : layout.parts) {
        const auto& definition = part_definition(part.kind);
        // Port-less sockets of one kind are one rotor: seen along each one's outward direction, a
        // socket facing the other way turns the other way.
        for (uint16_t s = 0; s < definition.sockets.size(); ++s) {
            const auto& socket = definition.sockets[s];
            if (!socket.port.empty() || !shaft_socket(socket))
                continue;
            for (uint16_t first = 0; first < s; ++first) {
                const auto& other = definition.sockets[first];
                if (other.port.empty() && other.kind.index == socket.kind.index) {
                    join({part.id, first}, {part.id, s}, glm::dot(other.direction, socket.direction) >= 0 ? 1.0f : -1.0f, shaft_link::rotor);
                    break;
                }
            }
        }
        if (const auto* p_gearbox = find_module<gearbox_module>(definition)) {
            const auto socket_of = [&](std::string_view port) { return static_cast<uint16_t>(std::ranges::find(definition.sockets, port, &part_socket::port) - definition.sockets.begin()); };
            for (size_t i = 1; i < p_gearbox->ports.size() && p_gearbox->ports.front().speed != 0; ++i)
                join({part.id, socket_of(p_gearbox->ports.front().port)}, {part.id, socket_of(p_gearbox->ports[i].port)}, p_gearbox->ports[i].speed / p_gearbox->ports.front().speed, shaft_link::gearbox);
        }
    }
    // A shaft turns about its own length, which leaves one socket and enters the other.
    for (const auto& connection : layout.connections) {
        const auto& kind = connection_kind_definition_of(connection_kind_of(layout, connection));
        if (kind.form != connection_form::shaft)
            continue;
        join(connection.ends[0], connection.ends[1], -1, shaft_link::connection);
    }

    std::vector<std::optional<float>> v_factor(v_nodes.size());
    std::vector<size_t>               v_owner(v_nodes.size()), v_parent(v_nodes.size()), v_position(v_nodes.size());
    std::vector<shaft_link>           v_link(v_nodes.size());
    std::vector<shaft_transmission>   out;
    for (size_t start = 0; start < v_nodes.size(); ++start) {
        if (v_factor[start])
            continue;
        auto& transmission      = out.emplace_back(shaft_transmission{.root = v_nodes[start]});
        v_factor[start]         = 1.0f;
        v_parent[start]         = start;
        v_link[start]           = shaft_link::root;
        size_t              jam = start;
        std::deque<size_t>  queue{start};
        std::vector<size_t> order;
        while (!queue.empty()) {
            const auto node = queue.front();
            queue.pop_front();
            order.push_back(node);
            v_owner[node] = out.size() - 1;
            for (const auto& [to, ratio, link] : v_edges[node]) {
                const float expected = *v_factor[node] * ratio;
                if (!v_factor[to]) {
                    v_factor[to] = expected;
                    v_parent[to] = node;
                    v_link[to]   = link;
                    queue.push_back(to);
                } else if (!transmission.wz_jammed && std::abs(*v_factor[to] - expected) > k_ratio_tolerance * std::max(1.0f, std::abs(expected))) {
                    transmission.wz_jammed = true;
                    jam                    = to;
                }
            }
        }
        auto members = order;
        std::ranges::sort(members);
        for (size_t i = 0; i < members.size(); ++i) {
            v_position[members[i]] = i;
            transmission.v_sockets.push_back(v_nodes[members[i]]);
            transmission.v_factors.push_back(*v_factor[members[i]]);
        }
        for (const auto node : members) {
            transmission.v_parents.push_back(static_cast<uint32_t>(v_position[v_parent[node]]));
            transmission.v_links.push_back(v_link[node]);
        }
        for (const auto node : order)
            transmission.v_order.push_back(static_cast<uint32_t>(v_position[node]));
        transmission.v_inertias.assign(members.size(), 0);
        transmission.jam = static_cast<uint32_t>(v_position[jam]);
    }
    for (const auto& part : layout.parts) {
        const auto& definition = part_definition(part.kind);
        const auto  rotor      = rotor_socket(definition);
        const auto  inertia    = rotor_inertia(definition);
        if (!rotor || inertia <= 0)
            continue;
        const auto node   = v_index.at({part.id, *rotor});
        const auto factor = *v_factor[node];
        auto&      owner  = out[v_owner[node]];
        owner.v_rotors.push_back({part.id, factor, static_cast<uint32_t>(v_position[node])});
        owner.inertia                      += inertia * factor * factor;
        owner.v_inertias[v_position[node]] += inertia * factor * factor;
    }
    for (const auto& connection : layout.connections) {
        const auto& kind = connection_kind_definition_of(connection_kind_of(layout, connection));
        if (kind.form != connection_form::shaft)
            continue;
        const auto curve  = connection_curve(layout, connection);
        float      length = 0;
        for (size_t i = 1; i < curve.size(); ++i)
            length += glm::distance(curve[i - 1], curve[i]);
        const auto node                                  = v_index.at(connection.ends[0]);
        const auto factor                                = *v_factor[node];
        const auto added                                 = 0.5f * kind.linear_density * length * kind.radius * kind.radius * factor * factor;
        out[v_owner[node]].inertia                      += added;
        out[v_owner[node]].v_inertias[v_position[node]] += added;
    }
    return out;
}

auto rotor_speed(const structure_layout& layout, const vessel_shafts& shafts, structure_part_id part) -> std::optional<float> {
    const auto found = std::ranges::find(layout.parts, part, &structure_part::id);
    if (found == layout.parts.end() || !rotor_socket(part_definition(found->kind)))
        return std::nullopt;
    for (const auto& transmission : shaft_transmissions(layout))
        for (const auto& rotor : transmission.v_rotors)
            if (rotor.part == part) {
                const auto speed = std::ranges::find(shafts.speeds, transmission.root, &shaft_speed::root);
                return speed != shafts.speeds.end() ? speed->speed * rotor.factor : 0.0f;
            }
    return std::nullopt;
}
