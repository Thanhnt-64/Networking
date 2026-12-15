#pragma once

#include "ssh_crypto.hpp"

#include <chrono>
#include <string>

namespace lab::file_transfer {

class PeerClosed : public std::runtime_error {
public:
    PeerClosed() : std::runtime_error("peer closed SSH connection") {}
};

class ServerStopping : public std::runtime_error {
public:
    ServerStopping() : std::runtime_error("stopping SFTP server") {}
};

// One SSH transport per TCP socket. The caller owns both descriptors.
class Transport {
public:
    Transport(int socket, int stop_fd) : socket_(socket), stop_fd_(stop_fd) {}

    std::string exchange_versions();
    void send(std::span<const std::uint8_t> payload);
    Bytes receive();
    void start_encryption(std::span<const std::uint8_t> encoded_secret,
                          std::span<const std::uint8_t> exchange_hash, bool strict_kex);

private:
    using Clock = std::chrono::steady_clock;

    struct Direction {
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> cipher{nullptr, EVP_CIPHER_CTX_free};
        std::array<std::uint8_t, sha256_size> mac_key{};
        std::uint32_t sequence = 0;
        std::size_t wire_bytes = 0;
    };

    void read_exact(std::span<std::uint8_t> buffer, Clock::time_point deadline);
    void write_all(std::span<const std::uint8_t> buffer, Clock::time_point deadline);
    void wait_for(short events, Clock::time_point deadline);
    void crypt(Direction& direction, std::span<std::uint8_t> buffer);
    std::array<std::uint8_t, sha256_size> mac(const Direction& direction,
                                             std::span<const std::uint8_t> packet) const;

    int socket_;
    int stop_fd_;
    Direction incoming_;
    Direction outgoing_;
};

Bytes key_exchange(Transport& connection, std::string_view client_version, EVP_PKEY* host_key);

}  // namespace lab::file_transfer
