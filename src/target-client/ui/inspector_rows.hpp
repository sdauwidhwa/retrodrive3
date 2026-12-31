#pragma once

#include "gameplay/game_content.hpp"
#include "gameplay/game_data_note.hpp"
#include "gameplay/inventory.hpp"
#include "utils/serial/serial.hpp"
#include <cmath>
#include <fmt/format.h>
#include <set>

// One line of the object inspector (docs/roadmap.md#object-inspector): a field and its value, or a
// compound field whose members follow one level deeper unless it is collapsed.
struct inspector_row {
    std::string                       path; // The names from the section down; keys whether it is collapsed.
    std::string                       name;
    std::string                       value;
    std::string_view                  description;
    uint16_t                          depth{};
    bool                              wz_compound{};
    bool                              wz_expanded{};
    std::shared_ptr<const item_stack> p_stack; // A stack it stands for, with a tooltip and inspectable.
};

namespace inspector_detail {
template <class T>
constexpr bool catalog_index_type = false;
template <class R>
constexpr bool catalog_index_type<catalog_index<R>> = true;
template <class T>
constexpr bool catalog_reference_type = false;
template <class R>
constexpr bool catalog_reference_type<catalog_reference<R>> = true;
template <class T>
constexpr bool quaternion = false;
template <class V, glm::qualifier Q>
constexpr bool quaternion<glm::qua<V, Q>> = true;
template <class T>
concept named = serial::object<T> && requires(const T& value) { { value.name } -> std::convertible_to<std::string_view>; };
}

// Walks any value the serial layer can write, member by member in declaration order and leaving
// out the members it skips, so every state and record type shows without code of its own.
// Units and descriptions come from game_data_notes, as in the game data editor.
class inspector_rows {
public:
    std::vector<inspector_row> rows;

    // Paths whose collapsed state differs from the default: list items, and lists over
    // k_expanded_limit items, start collapsed; everything else expanded. With pins, only the
    // pinned rows and what belongs to them are wanted, so groups leading to none are not entered.
    explicit inspector_rows(const std::set<std::string>& toggled, const std::set<std::string>* p_pins = nullptr)
        : m_toggled(toggled)
        , m_p_pins(p_pins) {}

    // A group of rows, expanded by default; false while collapsed, when what belongs to it is left
    // out. Each group that returns true is closed by end().
    auto begin(std::string_view name, std::string value = {}) -> bool { return open(name, std::move(value), {}, true); }
    auto end() -> void { leave(); }
    template <class T>
    auto add(std::string_view name, const T& value, game_data_note note = {}) -> void;
    auto add_text(std::string_view name, std::string value, std::shared_ptr<const item_stack> p_stack = {}) -> void { push(name, std::move(value), {}).p_stack = std::move(p_stack); }

    // The pinned rows and what belongs to them, each pinned row at depth zero.
    auto pinned_rows() const -> std::vector<inspector_row> {
        std::vector<inspector_row> out;
        for (const auto& row : rows)
            if (const auto pinned = pinned_ancestor(row.path)) {
                auto& kept  = out.emplace_back(row);
                kept.depth -= static_cast<uint16_t>(std::ranges::count(*pinned, '/'));
            }
        return out;
    }

private:
    static constexpr size_t k_expanded_limit = 8;

