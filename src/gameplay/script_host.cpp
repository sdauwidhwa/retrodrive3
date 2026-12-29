#include "gameplay/script_host.hpp"
#include "gameplay/chat_text.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_content.hpp"
#include "log/log.hpp"
#include "utils/serial/json.hpp"
#include "webassembly/webassembly_math.hpp"
#include <fmt/ranges.h>
#include <fstream>
#include <ranges>
#include <set>

namespace {
constexpr size_t           k_script_bytes_maximum = 16u << 20;
constexpr size_t           k_lines_per_run        = 8;
constexpr std::string_view k_command_export       = "retrodrive_command";

auto read_file(const std::filesystem::path& path) -> std::vector<uint8_t> {
    std::ifstream file(path, std::ios::binary);
    if (!file || std::filesystem::file_size(path) > k_script_bytes_maximum)
        throw std::runtime_error("unreadable or larger than 16 MiB");
    return {std::istreambuf_iterator<char>(file), {}};
}
auto valid_script_name(std::string_view name) -> bool {
    return !name.empty() && name.size() <= 32 && std::ranges::all_of(name, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}
auto read_permissions(const std::filesystem::path& file) -> script_permissions {
    if (!std::filesystem::exists(file))
        return {};
    std::ifstream stream(file, std::ios::binary);
    return serial::from_json<script_permissions>(std::string{std::istreambuf_iterator<char>(stream), {}});
}
auto world_permissions_file(const std::filesystem::path& world_directory) -> std::filesystem::path { return world_directory / "server_scripts" / "permissions.json"; }
}

script_host::script_host()  = default;
script_host::~script_host() = default;

auto script_caller(const player_identity& identity) -> std::string {
    std::string text;
    for (const auto byte : identity.key)
        text += fmt::format("{:02x}", byte);
    return text + "/" + identity.profile;
}

auto script_permission_name(script_permission permission) -> std::string_view {
    switch (permission) {
    case script_permission::read_factions:
        return "read_factions";
    }
    return "unknown";
}

auto requested_script_permissions(const compiled_game_content& content) -> script_permissions {
    script_permissions out;
    for (const auto& patch : *content.sources)
        if (!patch.directory.empty())
            for (auto& [name, permissions] : read_permissions(patch.directory / "scripts" / "permissions.json"))
                out[patch.id + ":" + name] = std::move(permissions);
    return out;
}

auto grant_script_permissions(const std::filesystem::path& world_directory, const script_permissions& permissions) -> void {
    if (permissions.empty())
        return;
    const auto file    = world_permissions_file(world_directory);
    auto       granted = read_permissions(file);
    for (const auto& [key, wanted] : permissions)
        for (const auto permission : wanted)
            if (!std::ranges::contains(granted[key], permission))
                granted[key].push_back(permission);
    std::filesystem::create_directories(file.parent_path());
    std::ofstream{file, std::ios::binary} << serial::readable_json(serial::to_json(granted));
}

auto script_host::load(const std::filesystem::path& world_directory) -> void {
    m_scripts.clear();
    script_permissions granted;
    try {
        granted = read_permissions(world_permissions_file(world_directory));
    } catch (const std::exception& error) {
        log_error("scripts: {} ignored: {}", world_permissions_file(world_directory).string(), error.what());
    }
    const auto add_folder = [&](const std::filesystem::path& directory, std::string_view prefix) {
        std::error_code missing;
        if (!std::filesystem::is_directory(directory, missing))
            return;
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::directory_iterator(directory))
            if (entry.path().extension() == ".wasm")
                files.push_back(entry.path());
        std::ranges::sort(files);
        for (const auto& path : files) {
            const auto name = path.stem().string();
            if (!valid_script_name(name)) {
                log_warn("scripts: {} left out: a name needs 1 to 32 of a-z, 0-9 and _", path.string());
                continue;
            }
            try {
                script added{.key = prefix.empty() ? name : fmt::format("{}:{}", prefix, name), .name = name, .module = std::make_unique<webassembly_module>(read_file(path))};
                if (const auto found = granted.find(added.key); found != granted.end())
                    added.granted = found->second;
                log_info("scripts: {} loaded, permissions: {}", added.key, fmt::join(added.granted | std::views::transform(script_permission_name), ", "));
                m_scripts.push_back(std::move(added));
            } catch (const std::exception& error) {
                log_warn("scripts: {} left out: {}", path.string(), error.what());
            }
        }
    };
    if (wz_game_content_active())
        for (const auto& patch : *game_content().sources)
            if (!patch.directory.empty())
                add_folder(patch.directory / "scripts", patch.id);
    add_folder(world_directory / "server_scripts", "");
}

