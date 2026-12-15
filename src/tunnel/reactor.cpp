#include "lab/signal_fd.hpp"
#include "lab/trace.hpp"
#include "reactor.hpp"

#include <array>
#include <iostream>
#include <sys/epoll.h>

namespace {

using lab::Fd;
using lab::gtpu::DecodeError;
using lab::tunnel::Config;
using lab::tunnel::Endpoint;
using lab::tunnel::Received;
namespace trace = lab::trace;
constexpr std::uint32_t udp_event = 0;
constexpr std::uint32_t signal_event = 1;
constexpr std::uint32_t first_tun_event = 2;

sockaddr_in socket_address(Endpoint endpoint) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(endpoint.address);
    address.sin_port = htons(endpoint.port);
    return address;
}

std::string_view drop_reason(DecodeError error) {
    switch (error) {
    case DecodeError::malformed: return "malformed_gtpu";
    case DecodeError::unsupported: return "unsupported_gtpu";
    case DecodeError::unknown_teid: return "unknown_teid";
    case DecodeError::bad_ipv4: return "bad_inner_ipv4";
    case DecodeError::unexpected_peer: return "unexpected_peer";
    case DecodeError::unexpected_ue: return "unexpected_ue";
    case DecodeError::none: return "ok";
    }
    return "invalid";
}

Fd bind_udp(Endpoint endpoint) {
    Fd udp{socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), "UDP socket"};
    const auto address = socket_address(endpoint);
    if (bind(udp.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        lab::throw_errno("bind UDP");
    }
    return udp;
}

struct SessionCounters {
    std::uint64_t tx = 0;
    std::uint64_t rx = 0;
    std::uint64_t tx_bytes = 0;
    std::uint64_t rx_bytes = 0;
    std::uint64_t unexpected_peer = 0;
    std::uint64_t unexpected_ue = 0;
};

class TunnelReactor {
public:
    TunnelReactor(Config config, std::string path, const lab::tunnel::DeviceFactory& open_device)
        : config_(std::move(config)), path_(std::move(path)), signals_(lab::signal_source({SIGINT, SIGTERM, SIGHUP, SIGUSR1})),
          udp_(bind_udp(config_.listen)), epoll_(epoll_create1(EPOLL_CLOEXEC), "epoll_create1"),
          session_stats_(config_.sessions.entries().size()) {
        monitor(udp_.get(), udp_event);
        monitor(signals_.get(), signal_event);
        for (const auto& session : config_.sessions.entries()) {
            const auto tag = first_tun_event + static_cast<std::uint32_t>(tuns_.size());
            tuns_.push_back(open_device(session.device));
            monitor(tuns_.back().get(), tag);
        }
    }

    void run() {
        std::cerr << "gtp_tunnel_ready sessions=" << tuns_.size() << " generation=" << generation_
                  << '\n';
        print_config();
        std::array<epoll_event, 32> events{};
        while (running_) {
            const auto ready = epoll_wait(epoll_.get(), events.data(),
                                          static_cast<int>(events.size()), -1);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                lab::throw_errno("epoll_wait");
            }
            for (const auto& event : std::span{events}.first(static_cast<std::size_t>(ready))) {
                dispatch(event);
                if (!running_) {
                    break;
                }
            }
        }
        print_stats("gtp_tunnel_stopped");
    }

