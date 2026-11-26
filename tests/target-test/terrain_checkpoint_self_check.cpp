#include "gameplay/terrain_checkpoint.hpp"
#include "network/session.hpp"
#include "test_paths.hpp"
#include <bit>
#include <fmt/format.h>
#include <fstream>

namespace {
using bytes = std::vector<uint8_t>;
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
auto read_bytes(const std::filesystem::path& path) -> bytes {
    std::ifstream file(path, std::ios::binary);
    return bytes(std::istreambuf_iterator<char>{file}, {});
}
void write_bytes(const std::filesystem::path& path, const bytes& value) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(value.data()), static_cast<std::streamsize>(value.size()));
    require(bool(file), "fixture write failed");
}
void integer(bytes& out, uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i)
        out.push_back(static_cast<uint8_t>(value >> (i * 8)));
}
void frame(bytes& out, const bytes& value) {
    integer(out, value.size(), 4);
    out.insert(out.end(), value.begin(), value.end());
}
// Frozen legacy records, deliberately independent of the current live protocol encoder.
auto legacy(uint32_t protocol, uint32_t cells, uint64_t seed, std::span<const terrain_system::terrain_edit> edits) -> bytes {
    bytes file, header{0};
    integer(header, protocol, 4);
    const std::string build = "a-different-build-from-another-platform";
    integer(header, build.size(), 2);
    header.insert(header.end(), build.begin(), build.end());
    integer(header, cells, 4);
    frame(file, header);
    bytes metadata{1};
    integer(metadata, 17, 8);
    integer(metadata, seed, 8);
    frame(file, metadata);
    uint64_t sequence{};
    for (const auto& edit : edits) {
        bytes record{7};
        integer(record, ++sequence, 8);
        integer(record, 0, 1);
        for (double value : {edit.center.x, edit.center.y, edit.center.z, edit.radius})
            integer(record, std::bit_cast<uint64_t>(value), 8);
        integer(record, static_cast<uint8_t>(edit.operation), 1);
        integer(record, edit.material, 1);
        frame(file, record);
    }
    frame(file, bytes{2});
    return file;
}
template <class F>
void rejects(F&& function, std::string_view reason) {
    try {
        function();
    } catch (const std::exception& error) {
        require(std::string_view{error.what()}.find(reason) != std::string_view::npos, "checkpoint failure did not explain the incompatible data");
        return;
    }
    throw std::runtime_error("invalid/incompatible checkpoint was accepted");
}
}

auto run_terrain_checkpoint_self_check() -> void {
    using namespace terrain_system;
    const uint64_t   seed = 0xC0FFEE1234ULL;
    const std::array edits{
        terrain_edit{1, terraform_operation::remove_solid, {1, 2, 3},  2.0, 7  },
        terrain_edit{2, terraform_operation::add_solid,    {-2, 4, 1}, 0.5, 255}
    };
    const auto root = test_output_path("checkpoint_cases") / std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(root);
    const auto native = root / "native.bin";
    write_terrain_checkpoint(native, seed, edits);
    const auto original = read_bytes(native);
    require(original.size() == 32 + build_identity::id.size() + edits.size() * 34 + 60 + 8, "checkpoint contains unexpected build/protocol metadata");
    const auto decoded = read_terrain_checkpoint(native);
    require(decoded.seed == seed && decoded.edits.size() == 2, "native checkpoint roundtrip failed");
    for (size_t i = 0; i < edits.size(); ++i)
        require(decoded.edits[i].center == edits[i].center && decoded.edits[i].radius == edits[i].radius &&
                    decoded.edits[i].operation == edits[i].operation && decoded.edits[i].material == edits[i].material,
                "checkpoint altered a CSG record");
    world expected(seed);
    for (const auto& edit : edits)
        expected.terraform_sphere(edit.center, edit.radius, edit.operation, edit.material);
    const auto compare = [&](const net::server_session& server) {
        require(server.state().terrain_world().seed() == seed && server.state().terrain_world().edit_revision() == edits.size(), "restore lost seed/edits");
        for (const auto& edit : edits)
            for (double x : {-3.0, 0.0, 0.25, 3.0}) {
                const auto point = edit.center + glm::dvec3{x, 0, 0};
                require(server.state().terrain_world().sample_signed_distance(point) == expected.sample_signed_distance(point), "migration changed the edited field");
            }
    };
    const auto path = root / "terrain.bin";
    write_bytes(path, original);
    auto server = net::server_session::load_world(root, 999);
    compare(*server);
    server->save_world(root);
    require(read_bytes(path) == original, "checkpoint bytes changed on reload");
    std::filesystem::remove(path);
    compare(*net::server_session::load_world(root, 999)); // Missing-main backup recovery.
    auto foreign  = original;
    foreign[32]  ^= 1;
    write_bytes(path, foreign);
    rejects([&] { net::server_session::load_world(root, 999); }, "different game version");
    require(read_bytes(path) == foreign && read_bytes(root / "terrain.bin.bak") == original, "incompatible load changed the save slot");
    const auto bad     = root / "bad.bin";
    auto       damaged = original;
    damaged[8]         = 1;
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "format version");
    damaged     = original;
    damaged[12] = 2;
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "world generation version");
    damaged     = original;
    damaged[16] = 16;
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "chunk size");
    damaged      = original;
    damaged.back() ^= 1;
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "checksum");
    damaged = original;
    damaged.resize(40);
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "truncated");
    damaged = original;
    damaged.push_back(0);
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "checksum");
    damaged = original;
    for (size_t i = 28; i < 32; ++i)
        damaged[i] = 255;
    write_bytes(bad, damaged);
    rejects([&] { read_terrain_checkpoint(bad); }, "count");
    for (uint32_t protocol : {1u, 2u}) {
        write_bytes(bad, legacy(protocol, 32, seed, edits));
        rejects([&] { read_terrain_checkpoint(bad); }, "unversioned or unsupported");
    }
    auto invalid      = edits;
    invalid[0].radius = NAN;
    rejects([&] { write_terrain_checkpoint(bad, seed, invalid); }, "invalid terrain checkpoint edit");
    require(check_peer_build({"a-different-build", 32}) == peer_compatibility::build_mismatch, "saved-world migration weakened live peer matching");
    fmt::print("PASS: exact-version terrain checkpoints, portable CSG records, backup recovery and incompatible save rejection\n");
}