    auto open(std::string_view name, std::string value, std::string_view description, bool wz_default) -> bool {
        wz_default      = wz_default && !m_wz_list_item;
        auto& row       = push(name, std::move(value), description);
        row.wz_compound = true;
        row.wz_expanded = wz_default != m_toggled.contains(row.path);
        auto wz_enter   = row.wz_expanded;
        if (m_p_pins && !pinned_ancestor(row.path)) {
            const auto next = m_p_pins->lower_bound(row.path + "/");
            wz_enter        = next != m_p_pins->end() && next->starts_with(row.path + "/");
        }
        if (wz_enter)
            m_v_paths.push_back(row.path);
        return wz_enter;
    }
    // The path itself or its nearest pinned ancestor, if any.
    auto pinned_ancestor(std::string_view path) const -> std::optional<std::string_view> {
        if (!m_p_pins)
            return std::nullopt;
        std::optional<std::string_view> found;
        for (auto end = path.size(); end != std::string_view::npos; end = end ? path.rfind('/', end - 1) : std::string_view::npos)
            if (m_p_pins->contains(std::string{path.substr(0, end)}))
                found = path.substr(0, end);
        return found;
    }
    auto leave() -> void { m_v_paths.pop_back(); }
    auto push(std::string_view name, std::string value, std::string_view description) -> inspector_row& {
        const std::string parent = m_v_paths.empty() ? std::string{} : m_v_paths.back();
        m_wz_list_item           = false;
        return rows.emplace_back(inspector_row{
            .path        = parent.empty() ? std::string{name} : fmt::format("{}/{}", parent, name),
            .name        = std::string{name},
            .value       = std::move(value),
            .description = description,
            .depth       = static_cast<uint16_t>(m_v_paths.size()),
        });
    }

    template <class T>
    static constexpr bool scalar = serial::boolean<T> || serial::integer<T> || std::is_floating_point_v<T> || std::is_enum_v<T> || serial::text<T> || std::is_same_v<T, std::string_view>;
    template <class T>
    static constexpr bool catalog_index_type = inspector_detail::catalog_index_type<T>;
    template <class T>
    static constexpr bool catalog_reference_type = inspector_detail::catalog_reference_type<T>;
    template <class T>
    static constexpr bool inline_value = scalar<T> || catalog_index_type<T> || catalog_reference_type<T> || (serial::fixed_sequence<T> && !serial::std_array_traits<T>::value && !std::is_array_v<T>);

    template <class R>
    static auto record_name(catalog_index<R> index, bool wz_with_id = true) -> std::string {
        if constexpr (requires { catalog_of<R>(game_content()); }) {
            const auto& records = catalog_of<R>(game_content());
            if (index.value >= records.size())
                return fmt::format("#{} (no such record)", index.value);
            if constexpr (requires { records[index.value].name; })
                if (!records[index.value].name.empty())
                    return wz_with_id ? fmt::format("{} ({})", records[index.value].name, records[index.value].id) : records[index.value].name;
            return records[index.value].id;
        } else
            return fmt::format("#{}", index.value);
    }
    // Shortest text that reads back as the same value of its own type, so a float shows as 0.15.
    template <class F>
    static auto number(F value) -> std::string { return std::isfinite(value) ? fmt::format("{}", value) : std::string{"not finite"}; }
    template <class T>
    static auto text(const T& value) -> std::string {
        if constexpr (serial::boolean<T>)
            return value ? "yes" : "no";
        else if constexpr (std::is_enum_v<T>) {
            const auto found = std::ranges::find(serial::enumerators<T>, value, &serial::enumerator<T>::value);
            return found != serial::enumerators<T>.end() ? std::string{found->name} : fmt::format("{} (invalid)", std::to_underlying(value));
        } else if constexpr (serial::integer<T>)
            return fmt::format("{}", value);
        else if constexpr (std::is_floating_point_v<T>)
            return number(value);
        else if constexpr (serial::text<T> || std::is_same_v<T, std::string_view>)
            return value.empty() ? std::string{"(empty)"} : std::string{value};
        else if constexpr (catalog_index_type<T>)
            return record_name(value);
        else if constexpr (catalog_reference_type<T>)
            return record_name(value.index);
        else if constexpr (inspector_detail::quaternion<T>)
            return fmt::format("w {}, x {}, y {}, z {}", number(value.w), number(value.x), number(value.y), number(value.z));
        else {
            std::string out = "(";
            for (size_t i = 0; i < serial::fixed_size<T>; ++i)
                out += (i ? ", " : "") + number(serial::element(value, i));
            return out + ")";
        }
    }
    // A list item named after what it is, when its type says: a name, or the kind of record it is.
    template <class T>
    static auto label(size_t i, const T& value) -> std::string {
        if constexpr (inspector_detail::named<T>)
            return fmt::format("{} {}", i, std::string_view{value.name});
        else if constexpr (serial::object<T>) {
            std::string out = fmt::format("{}", i);
            bool        wz_named{};
            serial::for_each_member(value, [&](std::string_view, const auto& member) {
                if constexpr (catalog_index_type<std::remove_cvref_t<decltype(member)>>)
                    if (!std::exchange(wz_named, true))
                        out += " " + record_name(member, false);
            });
            return out;
        } else
            return fmt::format("{}", i);
    }
    template <class T>
    static auto alternative_name() -> std::string_view {
        if constexpr (serial::tagged<T>)
            return serial_tag(static_cast<const T*>(nullptr));
        else
            return serial::type_name<T>();
    }
    template <class T>
    static constexpr auto notes_of() {
        if constexpr (requires { game_data_notes(static_cast<const T*>(nullptr)); })
            return game_data_notes(static_cast<const T*>(nullptr));
        else
            return std::array<game_data_note, 0>{};
    }

