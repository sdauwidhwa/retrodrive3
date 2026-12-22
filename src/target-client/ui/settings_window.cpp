#include "ui/settings_window.hpp"
#include "ui/settings_window_widgets.hpp"
#include <fmt/format.h>

using namespace settings_window_widgets;

namespace {
constexpr float k_nav_width{210}, k_arrow_width{12};
}

auto settings_window::prepare(dom_tree& tree, handle_dom_node parent, const input::keymap& applied_keymap, const graphics::graphics_settings& applied_graphics_settings, input::controls& controls, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree     = &tree;
    m_p_controls = &controls;
    m_p_atlas    = &atlas;
    if (!std::exchange(m_wz_started, true)) {
        const auto forget_question                                = [this] { m_question.reset(); };
        m_graphics_settings_panel.on_draft_change                 = forget_question;
        m_graphics_settings_panel.wz_vertical_sync_mode_supported = wz_vertical_sync_mode_supported;
        m_control_settings_panel.on_draft_change                  = forget_question;
        m_control_settings_panel.ask                              = [this](std::string text, std::u32string label, handle_dom_node source, std::function<void()> run) {
            ask(std::move(text), std::move(label), source, std::move(run));
        };
        m_graphics_settings_panel.start(applied_graphics_settings);
        m_control_settings_panel.start(applied_keymap);
    }
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 1000) / 2), 40            },
            {1000,           std::min(680.0f,        extent.y - 80)}
        };
        m_window.minimum = {760, 360};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        rebuild(parent, extent, interaction);
    }
    if (std::exchange(m_wz_stale_nav, false) | m_control_settings_panel.take_stale_nav())
        fill_nav();
    if (std::exchange(m_wz_stale_panel_area, false))
        fill_panel_area();
    switch (m_selected_panel) {
    case settings_panel_kind::graphics:
        m_graphics_settings_panel.prepare();
        break;
    case settings_panel_kind::control:
        m_control_settings_panel.prepare();
        break;
    }
    update_footer();
    if (m_focus)
        interaction.set_focus(tree, *std::exchange(m_focus, std::nullopt));
    m_window.layout(tree, extent);
}

auto settings_window::update_footer() -> void {
    auto&      tree       = *m_p_tree;
    const auto errors     = m_control_settings_panel.error_count();
    const bool wz_changed = m_graphics_settings_panel.wz_changed() || m_control_settings_panel.wz_changed();
    if (auto* p_status = tree.get(m_status)) {
        p_status->text             = to_u32string(m_question   ? m_question->text
                                                  : errors     ? fmt::format("{} problem{} to fix in the controls before applying: see the commands in red.", errors, errors == 1 ? "" : "s")
                                                  : wz_changed ? "Changes are not applied yet."
                                                               : "");
        p_status->text_style.color = errors && !m_question ? ui_theme::k_error : ui_theme::k_accent;
    }
    if (m_question) {
        // The answer takes Apply's place, away from the buttons that ask, so a double click cannot answer.
        dom_button_set(tree, m_reset_all, {.wz_hidden = true});
        dom_button_set(tree, m_revert, {.label = U"Cancel", .on_click = [this] { dismiss(); }});
        dom_button_set(tree, m_apply_button, {.label = m_question->label, .on_click = [this] {
                                                  const auto run = std::move(m_question->run);
                                                  m_focus        = m_question->source;
                                                  m_question.reset();
                                                  run();
                                              }});
        return;
    }
    const bool wz_graphics = m_selected_panel == settings_panel_kind::graphics;
    dom_button_set(tree, m_reset_all, {.label = U"Reset all", .on_click = [this, wz_graphics] {
                                           if (wz_graphics)
                                               ask("Reset every graphics setting to its default?", U"Reset all", m_reset_all, [this] { m_graphics_settings_panel.reset_all(); });
                                           else
                                               ask("Reset every command to its default bindings?", U"Reset all", m_reset_all, [this] { m_control_settings_panel.reset_all(); });
                                       },
                                       .wz_enabled = wz_graphics ? !m_graphics_settings_panel.wz_default() : !m_control_settings_panel.wz_default()});
    dom_button_set(tree, m_revert, {.label = U"Revert", .on_click = [this] {
                                        ask("Discard the changes not applied yet?", U"Discard", m_revert, [this] {
                                            m_graphics_settings_panel.revert();
                                            m_control_settings_panel.revert();
                                        });
                                    },
                                    .wz_enabled = wz_changed});
    dom_button_set(tree, m_apply_button, {.label = U"Apply", .on_click = [this] {
                                              m_graphics_settings_panel.apply();
                                              m_control_settings_panel.apply();
                                          },
                                          .wz_enabled = wz_changed && errors == 0});
}

