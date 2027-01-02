#include "gameplay/data_patch.hpp"
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fstream>
#include <ranges>
#include <set>
#include <sstream>

namespace {
std::vector<std::filesystem::path> v_data_directories;

constexpr std::array<std::string_view, k_game_data_catalog_count> k_catalog_files{"parts.json", "connections.json", "items.json", "actors.json", "deposit_resources.json", "biomes.json", "tree_species.json", "character_action_states.json", "seat_kinds.json", "crafting_environments.json", "recipes.json", "mixture_components.json", "alloys.json"};
constexpr std::array<std::string_view, k_game_data_catalog_count> k_catalog_records{"part", "connection kind", "item", "actor", "deposit resource", "biome", "tree species", "character action state", "seat kind", "crafting environment", "recipe", "mixture component", "alloy"};

struct entry_id {
    std::string id;
};

auto valid_alias(std::string_view alias) -> bool { return valid_data_patch_id(alias); }

// Between the file and memory forms of record IDs (data_patch.hpp).
struct id_translation {
    const data_patch& patch;
    bool              wz_to_file{};

    auto memory_id(serial::json_reader& in) const -> std::string {
        if (in.peek() != '"') {
            uint32_t number{};
            serial::detail::read_number(in, number);
            if (number == 0)
                in.fail("record numbers start from 1");
            return record_id(patch.id, number);
        }
        const auto text  = in.string();
        const auto colon = text.find(':');
        if (colon == std::string::npos)
            in.fail("want a number for a record of " + patch.id + ", or <alias>:<number> for a dependency's record, not \"" + text + "\"");
        const auto found = patch.manifest.dependencies.find(text.substr(0, colon));
        if (found == patch.manifest.dependencies.end())
            in.fail("the manifest of " + patch.id + " names no dependency " + text.substr(0, colon));
        auto id = found->second + text.substr(colon);
        if (!record_number(id))
            in.fail("want <alias>:<number> with a number from 1, not \"" + text + "\"");
        return id;
    }
    auto append_file_id(serial::json_reader& in, std::string& out, std::string_view id) const -> void {
        const auto number = record_number(id);
        if (!number)
            in.fail("invalid record ID \"" + std::string{id} + "\"");
        const auto owner = data_patch_owner(id);
        if (owner == patch.id) {
            serial::append_json(out, *number);
            return;
        }
        const auto found = std::ranges::find(patch.manifest.dependencies, owner, [](const auto& pair) -> std::string_view { return pair.second; });
        if (found == patch.manifest.dependencies.end())
            in.fail(fmt::format("{} refers to {}, which it does not list as a dependency", patch.id, id));
        serial::append_json(out, fmt::format("{}:{}", found->first, *number));
    }
    auto id(serial::json_reader& in, std::string& out) const -> void {
        if (wz_to_file)
            append_file_id(in, out, in.string());
        else
            serial::append_json(out, memory_id(in));
    }
    auto copy(serial::json_reader& in, std::string& out) const -> void {
        in.skip_space();
        const auto start = in.offset;
        in.skip();
        out.append(in.text.substr(start, in.offset - start));
    }

