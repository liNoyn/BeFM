#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace svc::core::crypto {

class Aes128Gcm {
public:
    static constexpr std::size_t kKeyBytes   = 16;
    static constexpr std::size_t kNonceBytes = 12;
    static constexpr std::size_t kTagBytes   = 16;

    using Key = std::array<uint8_t, kKeyBytes>;

    [[nodiscard]] static Key generateRandomKey();

    // Stateless HMAC-SHA256 key derivation (truncated to 128-bit AES key)
    // Allows BDS server and an external Relay server to derive identical per-player keys
    // from a shared master secret with ZERO server-to-relay network traffic.
    [[nodiscard]] static Key deriveSessionKey(std::string_view masterSecret, std::span<uint8_t const> context);

    // Output layout: [nonce:12][tag:16][ciphertext:N]
    [[nodiscard]] static std::optional<std::vector<uint8_t>> encrypt(
        Key const&               key,
        std::span<uint8_t const> aad,
        std::span<uint8_t const> plaintext
    );

    [[nodiscard]] static std::optional<std::vector<uint8_t>> decrypt(
        Key const&               key,
        std::span<uint8_t const> aad,
        std::span<uint8_t const> sealed
    );
};

} // namespace svc::core::crypto
