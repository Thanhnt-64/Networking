#include "ssh_transport.hpp"
#include "lab/linux_io.hpp"

#include <algorithm>
#include <openssl/crypto.h>
#include <poll.h>
#include <sys/socket.h>

namespace lab::file_transfer {
namespace {

using namespace std::chrono_literals;
constexpr auto io_timeout = 10s;
constexpr std::size_t max_packet = 128 * 1024;
constexpr std::size_t max_wire_bytes = 64 * 1024 * 1024;
constexpr std::string_view version = "SSH-2.0-5g-gnss-lab";
constexpr std::string_view exchange_algorithm = "curve25519-sha256";
constexpr std::string_view cipher_algorithm = "aes128-ctr";
constexpr std::string_view mac_algorithm = "hmac-sha2-256";
constexpr std::string_view strict_client = "kex-strict-c-v00@openssh.com";
constexpr std::string_view strict_server = "kex-strict-s-v00@openssh.com";
constexpr std::uint8_t kexinit = 20;
constexpr std::uint8_t newkeys = 21;
constexpr std::uint8_t ecdh_init = 30;
constexpr std::uint8_t ecdh_reply = 31;

bool contains_name(std::string_view names, std::string_view expected) {
    while (!names.empty()) {
        const auto comma = names.find(',');
        if (names.substr(0, comma) == expected) {
            return true;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        names.remove_prefix(comma + 1);
    }
    return false;
}

void require_algorithm(std::string_view offered, std::string_view expected) {
    if (!contains_name(offered, expected)) {
        throw std::runtime_error("no common SSH algorithm for " + std::string(expected));
    }
}

Bytes server_proposal() {
    std::array<std::uint8_t, 16> cookie{};
    fill_random(cookie);
    Writer proposal;
    proposal.u8(kexinit).raw(cookie)
        .text(std::string(exchange_algorithm) + "," + std::string(strict_server)).text(ed25519)
        .text(cipher_algorithm).text(cipher_algorithm)
        .text(mac_algorithm).text(mac_algorithm)
        .text("none").text("none").text("").text("").u8(0).u32(0);
    return std::move(proposal.bytes);
}

}  // namespace

void Transport::wait_for(short events, Clock::time_point deadline) {
    const auto left = deadline - Clock::now();
    if (left <= Clock::duration::zero()) {
        throw std::runtime_error("SSH socket timed out");
    }
    pollfd watched[]{{socket_, events, 0}, {stop_fd_, POLLIN, 0}};
    const auto timeout = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(left).count());
    const auto result = poll(watched, 2, timeout);
    if (result == 0) {
        throw std::runtime_error("SSH socket timed out");
    }
    if (result < 0) {
        lab::throw_errno("poll SSH socket");
    }
    if (watched[1].revents != 0) {
        throw ServerStopping{};
    }
}

void Transport::read_exact(std::span<std::uint8_t> buffer, Clock::time_point deadline) {
    while (!buffer.empty()) {
        wait_for(POLLIN, deadline);
        const auto size = recv(socket_, buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (size == 0) {
            throw PeerClosed{};
        }
        if (size < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            lab::throw_errno("recv SSH bytes");
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
}

void Transport::write_all(std::span<const std::uint8_t> buffer, Clock::time_point deadline) {
    while (!buffer.empty()) {
        wait_for(POLLOUT, deadline);
        const auto size = ::send(socket_, buffer.data(), buffer.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (size == 0) {
            throw PeerClosed{};
        }
        if (size < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            lab::throw_errno("send SSH bytes");
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
}

std::string Transport::exchange_versions() {
    const auto identification = std::string(version) + "\r\n";
    write_all({reinterpret_cast<const std::uint8_t*>(identification.data()), identification.size()},
              Clock::now() + io_timeout);
    const auto deadline = Clock::now() + io_timeout;
    std::string client;
    for (unsigned size = 0; size < 255; ++size) {
        std::uint8_t byte = 0;
        read_exact({&byte, 1}, deadline);
        if (byte == '\n') {
            if (client.ends_with('\r')) {
                client.pop_back();
            }
            if (!client.starts_with("SSH-2.0-") || client.size() <= 8 ||
                std::ranges::any_of(client, [](unsigned char c) { return c < 32 || c > 126; })) {
                throw std::runtime_error("expected an SSH-2.0 identification line");
            }
            return client;
        }
        client.push_back(static_cast<char>(byte));
    }
    throw std::runtime_error("SSH identification exceeds 255 bytes");
}

void Transport::crypt(Direction& direction, std::span<std::uint8_t> buffer) {
    if (!direction.cipher || buffer.empty()) {
        return;
    }
    int size = 0;
    if (EVP_CipherUpdate(direction.cipher.get(), buffer.data(), &size, buffer.data(),
                         static_cast<int>(buffer.size())) != 1 ||
        size != static_cast<int>(buffer.size())) {
        throw std::runtime_error("AES-CTR failed");
    }
}

std::array<std::uint8_t, sha256_size> Transport::mac(const Direction& direction,
                                                     std::span<const std::uint8_t> packet) const {
    Writer input;
    input.u32(direction.sequence).raw(packet);
    return hmac_sha256(direction.mac_key, input.bytes);
}

void Transport::send(std::span<const std::uint8_t> payload) {
    if (payload.empty() || payload.size() > max_packet - 32) {
        throw std::runtime_error("outgoing SSH payload exceeds lab packet limit");
    }
    const auto block = outgoing_.cipher ? 16U : 8U;
    auto padding = block - ((5 + payload.size()) % block);
    if (padding < 4) {
        padding += block;
    }

    Writer packet;
    packet.bytes.reserve(5 + payload.size() + padding + sha256_size);
    packet.u32(static_cast<std::uint32_t>(1 + payload.size() + padding))
          .u8(static_cast<std::uint8_t>(padding)).raw(payload);
    packet.bytes.resize(packet.bytes.size() + padding);
    fill_random(std::span{packet.bytes}.last(padding));

    if (outgoing_.cipher) {
        // Classic encrypt-and-MAC: authenticate the sequence and plaintext,
        // encrypt the header, payload and padding, then append the MAC.
        const auto tag = mac(outgoing_, packet.bytes);
        crypt(outgoing_, packet.bytes);
        packet.raw(tag);
    }
    if (packet.bytes.size() > max_wire_bytes - outgoing_.wire_bytes) {
        throw std::runtime_error("SSH send limit reached; reconnect to use fresh keys");
    }
    write_all(packet.bytes, Clock::now() + io_timeout);
    outgoing_.wire_bytes += packet.bytes.size();
    ++outgoing_.sequence;
}

Bytes Transport::receive() {
    const auto deadline = Clock::now() + io_timeout;
    const auto block = incoming_.cipher ? 16U : 8U;
    Bytes packet(block);
    read_exact(packet, deadline);
    crypt(incoming_, packet);

    const std::size_t total = std::size_t{read_u32(packet)} + 4;
    const auto on_wire = total + (incoming_.cipher ? sha256_size : 0);
    if (total < block || total > max_packet || total % block != 0 ||
        on_wire > max_wire_bytes - incoming_.wire_bytes) {
        throw std::runtime_error("invalid SSH packet length or connection byte limit reached");
    }
    packet.resize(total);
    const auto remainder = std::span{packet}.subspan(block);
    read_exact(remainder, deadline);
    crypt(incoming_, remainder);

    if (incoming_.cipher) {
        std::array<std::uint8_t, sha256_size> tag{};
        read_exact(tag, deadline);
        const auto expected = mac(incoming_, packet);
        if (CRYPTO_memcmp(tag.data(), expected.data(), expected.size()) != 0) {
            throw std::runtime_error("invalid SSH packet MAC");
        }
    }

    const auto padding = packet[4];
    if (padding < 4 || total <= 5U + padding) {
        throw std::runtime_error("invalid SSH padding or empty payload");
    }
    incoming_.wire_bytes += on_wire;
    ++incoming_.sequence;
    return {packet.begin() + 5, packet.end() - padding};
}

void Transport::start_encryption(std::span<const std::uint8_t> encoded_secret,
                                 std::span<const std::uint8_t> exchange_hash, bool strict_kex) {
    const auto derive = [&](std::uint8_t label) {
        Writer input;
        // Session ID is the first exchange hash. This lab has one KEX.
        input.raw(encoded_secret).raw(exchange_hash).u8(label).raw(exchange_hash);
        return sha256(input.bytes);
    };
    const auto setup = [&](Direction& direction, std::uint8_t iv_label,
                            std::uint8_t key_label, std::uint8_t mac_label, bool encrypt) {
        const auto iv = derive(iv_label);
        const auto key = derive(key_label);
        direction.mac_key = derive(mac_label);
        direction.cipher.reset(EVP_CIPHER_CTX_new());
        if (!direction.cipher ||
            EVP_CipherInit_ex(direction.cipher.get(), EVP_aes_128_ctr(), nullptr,
                              key.data(), iv.data(), encrypt ? 1 : 0) != 1) {
            throw std::runtime_error("AES-128-CTR setup failed");
        }
        if (strict_kex) {
            direction.sequence = 0;
        }
    };
    setup(incoming_, 'A', 'C', 'E', false);
    setup(outgoing_, 'B', 'D', 'F', true);
}

Bytes key_exchange(Transport& connection, std::string_view client_version, EVP_PKEY* host_key) {
    const auto server_kex = server_proposal();
    connection.send(server_kex);
    const auto client_kex = connection.receive();
    Reader proposal{client_kex};
    if (proposal.u8() != kexinit) {
        throw std::runtime_error("expected SSH_MSG_KEXINIT first");
    }
    proposal.take(16);  // cookie
    const auto exchanges = proposal.text();
    const auto hosts = proposal.text();
    require_algorithm(exchanges, exchange_algorithm);
    require_algorithm(hosts, ed25519);
    for (const auto algorithm : {cipher_algorithm, cipher_algorithm, mac_algorithm, mac_algorithm,
                                 std::string_view{"none"}, std::string_view{"none"}}) {
        require_algorithm(proposal.text(), algorithm);
    }
    proposal.text();  // language client to server
    proposal.text();  // language server to client
    const bool guessed_packet = proposal.u8() != 0;
    proposal.u32();   // reserved
    proposal.finish();
    const bool strict_kex = contains_name(exchanges, strict_client);
    const bool correct_guess = exchanges.substr(0, exchanges.find(',')) == exchange_algorithm &&
                               hosts.substr(0, hosts.find(',')) == ed25519;
    if (guessed_packet && !correct_guess) {
        (void)connection.receive();
    }

    const auto init_message = connection.receive();
    Reader init{init_message};
    if (init.u8() != ecdh_init) {
        throw std::runtime_error("expected SSH_MSG_KEX_ECDH_INIT");
    }
    const auto client_pub = init.blob();
    init.finish();
    const auto ephemeral = make_x25519_key();
    const auto server_pub = raw_public_key(ephemeral.get());
    const auto shared = x25519_secret(ephemeral.get(), client_pub);
    Writer secret;
    // RFC 8731 interprets X25519's output bytes in network order for SSH K.
    secret.positive_mpint(shared);

    const auto host_blob = public_key_blob(host_key);
    Writer transcript;
    transcript.text(client_version).text(version).blob(client_kex).blob(server_kex)
              .blob(host_blob).blob(client_pub).blob(server_pub).raw(secret.bytes);
    const auto hash = sha256(transcript.bytes);

    Writer reply;
    reply.u8(ecdh_reply).blob(host_blob).blob(server_pub).blob(ed25519_signature(host_key, hash));
    connection.send(reply.bytes);
    const std::array<std::uint8_t, 1> newkeys_msg{newkeys};
    connection.send(newkeys_msg);
    const auto client_newkeys = connection.receive();
    if (!std::ranges::equal(client_newkeys, newkeys_msg)) {
        throw std::runtime_error("expected SSH_MSG_NEWKEYS");
    }
    connection.start_encryption(secret.bytes, hash, strict_kex);
    return {hash.begin(), hash.end()};
}

}  // namespace lab::file_transfer