    // Walks the JSON of a T, rewriting the record IDs in it.
    template <class T>
    auto rewrite(serial::json_reader& in, std::string& out, bool wz_record = false) const -> void {
        if constexpr (k_reference<T>) {
            if (wz_to_file) {
                std::string referenced;
                in.list('{', '}', [&] {
                    const auto key = in.string();
                    in.expect(':');
                    if (key == "id")
                        referenced = in.string();
                    else
                        in.skip();
                });
                if (referenced.empty())
                    out += "null";
                else
                    append_file_id(in, out, referenced);
            } else {
                out += "{\"id\":";
                if (in.literal("null"))
                    out += "\"\"";
                else
                    serial::append_json(out, memory_id(in));
                out += '}';
            }
        } else if constexpr (serial::vector<T> || (serial::fixed_sequence<T> && !serial::glm_traits<T>::value)) {
            out += '[';
            in.list('[', ']', [&] {
                if (out.back() != '[')
                    out += ',';
                rewrite<std::remove_cvref_t<decltype(std::declval<T&>()[0])>>(in, out);
            });
            out += ']';
        } else if constexpr (serial::optional<T> || serial::shared<T>) {
            if (in.literal("null"))
                out += "null";
            else if constexpr (serial::optional<T>)
                rewrite<typename T::value_type>(in, out);
            else
                rewrite<std::remove_const_t<typename T::element_type>>(in, out);
        } else if constexpr (serial::tagged_variant<T>) {
            const auto                 start = in.offset;
            std::optional<std::string> tag;
            in.list('{', '}', [&] {
                const auto key = in.string();
                in.expect(':');
                if (key == "type")
                    tag = in.string();
                else
                    in.skip();
            });
            in.offset    = start;
            bool wz_done = false;
            [&]<size_t... I>(std::index_sequence<I...>) {
                (void)((tag && serial_tag(static_cast<const std::variant_alternative_t<I, T>*>(nullptr)) == *tag && (rewrite<std::variant_alternative_t<I, T>>(in, out), wz_done = true)) || ...);
            }(std::make_index_sequence<std::variant_size_v<T>>{});
            if (!wz_done)
                copy(in, out);
        } else if constexpr (serial::variant<T>) {
            in.expect('[');
            size_t index{};
            serial::detail::read_number(in, index);
            in.expect(',');
            out          += fmt::format("[{},", index);
            bool wz_done  = false;
            [&]<size_t... I>(std::index_sequence<I...>) {
                (void)((index == I && (rewrite<std::variant_alternative_t<I, T>>(in, out), wz_done = true)) || ...);
            }(std::make_index_sequence<std::variant_size_v<T>>{});
            if (!wz_done)
                copy(in, out);
            in.expect(']');
            out += ']';
        } else if constexpr (serial::object<T>) {
            static const T shape{};
            out += '{';
            in.list('{', '}', [&] {
                const auto key = in.string();
                in.expect(':');
                if (out.back() != '{')
                    out += ',';
                serial::append_json(out, key);
                out += ':';
                if (wz_record && key == "id") {
                    id(in, out);
                    return;
                }
                bool wz_found = false;
                serial::for_each_member(shape, [&](std::string_view name, const auto& member) {
                    if (!wz_found && name == key) {
                        wz_found = true;
                        rewrite<std::remove_cvref_t<decltype(member)>>(in, out);
                    }
                });
                if (!wz_found)
                    copy(in, out);
            });
            out += '}';
        } else
            copy(in, out);
    }
};

auto rewrite_entry(const data_patch& patch, game_data_catalog catalog, std::string_view json, bool wz_to_file) -> std::string {
    std::string out;
    with_catalog_record(catalog, [&]<class Record>(std::type_identity<Record>) {
        serial::json_reader in{.text = json};
        id_translation{.patch = patch, .wz_to_file = wz_to_file}.rewrite<Record>(in, out, true);
        if (in.peek() != '\0')
            in.fail("trailing data");
    });
    return out;
}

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

auto read_entries(const std::filesystem::path& path, const data_patch& patch, game_data_catalog catalog) -> std::vector<data_patch_entry> {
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
            auto json = rewrite_entry(patch, catalog, serial::compact_json(std::string_view{text}.substr(start, in.offset - start)), false);
            auto id   = serial::from_json<entry_id>(json).id;
            if (id.empty())
                in.fail("an entry has no id");
            entries.push_back({std::move(id), std::move(json)});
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

auto record_id(std::string_view data_patch, uint32_t number) -> std::string { return fmt::format("{}:{}", data_patch, number); }

auto record_number(std::string_view record_id) -> std::optional<uint32_t> {
    const auto colon = record_id.find(':');
    if (colon == std::string_view::npos || !valid_data_patch_id(record_id.substr(0, colon)))
        return std::nullopt;
    const auto digits = record_id.substr(colon + 1);
    uint32_t   number{};
    const auto end = digits.data() + digits.size();
    if (digits.empty() || digits.front() == '0' || std::from_chars(digits.data(), end, number).ptr != end)
        return std::nullopt;
    return number;
}

auto depends_on(const data_patch_manifest& manifest, std::string_view data_patch) -> bool {
    return std::ranges::contains(manifest.dependencies | std::views::values, data_patch);
}

auto add_data_patch_dependency(data_patch_manifest& manifest, std::string_view data_patch) -> void {
    if (depends_on(manifest, data_patch))
        return;
    auto alias = std::string{data_patch};
    for (int n = 2; manifest.dependencies.contains(alias); ++n)
        alias = fmt::format("{}_{}", data_patch, n);
    manifest.dependencies.emplace(std::move(alias), data_patch);
}

auto remove_data_patch_dependency(data_patch_manifest& manifest, std::string_view data_patch) -> void {
    std::erase_if(manifest.dependencies, [&](const auto& pair) { return pair.second == data_patch; });
}

auto new_record_id(data_patch& patch) -> std::string { return record_id(patch.id, patch.manifest.next_record_number++); }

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
        throw std::runtime_error(fmt::format("no data directory holds the data patch {} (searched {}; RETRODRIVE_PATH_DATA adds directories)", id, fmt::join(v_data_directories | std::views::transform([](const auto& directory) { return directory.string(); }), ", ")));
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
        patch.catalogs[i] = read_entries(patch.directory / k_catalog_files[i], patch, static_cast<game_data_catalog>(i));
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
            try {
                compact += rewrite_entry(patch, static_cast<game_data_catalog>(i), entry.json, true);
            } catch (const serial::error& error) {
                throw std::runtime_error(fmt::format("{}: {}", entry.id, error.what()));
            }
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
        for (const auto& [alias, dependency] : patch.manifest.dependencies) {
            if (!valid_alias(alias))
                throw std::runtime_error(fmt::format("the data patch {} names the dependency {} by the invalid alias \"{}\": want a-z, 0-9 and _", patch.id, dependency, alias));
            if (std::ranges::count(patch.manifest.dependencies | std::views::values, dependency) > 1)
                throw std::runtime_error(fmt::format("the data patch {} lists {} under more than one alias", patch.id, dependency));
            if (std::ranges::none_of(load_order.first(i), [&](const auto& earlier) { return earlier.id == dependency; }))
                throw std::runtime_error(fmt::format("the data patch {} depends on {}, which does not load before it", patch.id, dependency));
        }
    }
}

auto data_patch_closure(std::span<const data_patch> load_order, size_t patch) -> std::vector<bool> {
    std::vector<bool>   v_closure(load_order.size());
    std::vector<size_t> pending{patch};
    while (!pending.empty()) {
        const auto current = pending.back();
        pending.pop_back();
        for (const auto& dependency : load_order[current].manifest.dependencies | std::views::values)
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
        const auto wz_allowed = [&](std::string_view owner) { return owner == patch.id || depends_on(patch.manifest, owner); };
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
                            if (const auto number = record_number(entry.id); number && *number >= patch.manifest.next_record_number)
                                fail("id", fmt::format("has the number {}, but the manifest's next_record_number is {}", *number, patch.manifest.next_record_number));
                            auto record = serial::from_json<Record>(entry.json, true);
                            if (std::ranges::any_of(catalog, [&](const Record& other) { return other.editor_name == record.editor_name && data_patch_owner(other.id) == patch.id; }))
                                fail("editor_name", fmt::format("has the editor name {}, which another {} of {} has", record.editor_name, k_catalog_records[c], patch.id));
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
                        if (found->editor_name != before.editor_name)
                            fail("editor_name", "changes editor_name, which only the definition holds");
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
