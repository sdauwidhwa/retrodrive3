#pragma once
#include "build_identity.hpp"

struct peer_build {
    std::string_view id;
    uint32_t         chunk_cells;
};
enum class peer_compatibility { compatible,
                                chunk_size_mismatch,
                                build_mismatch };
inline auto local_peer_build() noexcept -> peer_build { return {build_identity::id, build_identity::chunk_cells}; }
inline auto check_peer_build(peer_build peer) noexcept -> peer_compatibility {
    if (peer.chunk_cells != build_identity::chunk_cells)
        return peer_compatibility::chunk_size_mismatch;
    return peer.id == build_identity::id ? peer_compatibility::compatible : peer_compatibility::build_mismatch;
}
