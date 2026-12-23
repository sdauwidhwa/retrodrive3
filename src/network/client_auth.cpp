#include "network/client_auth.hpp"
#include <fmt/format.h>
#include <fstream>
#include <monocypher-ed25519.h>
#include <monocypher.h>
#include <random>
#include <vector>

namespace net {
namespace {
constexpr std::string_view k_challenge_domain{"RetroDrive player identity 1", 29}; // With its terminating zero.

template <size_t N>
auto random_bytes() -> std::array<uint8_t, N> {
    std::array<uint8_t, N>                  bytes{};
    std::random_device                      random;
    std::uniform_int_distribution<unsigned> byte(0, 255);
    for (auto& b : bytes)
        b = static_cast<uint8_t>(byte(random));
    return bytes;
}

auto challenge_message(const identity_challenge_nonce& nonce, const player_identity& identity) -> std::vector<uint8_t> {
    std::vector<uint8_t> message(k_challenge_domain.begin(), k_challenge_domain.end());
    message.insert(message.end(), nonce.begin(), nonce.end());
    message.insert(message.end(), identity.key.begin(), identity.key.end());
    message.insert(message.end(), identity.profile.begin(), identity.profile.end());
    return message;
}

struct expanded_key {
    std::array<uint8_t, 64> secret{};
    player_public_key       key{};
    explicit expanded_key(const client_signing_key& source) {
        auto seed = source.seed;
        crypto_ed25519_key_pair(secret.data(), key.data(), seed.data());
    }
    ~expanded_key() { crypto_wipe(secret.data(), secret.size()); }
};
}

auto load_or_create_client_key(const std::filesystem::path& config) -> client_signing_key {
    const auto path = config / "client_identity.key";
    std::filesystem::create_directories(config);
    if (!std::filesystem::exists(path)) {
        auto       created   = random_bytes<32>();
        const auto temporary = config / fmt::format("player_identity-{:08x}.tmp", std::random_device{}());
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            std::filesystem::permissions(temporary, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
            out.write(reinterpret_cast<const char*>(created.data()), created.size());
            out.close();
            crypto_wipe(created.data(), created.size());
            if (!out)
                throw std::runtime_error("could not write the client key");
        }
        // Publish a complete key exactly once, including simultaneous client launches.
        std::error_code error;
        std::filesystem::create_hard_link(temporary, path, error);
        std::filesystem::remove(temporary);
        if (error && !std::filesystem::exists(path))
            throw std::filesystem::filesystem_error("publish the client key", path, error);
    }
    client_signing_key key;
    std::ifstream      in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(key.seed.data()), key.seed.size());
    if (!in || in.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("invalid client key: " + path.string());
    return key;
}

auto public_key_of(const client_signing_key& key) -> player_public_key { return expanded_key{key}.key; }

auto random_identity_challenge() -> identity_challenge_nonce { return random_bytes<32>(); }

auto sign_identity_challenge(const client_signing_key& key, const identity_challenge_nonce& nonce, const player_identity& identity) -> identity_signature {
    const expanded_key expanded{key};
    const auto         message = challenge_message(nonce, identity);
    identity_signature signature{};
    crypto_ed25519_sign(signature.data(), expanded.secret.data(), message.data(), message.size());
    return signature;
}

auto check_identity_proof(const identity_challenge_nonce& nonce, const player_identity& identity, const identity_signature& signature) -> bool {
    if (identity.key == k_local_player_public_key)
        return false;
    const auto message = challenge_message(nonce, identity);
    return crypto_ed25519_check(signature.data(), identity.key.data(), message.data(), message.size()) == 0;
}
}