auto settings_window::hide(dom_interaction_state& interaction) -> void {
    if (m_selected_panel == settings_panel_kind::control && m_p_tree && m_p_tree->get(m_window.frame()))
        m_control_settings_panel.leave();
    m_control_settings_panel.hide();
    m_question.reset();
    m_focus.reset();
    if (!m_p_tree || !m_p_tree->get(m_window.frame()))
        return;
    interaction.reset(*m_p_tree);
    m_p_tree->destroy(m_window.frame());
    m_window.cancel_drag();
}

auto settings_window::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    m_window.create(tree, parent, U"Settings", std::nullopt, {.on_close = [this] { open = false; }, .wz_maximizable = true});
    tree.get(m_window.content())->scope = static_cast<int>(input::scope_id::settings);
    const auto panel                    = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    const auto columns                  = dom_row(tree, panel, {.flex_grow = 1});
    m_nav.create(tree, columns, {.width_mode = dom_size_mode::fixed, .width = k_nav_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_panel_area      = dom_row(tree, columns, {.flex_grow = 1});
    const auto footer = dom_row(tree, panel);
    m_status          = caption(tree, footer, "", ui_theme::k_accent);
    m_reset_all       = dom_button(tree, footer, {}, fit());
    m_revert          = dom_button(tree, footer, {}, fit());
    m_apply_button    = dom_button(tree, footer, {}, fit());
    m_control_settings_panel.show(tree, *m_p_controls);
    m_wz_stale_nav = m_wz_stale_panel_area = true;
    m_window.layout(tree, extent);
}

auto settings_window::fill_nav() -> void {
    auto&      tree    = *m_p_tree;
    const auto content = m_nav.content();
    clear(tree, content);
    const auto graphics = list_item(tree, content, "Graphics", "", ui_theme::k_text, m_selected_panel == settings_panel_kind::graphics, "nav/graphics", [this] { select_panel(settings_panel_kind::graphics); });
    dom_leading_slot(tree, graphics, k_arrow_width);
    m_control_settings_panel.fill_nav(content, m_selected_panel == settings_panel_kind::control, [this] { select_panel(settings_panel_kind::control); });
}

auto settings_window::select_panel(settings_panel_kind kind) -> void {
    m_wz_stale_nav = true;
    if (kind == m_selected_panel)
        return;
    if (m_selected_panel == settings_panel_kind::control)
        m_control_settings_panel.leave();
    m_selected_panel      = kind;
    m_wz_stale_panel_area = true;
}

auto settings_window::fill_panel_area() -> void {
    auto& tree = *m_p_tree;
    clear(tree, m_panel_area);
    switch (m_selected_panel) {
    case settings_panel_kind::graphics:
        m_graphics_settings_panel.build(tree, m_panel_area, *m_p_atlas);
        break;
    case settings_panel_kind::control:
        m_control_settings_panel.build(m_panel_area);
        break;
    }
}

auto settings_window::ask(std::string text, std::u32string label, handle_dom_node source, std::function<void()> run) -> void {
    m_question = question{std::move(text), std::move(label), source, std::move(run)};
    m_focus    = m_revert;
}

auto settings_window::dismiss() -> bool {
    if (m_question) {
        m_focus = m_question->source;
        m_question.reset();
        return true;
    }
    return m_selected_panel == settings_panel_kind::control && m_control_settings_panel.dismiss();
}
