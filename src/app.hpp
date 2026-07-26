#pragma once

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

class path_config {
public:
    using path_t = std::filesystem::path;

    std::vector<path_t> assets;
    std::vector<path_t> shaders;
    std::vector<path_t> logs;
    std::vector<path_t> config;
    std::vector<path_t> saved_game;

    void fill_default() {
        auto pwd = std::filesystem::current_path();

        auto first_existing = [](std::span<const path_t> candidates, path_t fallback) {
            for (const auto& candidate : candidates) {
                if (std::filesystem::exists(candidate)) {
                    return candidate;
                }
            }
            return fallback;
        };

        if (assets.empty()) {
            const std::array candidates{
                pwd / "assets",
                pwd.parent_path() / "assets",
                pwd.parent_path().parent_path() / "assets",
            };
            assets.push_back(first_existing(candidates, pwd / "assets"));
        }

        if (shaders.empty()) {
            const std::array candidates{
                pwd / "src" / "engine" / "graphics" / "shaders",
                pwd / "shaders",
                pwd.parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path() / "shaders",
                pwd.parent_path().parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path().parent_path() / "shaders",
            };
            shaders.push_back(first_existing(candidates, pwd / "shaders"));
        }

        if (logs.empty()) {
            // Unlike assets/shaders (search for an existing directory), this is a *write*
            // directory the engine creates for itself — one sensible default, no candidate
            // search. First real consumer: engine/log and engine/perf's per-thread output files.
            logs.push_back(pwd / "logs");
        }
        {
            std::error_code error_code;
            std::filesystem::create_directories(logs.front(), error_code); // best-effort; a failure here is not fatal to startup
        }
    }
};

class application {
public:
    static auto initialize(int argc, const char** argv) -> application&;
    static auto instance() -> application&;
    static auto wz_is_initialized() noexcept -> bool;
    static auto shutdown() noexcept -> void;

    application(const application&)                    = delete;
    application(application&&)                         = delete;
    auto operator=(const application&) -> application& = delete;
    auto operator=(application&&) -> application&      = delete;
    ~application()                                     = default;

    void run();

private:
    application() = default;

    void parse_and_save_process_args(int argc, const char** argv);

    path_config              paths;
    std::vector<std::string> args;
};
