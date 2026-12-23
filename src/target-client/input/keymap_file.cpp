#include "input/keymap_file.hpp"
#include "utils/serial/json.hpp"
#include <fmt/format.h>
#include <fstream>
#include <sstream>

namespace input {
namespace {
struct stored_term {
    float                    scale{1};
    std::vector<std::string> entries;
};
struct stored_motion {
    std::string source;
    float       scale{1};
};
struct stored_binding {
    std::string                action;
    std::vector<std::string>   entries;
    std::vector<stored_term>   terms;
    std::vector<stored_motion> motions;
    binding::shape             axis;
};
struct stored_keymap {
    std::vector<stored_binding> bindings;
    float                       hold_seconds{0.3f}, repeat_delay{0.4f}, repeat_interval{0.06f};
};

auto entries_to_text(const std::vector<binding::entry>& entries) -> std::vector<std::string> {
    std::vector<std::string> out;
    for (const auto& entry : entries)
        out.push_back(entry_text(entry));
    return out;
}

auto entries_from_text(const std::vector<std::string>& texts, std::string_view action, std::vector<std::string>& problems) -> std::vector<binding::entry> {
    std::vector<binding::entry> out;
    for (const auto& text : texts)
        if (auto entry = entry_parse(text))
            out.push_back(std::move(*entry));
        else
            problems.push_back(fmt::format("{}: cannot read binding \"{}\"", action, text));
    return out;
}
}

auto keymap_to_json(const keymap& settings) -> std::string {
    stored_keymap stored{.hold_seconds = settings.hold_seconds, .repeat_delay = settings.repeat_delay, .repeat_interval = settings.repeat_interval};
    for (const auto& [action, value] : settings.overrides) {
        auto& item = stored.bindings.emplace_back(action, entries_to_text(value.entries));
        for (const auto& term : value.terms)
            item.terms.push_back({term.scale, entries_to_text(term.entries)});
        for (const auto& motion : value.motions)
            item.motions.push_back({std::string{motion_name(motion.source)}, motion.scale});
        item.axis = value.axis;
    }
    return serial::to_json(stored);
}

auto keymap_from_json(std::string_view text, std::vector<std::string>& problems) -> keymap {
    const auto stored = serial::from_json<stored_keymap>(text);
    keymap     out{.hold_seconds = stored.hold_seconds, .repeat_delay = stored.repeat_delay, .repeat_interval = stored.repeat_interval};
    for (const auto& item : stored.bindings) {
        binding value{.entries = entries_from_text(item.entries, item.action, problems), .axis = item.axis};
        for (const auto& term : item.terms)
            value.terms.push_back({term.scale, entries_from_text(term.entries, item.action, problems)});
        for (const auto& motion : item.motions)
            if (const auto source = motion_parse(motion.source))
                value.motions.push_back({*source, motion.scale});
            else
                problems.push_back(fmt::format("{}: unknown motion \"{}\"", item.action, motion.source));
        out.overrides.insert_or_assign(item.action, std::move(value));
    }
    return out;
}

auto keymap_load(const std::filesystem::path& file, std::vector<std::string>& problems) -> keymap {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::stringstream text;
    text << in.rdbuf();
    return keymap_from_json(text.str(), problems);
}

auto keymap_save(const std::filesystem::path& file, const keymap& settings) -> void {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << keymap_to_json(settings);
    if (!out)
        throw std::runtime_error(fmt::format("cannot write {}", file.string()));
}
}
