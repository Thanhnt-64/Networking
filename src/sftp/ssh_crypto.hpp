#pragma once

#include "wire.hpp"

#include <array>
#include <memory>
#include <openssl/evp.h>
#include <string>

namespace lab::file_transfer {

inline constexpr std::string_view ed25519 = "ssh-ed25519";
inline constexpr std::size_t sha256_size = 32;

using PrivateKey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

struct PeerKey {
    Bytes blob;
    PrivateKey verifier{nullptr, EVP_PKEY_free};
};

PrivateKey load_host_key(const char* filename);
PeerKey load_authorized_key(const char* filename);
std::string public_key_line(EVP_PKEY* key);
Bytes public_key_blob(EVP_PKEY* key);

PrivateKey make_x25519_key();
std::array<std::uint8_t, 32> raw_public_key(EVP_PKEY* key);
std::array<std::uint8_t, 32> x25519_secret(EVP_PKEY* local, std::span<const std::uint8_t> peer);
Bytes ed25519_signature(EVP_PKEY* key, std::span<const std::uint8_t> message);
bool verify_ed25519(EVP_PKEY* key, std::span<const std::uint8_t> message,
                    std::span<const std::uint8_t> signature_blob);

void fill_random(std::span<std::uint8_t> buffer);
std::array<std::uint8_t, sha256_size> sha256(std::span<const std::uint8_t> input);
std::array<std::uint8_t, sha256_size> hmac_sha256(std::span<const std::uint8_t> key,
                                                std::span<const std::uint8_t> input);

}  // namespace lab::file_transfer