    template <class T>
    auto members(const T& value) -> void {
        constexpr auto notes = notes_of<T>();
        serial::for_each_member(value, [&](std::string_view name, const auto& member) {
            game_data_note note{};
            for (const auto& candidate : notes)
                if (candidate.member == name)
                    note = candidate;
            add(name, member, note);
        });
    }
    template <class List>
    auto items(std::string_view name, const List& list, size_t size, game_data_note note) -> void {
        if (open(name, fmt::format("{} {}", size, size == 1 ? "item" : "items"), note.description, size <= k_expanded_limit)) {
            size_t i = 0;
            for (const auto& item : list) {
                m_wz_list_item = true;
                add(label(i++, item), item);
            }
            leave();
        }
    }

    const std::set<std::string>& m_toggled;
    const std::set<std::string>* m_p_pins{};
    std::vector<std::string>     m_v_paths;
    bool                         m_wz_list_item{}; // The next row is an item of a list.
};

template <class T>
auto inspector_rows::add(std::string_view name, const T& value, game_data_note note) -> void {
    const auto with_unit = [&](std::string shown) { return note.unit.empty() ? shown : fmt::format("{} {}", shown, note.unit); };
    if constexpr (inline_value<T>)
        push(name, with_unit(text(value)), note.description);
    else if constexpr (serial::optional<T> || serial::shared<T>) {
        if (value)
            add(name, *value, note);
        else
            push(name, "none", note.description);
    } else if constexpr (serial::vector<T>) {
        if constexpr (scalar<typename T::value_type> && !serial::text<typename T::value_type>) {
            if (value.size() <= k_expanded_limit) {
                std::string out;
                for (const auto& item : value)
                    out += (out.empty() ? "" : ", ") + text(static_cast<typename T::value_type>(item));
                push(name, with_unit(value.empty() ? std::string{"none"} : out), note.description);
                return;
            }
        }
        items(name, value, value.size(), note);
    } else if constexpr (serial::fixed_sequence<T>) {
        std::vector<std::remove_cvref_t<decltype(serial::element(value, 0))>> listed;
        for (size_t i = 0; i < serial::fixed_size<T>; ++i)
            listed.push_back(serial::element(value, i));
        add(name, listed, note);
    } else if constexpr (serial::text_map<T>) {
        if (open(name, fmt::format("{} entries", value.size()), note.description, value.size() <= k_expanded_limit)) {
            for (const auto& [key, item] : value)
                add(key, item);
            leave();
        }
    } else if constexpr (serial::variant<T>) {
        std::visit([&](const auto& alternative) {
            using A = std::remove_cvref_t<decltype(alternative)>;
            if constexpr (serial::object<A>) {
                if (open(name, std::string{alternative_name<A>()}, note.description, true)) {
                    members(alternative);
                    leave();
                }
            } else
                add(name, alternative, note);
        },
                   value);
    } else if constexpr (serial::object<T> && serial::member_count<T> == 1)
        serial::for_each_member(value, [&](std::string_view, const auto& member) { add(name, member, note); });
    else if constexpr (serial::object<T>) {
        if (open(name, "", note.description, true)) {
            members(value);
            leave();
        }
    } else
        push(name, "(not shown)", note.description);
}
