#include "ssh_crypto.hpp"

#include <cstdio>
#include <fstream>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <string>

namespace lab::file_transfer {
namespace {

void require_crypto(bool ok, const char* operation) {
    if (!ok) {
        throw std::runtime_error(operation);
    }
}

Bytes from_base64(const std::string& base64) {
    if (base64.empty() || base64.size() > 128 || base64.size() % 4 != 0) {
        throw std::runtime_error("invalid Ed25519 public key encoding");
    }
    Bytes raw(base64.size() / 4 * 3);
    const auto size = EVP_DecodeBlock(raw.data(), reinterpret_cast<const unsigned char*>(base64.data()),
                                      static_cast<int>(base64.size()));
    const auto padding = base64.ends_with("==") ? 2 : (base64.ends_with('=') ? 1 : 0);
    require_crypto(size >= padding, "invalid Ed25519 public key base64");
    raw.resize(static_cast<std::size_t>(size - padding));
    return raw;
}

}  // namespace

PrivateKey load_host_key(const char* filename) {
    const auto close_file = [](FILE* opened) { std::fclose(opened); };
    const std::unique_ptr<FILE, decltype(close_file)> file{std::fopen(filename, "r"), close_file};
    require_crypto(file != nullptr, "cannot open host private key");
    // The lab setup supplies an unencrypted PEM file. Never prompt in the server.
    const auto no_passphrase = [](char*, int, int, void*) { return -1; };
    PrivateKey key{PEM_read_PrivateKey(file.get(), nullptr, no_passphrase, nullptr), EVP_PKEY_free};
    require_crypto(key && EVP_PKEY_id(key.get()) == EVP_PKEY_ED25519,
                   "expected an unencrypted Ed25519 PEM host key");
    return key;
}

PeerKey load_authorized_key(const char* filename) {
    std::ifstream file{filename};
    std::string kind;
    std::string base64;
    if (!(file >> kind >> base64) || kind != ed25519) {
        throw std::runtime_error("expected one OpenSSH Ed25519 public key");
    }
    auto blob = from_base64(base64);
    Reader reader{blob};
    if (reader.text() != ed25519) {
        throw std::runtime_error("authorized key has the wrong key type");
    }
    const auto raw = reader.blob();
    reader.finish();
    if (raw.size() != 32) {
        throw std::runtime_error("authorized Ed25519 key must be 32 bytes");
    }
    PrivateKey key{EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, raw.data(), raw.size()),
                   EVP_PKEY_free};
    require_crypto(key != nullptr, "cannot import authorized Ed25519 key");
    return {std::move(blob), std::move(key)};
}

std::array<std::uint8_t, 32> raw_public_key(EVP_PKEY* key) {
    std::array<std::uint8_t, 32> raw{};
    auto size = raw.size();
    require_crypto(EVP_PKEY_get_raw_public_key(key, raw.data(), &size) == 1 && size == raw.size(),
                   "cannot export raw public key");
    return raw;
}

Bytes public_key_blob(EVP_PKEY* key) {
    Writer writer;
    writer.bytes.reserve(4 + ed25519.size() + 4 + 32);
    writer.text(ed25519).blob(raw_public_key(key));
    return std::move(writer.bytes);
}

std::string public_key_line(EVP_PKEY* key) {
    const auto blob = public_key_blob(key);
    std::string encoded(4 * ((blob.size() + 2) / 3) + 1, '\0');
    const auto size = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()), blob.data(),
                                      static_cast<int>(blob.size()));
    require_crypto(size > 0, "cannot encode host public key");
    encoded.resize(static_cast<std::size_t>(size));
    return std::string(ed25519) + " " + encoded;
}

PrivateKey make_x25519_key() {
    const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context{
        EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), EVP_PKEY_CTX_free};
    require_crypto(context && EVP_PKEY_keygen_init(context.get()) == 1, "X25519 setup failed");
    EVP_PKEY* raw = nullptr;
    const auto result = EVP_PKEY_keygen(context.get(), &raw);
    PrivateKey key{raw, EVP_PKEY_free};
    require_crypto(result == 1 && key, "X25519 key generation failed");
    return key;
}

std::array<std::uint8_t, 32> x25519_secret(EVP_PKEY* local, std::span<const std::uint8_t> peer) {
    require_crypto(peer.size() == 32, "invalid X25519 public key length");
    const PrivateKey public_key{
        EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer.data(), peer.size()), EVP_PKEY_free};
    const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context{
        EVP_PKEY_CTX_new(local, nullptr), EVP_PKEY_CTX_free};
    require_crypto(public_key && context && EVP_PKEY_derive_init(context.get()) == 1 &&
                       EVP_PKEY_derive_set_peer(context.get(), public_key.get()) == 1,
                   "X25519 peer setup failed");
    std::array<std::uint8_t, 32> secret{};
    auto size = secret.size();
    require_crypto(EVP_PKEY_derive(context.get(), secret.data(), &size) == 1 && size == secret.size(),
                   "X25519 shared secret derivation failed");
    const std::array<std::uint8_t, 32> zero{};
    require_crypto(CRYPTO_memcmp(secret.data(), zero.data(), zero.size()) != 0,
                   "X25519 produced an all-zero secret");
    return secret;
}

Bytes ed25519_signature(EVP_PKEY* key, std::span<const std::uint8_t> message) {
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    std::array<std::uint8_t, 64> signature{};
    auto size = signature.size();
    require_crypto(ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key) == 1 &&
                       EVP_DigestSign(ctx.get(), signature.data(), &size, message.data(), message.size()) == 1 &&
                       size == signature.size(), "Ed25519 signing failed");
    Writer blob;
    blob.text(ed25519).blob(signature);
    return std::move(blob.bytes);
}

bool verify_ed25519(EVP_PKEY* key, std::span<const std::uint8_t> message,
                    std::span<const std::uint8_t> signature_blob) {
    Reader reader{signature_blob};
    if (reader.text() != ed25519) {
        return false;
    }
    const auto signature = reader.blob();
    reader.finish();
    if (signature.size() != 64) {
        return false;
    }
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    require_crypto(ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key) == 1,
                   "Ed25519 verifier setup failed");
    return EVP_DigestVerify(ctx.get(), signature.data(), signature.size(),
                            message.data(), message.size()) == 1;
}

void fill_random(std::span<std::uint8_t> buffer) {
    require_crypto(RAND_bytes(buffer.data(), static_cast<int>(buffer.size())) == 1,
                   "random byte generation failed");
}

std::array<std::uint8_t, sha256_size> sha256(std::span<const std::uint8_t> input) {
    std::array<std::uint8_t, sha256_size> hash{};
    unsigned size = 0;
    require_crypto(EVP_Digest(input.data(), input.size(), hash.data(), &size, EVP_sha256(), nullptr) == 1 &&
                       size == hash.size(), "SHA-256 failed");
    return hash;
}

std::array<std::uint8_t, sha256_size> hmac_sha256(std::span<const std::uint8_t> key,
                                                std::span<const std::uint8_t> input) {
    std::array<std::uint8_t, sha256_size> hash{};
    unsigned size = 0;
    require_crypto(HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), input.data(),
                        input.size(), hash.data(), &size) && size == hash.size(), "HMAC-SHA-256 failed");
    return hash;
}

}  // namespace lab::file_transfer
