#include "ssh_server.hpp"
#include "sftp.hpp"

#include <algorithm>
#include <iostream>

namespace lab::file_transfer {
namespace {

enum Message : std::uint8_t {
    disconnect = 1, ignore = 2, debug = 4, service_request = 5, service_accept = 6,
    userauth_request = 50, userauth_failure = 51, userauth_success = 52, publickey_ok = 60,
    global_request = 80, request_failure = 82,
    channel_open = 90, channel_open_confirmation = 91, channel_open_failure = 92,
    channel_window_adjust = 93, channel_data = 94, channel_eof = 96, channel_close = 97,
    channel_request = 98, channel_success = 99, channel_failure = 100,
};

Bytes receive_application(Transport& connection) {
    for (;;) {
        auto payload = connection.receive();
        if (payload.front() == disconnect) {
            throw PeerClosed{};
        }
        if (payload.front() != ignore && payload.front() != debug) {
            return payload;
        }
    }
}

void authenticate(Transport& connection, std::span<const std::uint8_t> session_id,
                  std::string_view user, const PeerKey& authorized) {
    const auto service_packet = receive_application(connection);
    Reader service{service_packet};
    if (service.u8() != service_request || service.text() != "ssh-userauth") {
        throw std::runtime_error("expected ssh-userauth service request");
    }
    service.finish();
    Writer response;
    response.u8(service_accept).text("ssh-userauth");
    connection.send(response.bytes);

    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto payload = receive_application(connection);
        Reader request{payload};
        if (request.u8() != userauth_request) {
            throw std::runtime_error("expected SSH_MSG_USERAUTH_REQUEST");
        }
        const auto username = request.text();
        const auto target_service = request.text();
        const auto method = request.text();
        if (method == "publickey") {
            const auto signed_request = request.u8() != 0;
            const auto algorithm = request.text();
            const auto key = request.blob();
            const auto signed_size = request.position();
            const auto signature = signed_request ? request.blob() : std::span<const std::uint8_t>{};
            request.finish();
            if (username == user && target_service == "ssh-connection" && algorithm == ed25519 &&
                std::ranges::equal(key, authorized.blob)) {
                Writer auth;
                if (!signed_request) {
                    auth.u8(publickey_ok).text(algorithm).blob(key);
                    connection.send(auth.bytes);
                    continue;
                }
                // RFC 4252 signs the first session ID and the request
                // exactly as sent, up to (and excluding) its signature.
                auth.blob(session_id).raw(std::span{payload}.first(signed_size));
                if (verify_ed25519(authorized.verifier.get(), auth.bytes, signature)) {
                    const std::array<std::uint8_t, 1> success{userauth_success};
                    connection.send(success);
                    return;
                }
            }
        }
        Writer failure;
        failure.u8(userauth_failure).text("publickey").u8(0);
        connection.send(failure.bytes);
    }
    throw std::runtime_error("SSH authentication attempt limit reached");
}

class SessionChannel {
public:
    SessionChannel(Transport& connection, int export_directory)
        : connection_(connection), sftp_(export_directory) {}

    void run() {
        while (!closed_) {
            const auto payload = receive_application(connection_);
            Reader message{payload};
            const auto type = message.u8();

            switch (type) {
            case global_request:
                reject_global(message);
                break;
            case channel_open:
                open(message);
                break;
            case channel_request:
                request(message);
                break;
            case channel_data:
                receive_data(message);
                break;
            case channel_window_adjust:
                adjust_window(message);
                break;
            case channel_eof:
                check_recipient(message);
                message.finish();
                peer_eof_ = true;
                break;
            case channel_close:
                check_recipient(message);
                message.finish();
                if (!close_sent_) {
                    send_channel(channel_close);
                }
                closed_ = true;
                break;
            default:
                throw std::runtime_error("SSH message outside the SFTP channel profile");
            }

            if (!closed_) {
                flush_responses();
                if (peer_eof_ && !close_sent_ && output_.empty()) {
                    finish_channel();
                }
            }
        }
    }

private:
    static constexpr std::uint32_t local_channel = 0;
    static constexpr std::uint32_t local_window = 256 * 1024;
    static constexpr std::uint32_t local_max_packet = 32 * 1024;
    static constexpr std::size_t output_limit = 4 * 1024 * 1024;

    void reject_global(Reader& message) {
        (void)message.text();
        const auto wants_reply = message.u8() != 0;
        if (wants_reply) {
            const std::array<std::uint8_t, 1> reply{request_failure};
            connection_.send(reply);
        }
    }

    void open(Reader& message) {
        const auto type = message.text();
        const auto peer = message.u32();
        const auto window = message.u32();
        const auto max_packet = message.u32();
        Writer reply;
        if (opened_ || type != "session" || max_packet == 0) {
            constexpr std::uint32_t administratively_prohibited = 1;
            reply.u8(channel_open_failure).u32(peer).u32(administratively_prohibited)
                 .text("this lab accepts one SFTP session channel").text("");
        } else {
            message.finish();
            peer_channel_ = peer;
            send_window_ = window;
            send_max_packet_ = std::min(max_packet, local_max_packet);
            opened_ = true;
            reply.u8(channel_open_confirmation).u32(peer_channel_).u32(local_channel)
                 .u32(local_window).u32(local_max_packet);
        }
        connection_.send(reply.bytes);
    }

