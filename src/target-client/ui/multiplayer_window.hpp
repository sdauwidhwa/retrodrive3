#pragma once

#include "network/host_status_query.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_text_field.hpp"
#include "ui/floating_window.hpp"
#include <filesystem>

// Saved remote hosts and direct connect, stored in <config>/saved_remote_hosts.json. Each host is
// queried for its status when the window opens and on Refresh.
class multiplayer_window {
public:
    struct join_request {
        std::string address;
        std::string player_profile;
    };
    bool open{};

    // Reads the saved remote hosts and queries them.
    auto show(const std::filesystem::path& config) -> void;
    auto prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void;
    // Writes the saved remote hosts if they changed.
    auto hide(dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }
    auto take_request() -> std::optional<join_request> { return std::exchange(m_request, std::nullopt); }
    auto take_cancel() -> bool { return std::exchange(m_wz_cancel_requested, false); }
    // The address being joined, shown with Cancel; empty when not joining.
    auto set_joining(std::string address) -> void { m_joining = std::move(address); }
    // Shown in the footer, for a join that failed.
    auto set_problem(std::string text) -> void { m_problem = std::move(text); }

    struct saved_remote_host {
        std::string name, address, player_profile;
    };
    struct saved_remote_hosts {
        std::vector<saved_remote_host> hosts;
        saved_remote_host              direct_connect; // Its name is unused.
    };

private:
    struct host_status {
        std::unique_ptr<net::host_status_query> query;
        std::string                             address; // Queried.
        bool                                    wz_answer_shown{};
    };

    // Entry 0 is direct connect, then the saved hosts.
    auto entry(size_t index) -> saved_remote_host& { return index ? m_hosts.hosts[index - 1] : m_hosts.direct_connect; }
    auto entry_count() const -> size_t { return m_hosts.hosts.size() + 1; }
    auto refresh() -> void;
    auto save() -> void;
    auto select(size_t index) -> void;
    auto join() -> void;
    auto join_problem() -> std::string_view;
    auto status_summary(size_t index) -> std::pair<std::string, glm::vec4>;
    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto fill_list() -> void;
    auto fill_detail() -> void;
    auto fill_status() -> void;

    std::filesystem::path          m_file;
    saved_remote_hosts             m_hosts;
    std::vector<host_status>       m_v_status; // Parallel to the entries.
    size_t                         m_selected{};
    bool                           m_wz_changed{};
    dom_tree*                      m_p_tree{};
    const graphics::unifont_atlas* m_p_atlas{};
    floating_window                m_window;
    dom_scroll_view                m_list, m_detail_view;
    dom_text_field                 m_name, m_address, m_profile;
    handle_dom_node                m_detail, m_status_block, m_footer_status, m_add, m_refresh, m_confirm;
    bool                           m_wz_list_stale{}, m_wz_detail_stale{}, m_wz_status_stale{};
    std::optional<join_request>    m_request;
    bool                           m_wz_cancel_requested{};
    std::string                    m_joining;
    std::string                    m_problem;
};
