#include "gameplay/data_patch.hpp"
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fstream>
#include <ranges>
#include <set>
#include <sstream>

namespace {
std::vector<std::filesystem::path> v_data_directories;

constexpr std::array<std::string_view, k_game_data_catalog_count> k_catalog_files{"parts.json", "connections.json", "items.json", "actors.json", "deposit_resources.json"};
constexpr std::array<std::string_view, k_game_data_catalog_count> k_catalog_records{"part", "connection kind", "item", "actor", "deposit resource"};

struct entry_id {
    std::string id;
};

auto read_text(const std::filesystem::path& path) -> std::string {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot open " + path.string());
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// Replaces the file only once the new one is complete.
auto write_text(const std::filesystem::path& path, std::string_view text) -> void {
    auto temporary  = path;
    temporary      += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out.flush())
            throw std::runtime_error("cannot write " + temporary.string());
    }
    std::filesystem::rename(temporary, path);
}

auto read_entries(const std::filesystem::path& path) -> std::vector<data_patch_entry> {
    std::vector<data_patch_entry> entries;
    if (!std::filesystem::exists(path))
        return entries;
    const auto text = read_text(path);
    try {
        serial::json_reader in{.text = text};
        in.list('[', ']', [&] {
            in.skip_space();
            const auto start = in.offset;
            in.skip();
            const auto raw = std::string_view{text}.substr(start, in.offset - start);
            auto       id  = serial::from_json<entry_id>(raw).id;
            if (id.empty())
                in.fail("an entry has no id");
            entries.push_back({std::move(id), serial::compact_json(raw)});
        });
        if (in.peek() != '\0')
            in.fail("trailing data");
    } catch (const serial::error& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
    return entries;
}
}

auto set_game_data_directories(std::vector<std::filesystem::path> directories) -> void { v_data_directories = std::move(directories); }

