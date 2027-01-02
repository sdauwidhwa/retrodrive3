#include "ui/multiplayer_menu_page.hpp"
#include "gameplay/player_identity.hpp"
#include "log/log.hpp"
#include "runtime/build_compatibility.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/platform_specific.hpp"
#include "utils/serial/json.hpp"
#include <fmt/format.h>
#include <fstream>
#include <sstream>

namespace {
constexpr float k_label_width{130}, k_list_width{260};

auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, parent);
}

auto no_space(char32_t codepoint) -> char32_t { return codepoint > U' ' && codepoint != U'\x7F' && codepoint != U'\u3000' ? codepoint : 0; }
auto no_control(char32_t codepoint) -> char32_t { return codepoint >= U' ' && codepoint != U'\x7F' ? codepoint : 0; }

auto profile_or_default(const multiplayer_menu_page::saved_remote_host& host) -> std::string {
    return host.player_profile.empty() ? std::string{k_default_player_profile} : host.player_profile;
}
}

auto multiplayer_menu_page::show(const std::filesystem::path& config) -> void {
    m_file       = config / "saved_remote_hosts.json";
    m_hosts      = {};
    m_wz_changed = false;
    std::ifstream in(m_file, std::ios::binary);
    if (in)
        try {
            std::stringstream contents;
            contents << in.rdbuf();
            m_hosts = serial::from_json<saved_remote_hosts>(contents.str());
        } catch (const std::exception& error) {
            log_warn("{}: {}", path_utf8(m_file), error.what());
        }
    m_name.placeholder = U"Unnamed host";
    m_name.max_length  = 48;
    m_name.on_change   = [this] {
        entry(m_selected).name = to_utf8(m_name.text());
        m_wz_changed = m_wz_list_stale = true;
    };
    m_address.placeholder = U"host:port";
    m_address.max_length  = 255;
    m_address.filter      = no_space;
    m_address.on_change   = [this] {
        entry(m_selected).address = to_utf8(m_address.text());
        m_problem.clear();
        m_wz_changed = m_wz_list_stale = m_wz_status_stale = true;
    };
    m_profile.placeholder = to_u32string(k_default_player_profile);
    m_profile.max_length  = k_player_profile_bytes_maximum;
    m_profile.filter      = no_control;
    m_profile.on_change   = [this] {
        entry(m_selected).player_profile = to_utf8(m_profile.text());
        m_problem.clear();
        m_wz_changed = true;
    };
    m_name.on_submit = m_address.on_submit = m_profile.on_submit = [this] { join(); };
    m_problem.clear();
    refresh();
    m_list.scroll_to_top();
    select(m_hosts.hosts.empty() ? 0 : 1);
}

auto multiplayer_menu_page::refresh() -> void {
    m_v_status.resize(entry_count());
    for (size_t i = 0; i < entry_count(); ++i) {
        auto& status   = m_v_status[i];
        status.address = entry(i).address;
        status.query.reset();
        status.wz_answer_shown = false;
        if (net::endpoint_problem(status.address).empty())
            status.query = std::make_unique<net::host_status_query>(status.address);
    }
    m_wz_list_stale = m_wz_status_stale = true;
}

auto multiplayer_menu_page::save() -> void {
    if (!std::exchange(m_wz_changed, false))
        return;
    try {
        std::filesystem::create_directories(m_file.parent_path());
        const auto staged = std::filesystem::path{m_file}.concat(".tmp");
        {
            std::ofstream out(staged, std::ios::binary | std::ios::trunc);
            out << serial::to_json(m_hosts);
            if (!out.flush())
                throw std::runtime_error("could not write");
        }
        replace_file(staged, m_file);
    } catch (const std::exception& error) {
        log_warn("{}: {}", path_utf8(m_file), error.what());
    }
}

auto multiplayer_menu_page::select(size_t index) -> void {
    m_selected        = std::min(index, entry_count() - 1);
    const auto& shown = entry(m_selected);
    m_name.set_text(to_u32string(shown.name));
    m_address.set_text(to_u32string(shown.address));
    m_profile.set_text(to_u32string(shown.player_profile));
    m_detail_view.scroll_to_top();
    m_wz_list_stale = m_wz_detail_stale = true;
}

