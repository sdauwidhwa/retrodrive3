#pragma once

#include "engine/world/world_chunk.hpp"

#include <filesystem>

// Free-function save-file I/O, deliberately not a class holding an open file handle: on-disk save
// data is not part of game state (see game_state.hpp's own comment) — it's a one-shot I/O format,
// read once into the authoritative in-memory world_chunk, or written out from it on demand. There
// is never a live "save file" object mirrored anywhere.
//
// On-disk layout: `save_dir/world/chunk_0_0_0.bin` — the `world/` subdirectory plus a
// coordinate-addressed filename previews (without implementing) a future multi-chunk layout,
// matching docs/main.md's "Gameplay World" section, with zero actual streaming logic added here.
// Format is a small versioned header (magic + version + declared size, checked on load) followed
// by a raw dump of `density` in native endianness — acceptable for a day-1 format targeting only
// Linux/Windows x86_64, both little-endian.

// Creates a brand-new saved-game directory: a freshly filled world_chunk (see
// world_chunk::fill_default) written out via save_world_chunk. Always overwrites whatever chunk
// file already exists at save_dir — there's no save-slot picker yet, so "create a new saved game
// here" means "start over," not "refuse if present."
auto create_saved_game(const std::filesystem::path& save_dir) -> void;

// The one call site where loading overwrites in-memory state in place — out_chunk is never a
// separate "loaded save" object the caller has to merge in itself. Throws on a missing/corrupt
// file, an unrecognized magic/version, or a declared size that doesn't match k_world_chunk_size —
// day-1 has no resizing logic, so any mismatch is a hard error.
auto load_world_chunk(const std::filesystem::path& save_dir, world_chunk& out_chunk) -> void;

// One-shot dump of `chunk` to save_dir, creating the directory if needed. Not wired to any trigger
// yet — there's no terrain-mutation gameplay and no "save" UI affordance to call it from; it exists
// because the create/load/save triple was asked for explicitly, and a future autosave (or "save on
// return to menu") hook has an obvious function to call once there's a reason to.
auto save_world_chunk(const std::filesystem::path& save_dir, const world_chunk& chunk) -> void;
