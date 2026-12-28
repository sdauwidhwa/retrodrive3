#include "network/server_scripts.hpp"
#include "log/log.hpp"
#include "network/protocol.hpp"
#include "utils/serial/json.hpp"
#include "webassembly/webassembly_math.hpp"
#include <fmt/ranges.h>
#include <fstream>
#include <ranges>

namespace net {
namespace {
constexpr size_t k_script_bytes_maximum = 16u << 20;
constexpr size_t k_lines_per_run        = 8;

auto read_file(const std::filesystem::path& path) -> std::vector<uint8_t> {
    std::ifstream file(path, std::ios::binary);
    if (!file || std::filesystem::file_size(path) > k_script_bytes_maximum)
        throw std::runtime_error("unreadable or larger than 16 MiB");
    return {std::istreambuf_iterator<char>(file), {}};
}
auto valid_script_name(std::string_view name) -> bool {
    return !name.empty() && name.size() <= 32 && std::ranges::all_of(name, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}
auto permission_name(server_script_permission permission) -> std::string_view {
    switch (permission) {
    case server_script_permission::read_factions:
        return "read_factions";
    }
    return "unknown";
}
}

server_scripts::server_scripts()  = default;
server_scripts::~server_scripts() = default;

auto server_script_caller(const player_identity& identity) -> std::string {
    std::string text;
    for (const auto byte : identity.key)
        text += fmt::format("{:02x}", byte);
    return text + "/" + identity.profile;
}

auto server_scripts::load(const std::filesystem::path& world_directory) -> void {
    m_scripts.clear();
    const auto      directory = world_directory / "server_scripts";
    std::error_code missing;
    if (!std::filesystem::is_directory(directory, missing))
        return;
    server_script_permissions permissions;
    if (const auto file = directory / "permissions.json"; std::filesystem::exists(file))
        try {
            std::ifstream stream(file, std::ios::binary);
            permissions = serial::from_json<server_script_permissions>(std::string{std::istreambuf_iterator<char>(stream), {}});
        } catch (const std::exception& error) {
            log_error("server scripts: {} ignored: {}", file.string(), error.what());
        }
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto& path = entry.path();
        if (path.extension() != ".wasm")
            continue;
        const auto name = path.stem().string();
        if (!valid_script_name(name)) {
            log_warn("server scripts: {} left out: a name needs 1 to 32 of a-z, 0-9 and _", path.string());
            continue;
        }
        try {
            const auto code    = read_file(path);
            auto&      script  = m_scripts[name];
            script.module      = std::make_unique<webassembly_module>(code);
            const auto granted = permissions.find(name);
            if (granted != permissions.end())
                script.granted = granted->second;
            log_info("server scripts: /{} loaded, permissions: {}", name, fmt::join(script.granted | std::views::transform(permission_name), ", "));
        } catch (const std::exception& error) {
            m_scripts.erase(name);
            log_warn("server scripts: {} left out: {}", path.string(), error.what());
        }
    }
}

auto server_scripts::names() const -> std::vector<std::string> {
    std::vector<std::string> out;
    for (const auto& [name, script] : m_scripts)
        out.push_back(name);
    return out;
}

auto server_scripts::run(std::string_view name, std::string_view caller, std::string_view arguments, const game_state& game) -> std::vector<server_script_line> {
    const auto found = m_scripts.find(name);
    if (found == m_scripts.end()) {
        const auto all = names();
        return {{.text = all.empty() ? fmt::format("No server script named /{}; this world has none.", name) : fmt::format("No server script named /{}. Scripts: /{}", name, fmt::join(all, ", /"))}};
    }
    auto& script = found->second;
    if (script.wz_disabled)
        return {{.text = fmt::format("/{} is disabled after a fault until the world loads again.", name)}};
    std::vector<server_script_line>         lines;
    std::optional<server_script_permission> missing;
    const auto                              fill = [](webassembly_caller& caller, std::string_view text, uint32_t buffer, uint32_t capacity) -> uint32_t {
        caller.write(buffer, std::as_bytes(std::span{text.data(), std::min<size_t>(text.size(), capacity)}));
        return static_cast<uint32_t>(text.size());
    };
    const auto say = [&](webassembly_caller& caller, uint32_t text, uint32_t length, bool wz_broadcast) {
        if (length > k_chat_text_bytes_maximum)
            throw webassembly_error("chat text longer than 512 bytes");
        auto bytes = caller.read_array<char>(text, length);
        auto line  = std::string{bytes.begin(), bytes.end()};
        if (!valid_chat_text(line))
            throw webassembly_error("chat text must be valid UTF-8 of 1 to 512 bytes without control characters");
        if (lines.size() >= k_lines_per_run)
            throw webassembly_error("more than 8 chat lines in one run");
        lines.push_back({wz_broadcast, std::move(line)});
    };
    const auto require = [&](server_script_permission permission) {
        if (!std::ranges::contains(script.granted, permission)) {
            missing = permission;
            throw webassembly_error("permission not granted");
        }
    };
    auto hosts = webassembly_math_functions();
    hosts.push_back(make_webassembly_host_function("retrodrive", "caller", [&](webassembly_caller& context, uint32_t buffer, uint32_t capacity) { return fill(context, caller, buffer, capacity); }));
    hosts.push_back(make_webassembly_host_function("retrodrive", "arguments", [&](webassembly_caller& context, uint32_t buffer, uint32_t capacity) { return fill(context, arguments, buffer, capacity); }));
    hosts.push_back(make_webassembly_host_function("retrodrive", "reply", [&](webassembly_caller& context, uint32_t text, uint32_t length) { say(context, text, length, false); }));
    hosts.push_back(make_webassembly_host_function("retrodrive", "broadcast", [&](webassembly_caller& context, uint32_t text, uint32_t length) { say(context, text, length, true); }));
    hosts.push_back(make_webassembly_host_function("retrodrive", "player_faction_count", [&]() -> uint32_t {
        require(server_script_permission::read_factions);
        const auto roster = game.factions();
        return static_cast<uint32_t>(std::ranges::count_if(roster.factions, [](const faction_state& faction) { return !faction.wz_npc; }));
    }));
    try {
        (void)script.module->call("retrodrive_command", {}, hosts, {});
    } catch (const std::exception& error) {
        if (missing)
            return {{.text = fmt::format("/{} needs the {} permission, which the server owner grants in the world's server_scripts/permissions.json.", name, permission_name(*missing))}};
        script.wz_disabled = true;
        log_warn("server scripts: /{} faulted and is disabled: {}", name, error.what());
        return {{.text = fmt::format("/{} faulted and is disabled until the world loads again: {}", name, error.what())}};
    }
    return lines;
}
}