auto valid_data_patch_id(std::string_view id) -> bool {
    return !id.empty() && std::ranges::all_of(id, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

auto data_patch_owner(std::string_view record_id) -> std::string_view {
    const auto colon = record_id.find(':');
    return colon == std::string_view::npos ? std::string_view{} : record_id.substr(0, colon);
}

auto available_data_patches() -> std::vector<std::string> {
    std::set<std::string> found;
    for (const auto& directory : v_data_directories) {
        std::error_code error;
        for (const auto& item : std::filesystem::directory_iterator(directory, error)) {
            const auto name = item.path().filename().string();
            if (valid_data_patch_id(name) && std::filesystem::exists(item.path() / k_data_patch_manifest_file))
                found.insert(name);
        }
    }
    std::vector<std::string> ids{std::string{k_root_data_patch}};
    for (const auto& id : found)
        if (id != k_root_data_patch)
            ids.push_back(id);
    return ids;
}

auto serial_valid(const data_patch& value) -> bool { return valid_data_patch_id(value.id) && value.directory.empty(); }

auto new_game_load_order(std::span<const std::string> chosen) -> std::vector<std::string> {
    std::vector<std::string> order{std::string{k_root_data_patch}};
    for (const auto& id : chosen)
        if (!std::ranges::contains(order, id))
            order.push_back(id);
    return order;
}

auto read_data_patch(std::string_view id) -> data_patch {
    if (!valid_data_patch_id(id))
        throw std::runtime_error(fmt::format("invalid data patch ID \"{}\": want a-z, 0-9 and _", id));
    const auto found = std::ranges::find_if(v_data_directories, [&](const auto& directory) { return std::filesystem::is_directory(directory / id); });
    if (found == v_data_directories.end())
        throw std::runtime_error(fmt::format("no data directory holds the data patch {} (searched {}; --path-data adds directories)", id, fmt::join(v_data_directories | std::views::transform([](const auto& directory) { return directory.string(); }), ", ")));
    return read_data_patch_directory(*found / id);
}

auto read_data_patch_directory(const std::filesystem::path& directory) -> data_patch {
    data_patch patch{.id = directory.filename().string(), .directory = directory};
    const auto manifest = patch.directory / k_data_patch_manifest_file;
    try {
        patch.manifest = serial::from_json<data_patch_manifest>(read_text(manifest), true);
    } catch (const serial::error& error) {
        throw std::runtime_error(manifest.string() + ": " + error.what());
    }
    for (size_t i = 0; i < k_game_data_catalog_count; ++i)
        patch.catalogs[i] = read_entries(patch.directory / k_catalog_files[i]);
    return patch;
}

auto write_data_patch(data_patch& patch) -> void {
    if (patch.directory.empty()) {
        if (v_data_directories.empty())
            throw std::runtime_error("no data directory to create the data patch in");
        patch.directory = v_data_directories.front() / patch.id;
    }
    std::filesystem::create_directories(patch.directory);
    write_text(patch.directory / k_data_patch_manifest_file, serial::readable_json(serial::to_json(patch.manifest)));
    for (size_t i = 0; i < k_game_data_catalog_count; ++i) {
        const auto  path    = patch.directory / k_catalog_files[i];
        const auto& entries = patch.catalogs[i];
        if (entries.empty() && !std::filesystem::exists(path))
            continue;
        std::string compact{"["};
        for (const auto& entry : entries) {
            if (compact.size() > 1)
                compact += ',';
            compact += entry.json;
        }
        write_text(path, serial::readable_json(compact + ']'));
    }
}

auto check_load_order(std::span<const data_patch> load_order) -> void {
    if (load_order.empty() || load_order.front().id != k_root_data_patch)
        throw std::runtime_error(fmt::format("the data patch {} must load first", k_root_data_patch));
    for (size_t i = 0; i < load_order.size(); ++i) {
        const auto& patch = load_order[i];
        if (!valid_data_patch_id(patch.id))
            throw std::runtime_error(fmt::format("invalid data patch ID \"{}\": want a-z, 0-9 and _", patch.id));
        for (size_t j = 0; j < i; ++j)
            if (load_order[j].id == patch.id)
                throw std::runtime_error(fmt::format("the data patch {} loads twice", patch.id));
        for (const auto& dependency : patch.manifest.dependencies)
            if (std::ranges::none_of(load_order.first(i), [&](const auto& earlier) { return earlier.id == dependency; }))
                throw std::runtime_error(fmt::format("the data patch {} depends on {}, which does not load before it", patch.id, dependency));
    }
}

auto data_patch_closure(std::span<const data_patch> load_order, size_t patch) -> std::vector<bool> {
    std::vector<bool>   v_closure(load_order.size());
    std::vector<size_t> pending{patch};
    while (!pending.empty()) {
        const auto current = pending.back();
        pending.pop_back();
        for (const auto& dependency : load_order[current].manifest.dependencies)
            for (size_t i = 0; i < current; ++i)
                if (load_order[i].id == dependency && !v_closure[i]) {
                    v_closure[i] = true;
                    pending.push_back(i);
                }
    }
    return v_closure;
}

auto merge_data_patches(std::span<const data_patch> load_order) -> compiled_game_content {
    check_load_order(load_order);
    compiled_game_content merged;
    for (const auto& patch : load_order) {
        merged.data_patches.push_back(patch.id);
        const auto wz_allowed = [&](std::string_view owner) { return owner == patch.id || std::ranges::contains(patch.manifest.dependencies, owner); };
        for (size_t c = 0; c < k_game_data_catalog_count; ++c)
            with_catalog_record(static_cast<game_data_catalog>(c), [&]<class Record>(std::type_identity<Record>) {
                auto& catalog = catalog_of<Record>(merged);
                for (const auto& entry : patch.catalogs[c]) {
                    const auto what            = fmt::format("data patch {}: {} {}", patch.id, k_catalog_records[c], entry.id);
                    const auto fail            = [&](std::string path, const std::string& problem) { throw game_data_error(entry.id, std::move(path), problem, fmt::format("{} {}", what, problem)); };
                    const auto check_reference = [&](const std::string& path, const auto& reference) {
                        if (!wz_allowed(data_patch_owner(reference.id)))
                            fail(path, fmt::format("refers to {}, but {} does not list {} as a dependency", reference.id, patch.id, data_patch_owner(reference.id)));
                    };
                    const auto owner = data_patch_owner(entry.id);
                    auto       found = std::ranges::find(catalog, entry.id, &Record::id);
                    try {
                        if (owner == patch.id) {
                            if (found != catalog.end())
                                fail("id", "is defined twice");
                            auto record = serial::from_json<Record>(entry.json, true);
                            for_each_reference(record, check_reference);
                            catalog.push_back(std::move(record));
                            continue;
                        }
                        if (!wz_allowed(owner))
                            fail({}, fmt::format("overrides a record of {}, which it does not list as a dependency", owner));
                        if (found == catalog.end())
                            fail({}, fmt::format("overrides a record that {} does not define", owner));
                        const auto before = *found;
                        serial::merge_json(entry.json, *found, true);
                        if (found->engine_hardcoded_referenced != before.engine_hardcoded_referenced)
                            fail("engine_hardcoded_referenced", "changes engine_hardcoded_referenced, which only the definition holds");
                        std::string written{"{"};
                        auto        on_replaced = [&](const std::string& path, const auto& base, const auto& value) {
                            using V = std::remove_cvref_t<decltype(value)>;
                            if constexpr (serial::vector<V>)
                                if (base.size() != value.size())
                                    fail(path, fmt::format("changes the number of entries of {}; overrides keep the length of lists", path));
                            for_each_reference(value, check_reference, path);
                        };
                        detail::write_member_differences(written, {}, before, *found, on_replaced);
                    } catch (const serial::error& error) {
                        fail({}, error.what());
                    }
                }
            });
    }
    return merged;
}
