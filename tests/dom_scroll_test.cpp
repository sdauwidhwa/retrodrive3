#include "ui/dom_layout.hpp"
#include "ui/dom_table.hpp"
#include "ui/dom_widgets.hpp"
#include <cmath>
#include <fmt/format.h>
#include <source_location>

namespace {
int failures{};

auto check_offset(float actual, float expected, std::string_view what, std::source_location where = std::source_location::current()) -> void {
    if (std::abs(actual - expected) < 0.5f)
        return;
    ++failures;
    fmt::print("FAILED line {}: {}: scrolled {}, expected {}\n", where.line(), what, actual, expected);
}

constexpr float k_view_height{100}, k_row_height{20};

// A window holding two scroll views and a table, rebuilt as the game's windows are.
struct window {
    dom_tree                tree;
    graphics::unifont_atlas atlas;
    handle_dom_node         frame;
    dom_scroll_view         list, details;
    dom_table               table;

    window() { tree.set_root(tree.create_box()); }

    auto rebuild(int list_rows, int detail_rows) -> void {
        tree.destroy(frame);
        frame           = tree.create_box({}, tree.root());
        const auto fill = [&](dom_scroll_view& view, int rows) {
            view.create(tree, frame, {.height_mode = dom_size_mode::fixed, .height = k_view_height});
            for (int i = 0; i < rows; ++i)
                tree.create_box({.height_mode = dom_size_mode::fixed, .height = k_row_height}, view.content());
        };
        fill(list, list_rows);
        fill(details, detail_rows);
        table.create(tree, frame, {.height_mode = dom_size_mode::fixed, .height = k_view_height});
        table.reset({100, 400, 400}, 1);
        for (int i = 0; i < 20; ++i)
            tree.create_box({.height_mode = dom_size_mode::fixed, .height = k_row_height}, table.add_row().back());
        layout();
    }
    auto layout() -> void { layout_tree(tree, tree.root(), {300, 400}, atlas); }
    auto wheel(const dom_scroll_view& view, float notches) -> void { tree.get(tree.get(view.content())->parent)->on_wheel(notches); }
    auto offset(const dom_scroll_view& view) -> float {
        const auto* p_content = tree.get(view.content());
        return tree.get(p_content->parent)->computed_position.y - p_content->computed_position.y;
    }
    // The table's parts in the order it creates them: header, body, horizontal bar.
    auto table_part(size_t index) -> handle_dom_node { return tree.get(tree.get(frame)->v_children[2])->v_children[index]; }
    auto table_body() -> dom_node& { return *tree.get(tree.get(table_part(1))->v_children.front()); }
    auto table_offset() -> glm::vec2 {
        const auto& body  = table_body();
        const auto* p_row = tree.get(tree.get(body.v_children.front())->v_children.front());
        const auto* clip  = tree.get(p_row->v_children[1]);
        return {clip->computed_position.x - tree.get(clip->v_children.front())->computed_position.x, body.computed_position.y - p_row->computed_position.y};
    }
};
}

auto main() -> int {
    window shown;
    shown.rebuild(50, 30);
    check_offset(shown.offset(shown.list), 0, "a new view starts at the top");

    shown.wheel(shown.list, -4);
    shown.wheel(shown.details, -2);
    shown.table_body().on_wheel(-1);
    shown.tree.get(shown.table_part(0))->on_wheel(-1);
    const float list    = shown.offset(shown.list);
    const float details = shown.offset(shown.details);
    const auto  table   = shown.table_offset();
    check_offset(list, 4 * shown.list.step, "the wheel scrolls the list");
    check_offset(details, 2 * shown.details.step, "the wheel scrolls the details");
    check_offset(table.x, shown.table.step, "the wheel scrolls the table sideways");
    check_offset(table.y, shown.list.step, "the wheel scrolls the table down");

    shown.rebuild(50, 30);
    check_offset(shown.offset(shown.list), list, "the list keeps its offset in the first layout after a rebuild");
    check_offset(shown.offset(shown.details), details, "the details keep their own offset");
    check_offset(shown.table_offset().x, table.x, "the table keeps its sideways offset");
    check_offset(shown.table_offset().y, table.y, "the table keeps its offset down");

    dom_clear_children(shown.tree, shown.list.content());
    for (int i = 0; i < 40; ++i)
        shown.tree.create_box({.height_mode = dom_size_mode::fixed, .height = k_row_height}, shown.list.content());
    shown.layout();
    check_offset(shown.offset(shown.list), list, "refilling the content keeps the offset");

    shown.rebuild(7, 30);
    check_offset(shown.offset(shown.list), 7 * k_row_height - k_view_height, "shorter content clamps to its end");
    shown.rebuild(2, 30);
    check_offset(shown.offset(shown.list), 0, "content that fits is not scrolled");

    shown.details.scroll_to_top();
    shown.rebuild(50, 30);
    check_offset(shown.offset(shown.details), 0, "scroll_to_top before a rebuild starts other content at the top");

    if (failures)
        fmt::print("{} checks failed\n", failures);
    else
        fmt::print("All scroll checks passed\n");
    return failures ? 1 : 0;
}