auto multiplayer_menu_page::join_problem() -> std::string_view {
    const auto& shown = entry(m_selected);
    if (shown.address.empty())
        return "Enter the host's address as host:port.";
    if (const auto problem = net::endpoint_problem(shown.address); !problem.empty())
        return problem;
    if (!valid_player_profile(profile_or_default(shown)))
        return "The player profile takes 1 to 32 bytes of text.";
    return {};
}

auto multiplayer_menu_page::join() -> void {
    if (!m_joining.empty() || !join_problem().empty())
        return;
    save();
    m_problem.clear();
    m_request = join_request{entry(m_selected).address, profile_or_default(entry(m_selected))};
}

auto multiplayer_menu_page::status_summary(size_t index) -> std::pair<std::string, glm::vec4> {
    const auto& address = entry(index).address;
    const auto& status  = m_v_status[index];
    if (address.empty())
        return {"No address", ui_theme::k_text_muted};
    if (!net::endpoint_problem(address).empty())
        return {"Invalid address", ui_theme::k_error};
    if (status.address != address || !status.query)
        return {"Refresh to query", ui_theme::k_text_muted};
    const auto* answer = status.query->answer();
    if (!answer)
        return {"Querying...", ui_theme::k_text_muted};
    if (!answer->status)
        return {"No answer", ui_theme::k_error};
    if (!same_build(answer->status->build))
        return {"Different build", ui_theme::k_error};
    return {fmt::format("{} online, {} ms", answer->status->players_connected, answer->latency.count()), ui_theme::k_text_muted};
}

auto multiplayer_menu_page::prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree  = &tree;
    m_p_atlas = &atlas;
    if (!tree.get(m_root))
        rebuild(parent, interaction);
    for (auto& status : m_v_status)
        if (status.query && status.query->answer() && !std::exchange(status.wz_answer_shown, true))
            m_wz_list_stale = m_wz_status_stale = true;
    if (std::exchange(m_wz_list_stale, false))
        fill_list();
    if (std::exchange(m_wz_detail_stale, false)) {
        fill_detail();
        m_wz_status_stale = true;
    }
    if (std::exchange(m_wz_status_stale, false))
        fill_status();
    if (auto* p_status = tree.get(m_footer_status)) {
        p_status->text             = to_u32string(!m_joining.empty() ? fmt::format("Joining {}...", m_joining) : !m_problem.empty() ? m_problem
                                                                                                                                    : std::string{join_problem()});
        p_status->text_style.color = m_joining.empty() ? ui_theme::k_error : ui_theme::k_text;
    }
    dom_button_set(tree, m_add, {.label = U"Add host", .on_click = [this] {
                                     m_hosts.hosts.push_back({.name = "New host"});
                                     m_v_status.emplace_back();
                                     m_wz_changed = true;
                                     select(entry_count() - 1);
                                 },
                                 .wz_enabled = m_joining.empty()});
    dom_button_set(tree, m_refresh, {.label = U"Refresh", .on_click = [this] { refresh(); }});
    if (m_joining.empty())
        dom_button_set(tree, m_confirm, {.label = U"Join", .on_click = [this] { join(); }, .wz_enabled = join_problem().empty()});
    else
        dom_button_set(tree, m_confirm, {.label = U"Cancel", .on_click = [this] { m_wz_cancel_requested = true; }});
}

auto multiplayer_menu_page::hide(dom_interaction_state& interaction) -> void {
    save();
    if (m_p_tree && m_p_tree->get(m_root)) {
        interaction.reset(*m_p_tree);
        m_p_tree->destroy(m_root);
    }
    m_root = {};
}