    void check_recipient(Reader& message) const {
        if (!opened_ || message.u32() != local_channel) {
            throw std::runtime_error("unknown SSH channel");
        }
    }

    void send_channel(std::uint8_t type) {
        Writer reply;
        reply.u8(type).u32(peer_channel_);
        connection_.send(reply.bytes);
    }

    void request(Reader& message) {
        check_recipient(message);
        const auto type = message.text();
        const auto wants_reply = message.u8() != 0;
        bool accepted = false;
        if (type == "subsystem") {
            const auto subsystem = message.text();
            message.finish();
            accepted = !sftp_started_ && !peer_eof_ && subsystem == "sftp";
            if (accepted) {
                sftp_started_ = true;
                std::cerr << "sftp_subsystem_started\n";
            }
        }
        if (wants_reply) {
            send_channel(accepted ? channel_success : channel_failure);
        }
    }

    void receive_data(Reader& message) {
        check_recipient(message);
        const auto chunk = message.blob();
        message.finish();
        if (!sftp_started_ || peer_eof_ || chunk.size() > local_max_packet ||
            chunk.size() > receive_window_) {
            throw std::runtime_error("SFTP channel data arrived outside its advertised limits");
        }
        receive_window_ -= static_cast<std::uint32_t>(chunk.size());
        if (!chunk.empty()) {
            input_.insert(input_.end(), chunk.begin(), chunk.end());
            process_requests();
        }
        // Credit consumed by complete or buffered requests can be given back
        // in batches. Partial input is bounded by max_sftp_message.
        if (receive_window_ <= local_window / 2) {
            Writer credit;
            credit.u8(channel_window_adjust).u32(peer_channel_).u32(local_window - receive_window_);
            connection_.send(credit.bytes);
            receive_window_ = local_window;
        }
    }

    void process_requests() {
        std::size_t cursor = 0;
        while (input_.size() - cursor >= 4) {
            const auto remaining = std::span{input_}.subspan(cursor);
            const auto length = read_u32(remaining);
            if (length == 0 || length > max_sftp_message) {
                throw std::runtime_error("invalid SFTP packet length");
            }
            if (remaining.size() < 4 + length) {
                break;
            }
            const auto response = sftp_.handle(remaining.subspan(4, length));
            if (response.size() > output_limit - output_.size()) {
                throw std::runtime_error("SFTP response queue reached its byte limit");
            }
            output_.insert(output_.end(), response.begin(), response.end());
            flush_responses();
            cursor += 4 + length;
        }
        input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(cursor));
    }

    void adjust_window(Reader& message) {
        check_recipient(message);
        const auto credit = message.u32();
        message.finish();
        if (credit > UINT32_MAX - send_window_) {
            throw std::runtime_error("SSH window overflow");
        }
        send_window_ += credit;
    }

    void flush_responses() {
        std::size_t sent = 0;
        while (sent < output_.size() && send_window_ != 0) {
            const auto size = std::min<std::size_t>({output_.size() - sent, send_window_, send_max_packet_});
            Writer packet;
            packet.u8(channel_data).u32(peer_channel_).blob(std::span{output_}.subspan(sent, size));
            connection_.send(packet.bytes);
            sent += size;
            send_window_ -= static_cast<std::uint32_t>(size);
        }
        output_.erase(output_.begin(), output_.begin() + static_cast<std::ptrdiff_t>(sent));
    }

    void finish_channel() {
        if (!input_.empty()) {
            throw std::runtime_error("SSH channel ended during an SFTP message");
        }
        Writer exit_status;
        exit_status.u8(channel_request).u32(peer_channel_).text("exit-status").u8(0).u32(0);
        connection_.send(exit_status.bytes);
        send_channel(channel_eof);
        send_channel(channel_close);
        close_sent_ = true;
    }

    Transport& connection_;
    Sftp sftp_;
    Bytes input_;
    Bytes output_;
    std::uint32_t receive_window_ = local_window;
    std::uint32_t send_window_ = 0;
    std::uint32_t send_max_packet_ = 0;
    std::uint32_t peer_channel_ = 0;
    bool opened_ = false;
    bool sftp_started_ = false;
    bool peer_eof_ = false;
    bool close_sent_ = false;
    bool closed_ = false;
};

}  // namespace

void serve_ssh(int client, int stop_fd, EVP_PKEY* host_key, std::string_view user,
               const PeerKey& authorized, int export_directory) {
    Transport transport(client, stop_fd);
    const auto client_version = transport.exchange_versions();
    const auto session_id = key_exchange(transport, client_version, host_key);
    std::cerr << "sftp_ssh_keys_ready kex=curve25519-sha256 cipher=aes128-ctr mac=hmac-sha2-256\n";
    authenticate(transport, session_id, user, authorized);
    std::cerr << "sftp_ssh_authenticated\n";
    SessionChannel channel(transport, export_directory);
    channel.run();
}

}  // namespace lab::file_transfer