private:
    void monitor(int fd, std::uint32_t tag) {
        epoll_event event{};
        event.events = EPOLLIN;
        event.data.u32 = tag;
        if (epoll_ctl(epoll_.get(), EPOLL_CTL_ADD, fd, &event) < 0) {
            lab::throw_errno("epoll_ctl");
        }
    }

    void dispatch(const epoll_event& event) {
        constexpr auto budget = 32;
        const auto tag = event.data.u32;
        if (tag == signal_event) {
            handle_signal();
            return;
        }
        if ((event.events & EPOLLHUP) != 0 ||
            (tag >= first_tun_event && (event.events & EPOLLERR) != 0)) {
            throw std::runtime_error("tunnel endpoint became unavailable");
        }
        for (int attempt = 0; attempt < budget; ++attempt) {
            const bool consumed = tag == udp_event ? receive_datagram() : send_datagram(tag - first_tun_event);
            if (!consumed) {
                break;
            }
        }
    }

    void handle_signal() {
        switch (lab::next_signal(signals_.get()).value_or(0)) {
        case SIGHUP: reload(); break;
        case SIGUSR1: print_stats("gtp_tunnel_stats"); break;
        case SIGINT:
        case SIGTERM: running_ = false; break;
        }
    }

    void reload() {
        try {
            if (path_.empty()) {
                throw std::runtime_error("reload requires --config");
            }
            auto candidate = lab::tunnel::load_config(path_);
            if (!lab::tunnel::same_interfaces(config_, candidate)) {
                throw std::runtime_error("listen endpoint or TUN list changed; restart required");
            }
            std::swap(config_, candidate);
            std::cerr << "gtp_tunnel_reloaded generation=" << ++generation_ << '\n';
            print_config();
        } catch (const std::exception& error) {
            std::cerr << "gtp_tunnel_reload_rejected generation=" << generation_
                      << " reason=" << error.what() << '\n';
        }
    }

    void print_config() const {
        if (!debug_) {
            return;
        }
        for (const auto& session : config_.sessions.entries()) {
            trace::log("gtp_session_config", " generation=", generation_, " tun=", session.device,
                       " rx_teid=", session.rx_teid, " tx_teid=", session.tx_teid,
                       " peer=", trace::Address{session.peer.address}, ':', session.peer.port);
        }
    }

    void log_packet(std::string_view event, std::string_view direction, std::size_t index,
                    Endpoint peer, std::uint32_t teid, std::span<const std::uint8_t> packet,
                    std::string_view reason = "ok", int error_number = 0) const {
        if (!debug_) {
            return;
        }
        const auto device = index == Received::no_session ? std::string_view{"-"} :
            std::string_view{config_.sessions.entries()[index].device};
        trace::log(event, " generation=", generation_, " dir=", direction, " tun=", device,
                   " teid=", teid, " peer=", trace::Address{peer.address}, ':', peer.port,
                   " reason=", reason, " errno=", error_number,
                   " inner_bytes=", packet.size(), trace::IPv4{packet});
    }

    bool send_datagram(std::size_t index) {
        const auto& session = config_.sessions.entries()[index];
        const auto size = read(tuns_[index].get(), inner_.data(), inner_.size());
        if (size <= 0) {
            if (size == 0 || (errno != EAGAIN && errno != EINTR)) {
                const int error_number = size < 0 ? errno : 0;
                ++io_errors_;
                log_packet("gtp_drop", "tx", index, session.peer, session.tx_teid, {},
                           size == 0 ? "tun_eof" : "tun_read", error_number);
            }
            return false;
        }
        const auto packet = std::span{inner_}.first(static_cast<std::size_t>(size));
        const auto encoded = lab::gtpu::encode_into(session.tx_teid, packet, outer_);
        if (encoded == 0) {
            ++invalid_;
            log_packet("gtp_drop", "tx", index, session.peer, session.tx_teid, packet,
                       "invalid_inner_or_oversize");
        } else if (!session.accepts_inner(packet, true)) {
            ++session_stats_[index].unexpected_ue;
            log_packet("gtp_drop", "tx", index, session.peer, session.tx_teid, packet,
                       "unexpected_ue");
        } else {
            const auto peer = socket_address(session.peer);
            const auto sent = sendto(udp_.get(), outer_.data(), encoded, 0,
                                     reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
            if (sent == static_cast<ssize_t>(encoded)) {
                ++session_stats_[index].tx;
                session_stats_[index].tx_bytes += packet.size();
                log_packet("gtp_tx", "tx", index, session.peer, session.tx_teid, packet);
            } else {
                const int error_number = sent < 0 ? errno : 0;
                ++io_errors_;
                log_packet("gtp_drop", "tx", index, session.peer, session.tx_teid, packet,
                           "udp_send", error_number);
            }
        }
        return true;
    }

    bool receive_datagram() {
        sockaddr_in source{};
        socklen_t address_len = sizeof(source);
        const auto size = recvfrom(udp_.get(), outer_.data(), outer_.size(), 0,
                                   reinterpret_cast<sockaddr*>(&source), &address_len);
        if (size < 0) {
            if (errno != EAGAIN && errno != EINTR) {
                const int error_number = errno;
                ++io_errors_;
                log_packet("gtp_drop", "rx", Received::no_session, {}, 0, {},
                           "udp_receive", error_number);
            }
            return false;
        }
        const Endpoint peer{ntohl(source.sin_addr.s_addr), ntohs(source.sin_port)};
        const auto datagram = std::span{outer_}.first(static_cast<std::size_t>(size));
        const auto received = config_.sessions.receive(peer, datagram);
        if (received.error != DecodeError::none && debug_) {
            const auto inner = datagram.size() >= lab::gtpu::header_size ?
                datagram.subspan(lab::gtpu::header_size) : std::span<std::uint8_t>{};
            log_packet("gtp_drop", "rx", received.index, peer, received.teid,
                       inner, drop_reason(received.error));
        }
        switch (received.error) {
        case DecodeError::none: {
            const auto written = write(tuns_[received.index].get(), received.packet.data(),
                                       received.packet.size());
            if (written == static_cast<ssize_t>(received.packet.size())) {
                ++session_stats_[received.index].rx;
                session_stats_[received.index].rx_bytes += received.packet.size();
                log_packet("gtp_rx", "rx", received.index, peer, received.teid, received.packet);
            } else {
                const int error_number = written < 0 ? errno : 0;
                ++io_errors_;
                log_packet("gtp_drop", "rx", received.index, peer, received.teid,
                           received.packet, "tun_write", error_number);
            }
            break;
        }
        case DecodeError::unknown_teid:
            if (++unknown_teid_ == 1) {
                trace::log("unknown_teid=1", " generation=", generation_,
                           " teid=", received.teid, " peer=", trace::Address{peer.address}, ':', peer.port);
            }
            break;
        case DecodeError::unexpected_peer: ++session_stats_[received.index].unexpected_peer; break;
        case DecodeError::unexpected_ue: ++session_stats_[received.index].unexpected_ue; break;
        default: ++invalid_; break;
        }
        return true;
    }

    void print_stats(const char* event) const {
        std::uint64_t tx = 0;
        std::uint64_t rx = 0;
        for (std::size_t index = 0; index < session_stats_.size(); ++index) {
            const auto& stats = session_stats_[index];
            tx += stats.tx;
            rx += stats.rx;
            std::cerr << "gtp_session_stats generation=" << generation_
                      << " tun=" << config_.sessions.entries()[index].device
                      << " tx=" << stats.tx << " rx=" << stats.rx
                      << " tx_bytes=" << stats.tx_bytes << " rx_bytes=" << stats.rx_bytes
                      << " unexpected_peer=" << stats.unexpected_peer
                      << " unexpected_ue=" << stats.unexpected_ue << '\n';
        }
        std::cerr << event << " generation=" << generation_ << " tx=" << tx << " rx=" << rx
                  << " unknown_teid=" << unknown_teid_ << " invalid=" << invalid_
                  << " io_errors=" << io_errors_ << '\n';
    }

    Config config_;
    std::string path_;
    Fd signals_;
    Fd udp_;
    Fd epoll_;
    std::vector<Fd> tuns_;
    std::vector<SessionCounters> session_stats_;
    std::array<std::uint8_t, 65535> inner_;
    std::array<std::uint8_t, lab::gtpu::max_udp_payload> outer_;
    const bool debug_ = trace::enabled();
    bool running_ = true;
    std::uint64_t generation_ = 1;
    std::uint64_t unknown_teid_ = 0;
    std::uint64_t invalid_ = 0;
    std::uint64_t io_errors_ = 0;
};

}  // namespace

void lab::tunnel::run_tunnel(Config config, std::string path, const DeviceFactory& open_device) {
    TunnelReactor{std::move(config), std::move(path), open_device}.run();
}
