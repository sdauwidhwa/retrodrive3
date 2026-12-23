#pragma once
#include "gameplay/player_identity.hpp"
#include <filesystem>

namespace net {
using identity_challenge_nonce = std::array<uint8_t, 32>;
using identity_signature       = std::array<uint8_t, 64>;

// The client's Ed25519 seed, the same on every server.
struct client_signing_key {
    std::array<uint8_t, 32> seed{};
};
// <config>/client_identity.key holds the 32-byte seed, created on first use and readable only by its user.
auto load_or_create_client_key(const std::filesystem::path& config) -> client_signing_key;
auto public_key_of(const client_signing_key& key) -> player_public_key;
auto random_identity_challenge() -> identity_challenge_nonce;
// The signature covers the challenge and the claimed identity, so it cannot be replayed for another profile.
auto sign_identity_challenge(const client_signing_key& key, const identity_challenge_nonce& nonce, const player_identity& identity) -> identity_signature;
auto check_identity_proof(const identity_challenge_nonce& nonce, const player_identity& identity, const identity_signature& signature) -> bool;
}