auto script_host::command_names() const -> std::vector<std::string> {
    std::set<std::string> names;
    for (const auto& script : m_scripts)
        if (script.module->exports_function(k_command_export))
            names.insert(script.name);
    return {names.begin(), names.end()};
}

auto script_host::run_command(std::string_view name, std::string_view caller, std::string_view arguments, const game_state& game) -> std::vector<script_chat_line> {
    std::vector<script_chat_line> out;
    for (auto& script : m_scripts) {
        if (script.name != name || !script.module->exports_function(k_command_export))
            continue;
        const auto label = script.key == script.name ? fmt::format("/{}", name) : fmt::format("/{} ({})", name, script.key);
        if (script.wz_disabled) {
            out.push_back({.text = fmt::format("{} is disabled after a fault until the world loads again.", label)});
            continue;
        }
        std::vector<script_chat_line>    lines;
        std::optional<script_permission> missing;
        const auto                       fill = [](webassembly_caller& context, std::string_view text, uint32_t buffer, uint32_t capacity) -> uint32_t {
            context.write(buffer, std::as_bytes(std::span{text.data(), std::min<size_t>(text.size(), capacity)}));
            return static_cast<uint32_t>(text.size());
        };
        const auto say = [&](webassembly_caller& context, uint32_t text, uint32_t length, bool wz_broadcast) {
            if (length > k_chat_text_bytes_maximum)
                throw webassembly_error("chat text longer than 512 bytes");
            auto bytes = context.read_array<char>(text, length);
            auto line  = std::string{bytes.begin(), bytes.end()};
            if (!valid_chat_text(line))
                throw webassembly_error("chat text must be valid UTF-8 of 1 to 512 bytes without control characters");
            if (lines.size() >= k_lines_per_run)
                throw webassembly_error("more than 8 chat lines in one run");
            lines.push_back({wz_broadcast, std::move(line)});
        };
        const auto require = [&](script_permission permission) {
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
            require(script_permission::read_factions);
            const auto roster = game.factions();
            return static_cast<uint32_t>(std::ranges::count_if(roster.factions, [](const faction_state& faction) { return !faction.wz_npc; }));
        }));
        try {
            (void)script.module->call(k_command_export, {}, hosts, {});
            std::ranges::move(lines, std::back_inserter(out));
        } catch (const std::exception& error) {
            if (missing)
                out.push_back({.text = fmt::format("{} needs the {} permission, which the server owner grants under \"{}\" in the world's server_scripts/permissions.json.", label, script_permission_name(*missing), script.key)});
            else {
                script.wz_disabled = true;
                log_warn("scripts: {} faulted and is disabled: {}", script.key, error.what());
                out.push_back({.text = fmt::format("{} faulted and is disabled until the world loads again: {}", label, error.what())});
            }
        }
    }
    if (std::ranges::none_of(m_scripts, [&](const script& script) { return script.name == name && script.module->exports_function(k_command_export); })) {
        const auto all = command_names();
        out.push_back({.text = all.empty() ? fmt::format("No script answers /{}; this world has none.", name) : fmt::format("No script answers /{}. Commands: /{}", name, fmt::join(all, ", /"))});
    }
    return out;
}