auto multiplayer_menu_page::rebuild(handle_dom_node parent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    m_root           = tree.create_box({.flex_grow = 1}, parent);
    const auto panel = dom_panel(tree, m_root, {.flex_grow = 1});
    const auto body  = dom_row(tree, panel, {.flex_grow = 1});
    m_list.create(tree, body, {.width_mode = dom_size_mode::fixed, .width = k_list_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_detail_view.create(tree, body, {.flex_grow = 1});
    m_detail                               = m_detail_view.content();
    tree.get(m_detail)->style.gap          = ui_theme::k_gap;
    tree.get(m_detail)->style.padding_left = ui_theme::k_gap;
    const auto footer                      = dom_row(tree, panel);
    m_footer_status                        = dom_caption(tree, footer, "", ui_theme::k_error);
    m_add                                  = dom_button(tree, footer, {}, dom_fit());
    m_refresh                              = dom_button(tree, footer, {}, dom_fit());
    m_confirm                              = dom_button(tree, footer, {}, dom_fit());
    m_wz_list_stale = m_wz_detail_stale = true;
}

auto multiplayer_menu_page::fill_list() -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_list.content());
    for (size_t i = 0; i < entry_count(); ++i) {
        const auto [summary, color] = status_summary(i);
        const auto label            = i == 0 ? std::string{"Direct connect"} : entry(i).name.empty() ? std::string{"Unnamed host"}
                                                                                                     : entry(i).name;
        dom_list_item(tree, m_list.content(), label, entry(i).address.empty() ? summary : fmt::format("{}  {}", entry(i).address, summary), i == m_selected, i == 0 ? "direct" : fmt::format("host/{}", i), [this, i] { select(i); }, color);
    }
}

auto multiplayer_menu_page::fill_detail() -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_detail);
    const auto field = [&](std::string_view label, dom_text_field& value, std::string_view key, std::string_view detail) {
        const auto row = dom_row(tree, m_detail);
        dom_caption(tree, row, label, ui_theme::k_text, k_label_width);
        tree.get(value.create(tree, row, *m_p_atlas, {.flex_grow = 1}))->key = dom_key(key);
        if (!detail.empty())
            text(tree, m_detail, detail, ui_theme::k_text_muted);
    };
    if (m_selected == 0)
        text(tree, m_detail, "Join a host without saving it. The address and profile are kept for next time.", ui_theme::k_text_muted);
    else
        field("Name", m_name, "name", "");
    field("Address", m_address, "address", "An IPv4 address or DNS name, then a colon and the port.");
    field("Player profile", m_profile, "profile", "The player you join as. Your client key with each profile name is a separate player on a host.");
    m_status_block = tree.create_box({.gap = ui_theme::k_gap}, m_detail);
    if (m_selected > 0) {
        const auto row = dom_row(tree, m_detail);
        dom_button(tree, row, {.label = U"Delete host", .on_click = [this] {
                                   m_hosts.hosts.erase(m_hosts.hosts.begin() + static_cast<ptrdiff_t>(m_selected - 1));
                                   m_v_status.erase(m_v_status.begin() + static_cast<ptrdiff_t>(m_selected));
                                   m_wz_changed = true;
                                   select(m_selected);
                               },
                               .wz_enabled = m_joining.empty()},
                   dom_fit());
    }
}

auto multiplayer_menu_page::fill_status() -> void {
    auto& tree = *m_p_tree;
    if (!tree.get(m_status_block))
        return;
    dom_clear_children(tree, m_status_block);
    const auto& status = m_v_status[m_selected];
    const auto* answer = status.query && status.address == entry(m_selected).address ? status.query->answer() : nullptr;
    if (!answer || !answer->status) {
        const auto [summary, color] = status_summary(m_selected);
        text(tree, m_status_block, answer ? fmt::format("No answer: {}", answer->problem) : summary, color);
        return;
    }
    const auto& shown = *answer->status;
    text(tree, m_status_block, fmt::format("World: {}", shown.world_name.empty() ? "unnamed" : shown.world_name));
    text(tree, m_status_block, fmt::format("Players online: {}", shown.players_connected));
    text(tree, m_status_block, fmt::format("Latency: {} ms", answer->latency.count()));
    if (same_build(shown.build))
        text(tree, m_status_block, "Build: the same as yours.", ui_theme::k_text_muted);
    else
        text(tree, m_status_block, fmt::format("Build: {}, not yours; joining needs the same build.", shown.build.substr(0, 12)), ui_theme::k_error);
}
