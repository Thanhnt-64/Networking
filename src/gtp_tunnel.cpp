#include "lab/gtpu.hpp"
#include "lab/linux_io.hpp"

#include <array>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <linux/if_tun.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>

namespace {
volatile std::sig_atomic_t running = 1;

void stop(int) {
    running = 0;
}

void install_handlers() {
    struct sigaction action{};
    action.sa_handler = stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, nullptr) < 0 ||
        sigaction(SIGTERM, &action, nullptr) < 0) {
        lab::throw_errno("sigaction");
    }
}

std::uint32_t parse_teid(std::string_view text) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    if (text.starts_with("0x") || text.starts_with("0X")) {
        return lab::positive_number(text.substr(2), maximum, "TEID", 16);
    }
    return lab::positive_number(text, maximum, "TEID");
}

struct Counters {
    std::size_t tx = 0;
    std::size_t rx = 0;
    std::size_t unknown_teid = 0;
    std::size_t invalid = 0;
    std::size_t io_errors = 0;
};

void send_packet(int tun, int udp, std::uint32_t teid, Counters& counters) {
    std::array<std::uint8_t, 65535> buffer;
    const auto size = read(tun, buffer.data(), buffer.size());
    if (size <= 0) {
        if (size == 0 || (errno != EAGAIN && errno != EINTR)) {
            ++counters.io_errors;
        }
        return;
    }
    const auto packet = std::span{buffer}.first(static_cast<std::size_t>(size));
    const auto datagram = lab::gtpu::encode(teid, packet);
    if (datagram.empty()) {
        ++counters.invalid;
        return;
    }
    if (send(udp, datagram.data(), datagram.size(), 0) ==
        static_cast<ssize_t>(datagram.size())) {
        ++counters.tx;
    } else {
        ++counters.io_errors;
    }
}

void receive_packet(int udp, int tun, std::uint32_t teid, Counters& counters) {
    std::array<std::uint8_t, lab::gtpu::max_udp_payload> buffer;
    const auto size = recv(udp, buffer.data(), buffer.size(), 0);
    if (size < 0) {
        if (errno != EAGAIN && errno != EINTR) {
            ++counters.io_errors;
        }
        return;
    }
    const auto datagram = std::span{buffer}.first(static_cast<std::size_t>(size));
    const auto [error, packet] = lab::gtpu::decode(datagram, teid);
    if (error == lab::gtpu::DecodeError::unknown_teid) {
        ++counters.unknown_teid;
        if (counters.unknown_teid == 1) {
            std::cerr << "unknown_teid=1 expected=" << teid << '\n';
        }
        return;
    }
    if (error != lab::gtpu::DecodeError::none) {
        ++counters.invalid;
        return;
    }
    if (write(tun, packet.data(), packet.size()) == static_cast<ssize_t>(packet.size())) {
        ++counters.rx;
    } else {
        ++counters.io_errors;
    }
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 6) {
        std::cerr << "usage: gtp_tunnel <tun-ifname> <local-ip:port> <peer-ip:port>"
                     " <tx-teid> <rx-teid>\n";
        return 2;
    }
    const std::string_view interface{argv[1]};
    if (interface.empty() || interface.size() >= IFNAMSIZ) {
        throw std::invalid_argument("invalid TUN interface name");
    }
    const auto local = lab::endpoint(argv[2]);
    const auto peer = lab::endpoint(argv[3]);
    const auto tx_teid = parse_teid(argv[4]);
    const auto rx_teid = parse_teid(argv[5]);

    install_handlers();
    const lab::Fd tun{open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC), "open TUN"};
    ifreq request{};
    request.ifr_flags = IFF_TUN | IFF_NO_PI;
    interface.copy(request.ifr_name, interface.size());
    if (ioctl(tun.get(), TUNSETIFF, &request) < 0) {
        lab::throw_errno("TUNSETIFF");
    }

    const lab::Fd udp{socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0),
                      "UDP socket"};
    if (bind(udp.get(), reinterpret_cast<const sockaddr*>(&local), sizeof(local)) < 0) {
        lab::throw_errno("bind UDP");
    }
    if (connect(udp.get(), reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) < 0) {
        lab::throw_errno("connect UDP");
    }

    std::cerr << "gtp_tunnel_ready tun=" << interface << " tx_teid=" << tx_teid
              << " rx_teid=" << rx_teid << '\n';
    Counters counters;
    pollfd fds[]{{tun.get(), POLLIN, 0}, {udp.get(), POLLIN, 0}};
    while (running) {
        if (poll(fds, 2, 250) < 0) {
            if (errno == EINTR) {
                continue;
            }
            lab::throw_errno("poll tunnel");
        }
        if ((fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            throw std::runtime_error("TUN became unavailable");
        }
        if ((fds[0].revents & POLLIN) != 0) {
            send_packet(tun.get(), udp.get(), tx_teid, counters);
        }
        if ((fds[1].revents & (POLLHUP | POLLNVAL)) != 0) {
            throw std::runtime_error("UDP socket became unavailable");
        }
        if ((fds[1].revents & (POLLIN | POLLERR)) != 0) {
            receive_packet(udp.get(), tun.get(), rx_teid, counters);
        }
    }
    std::cerr << "gtp_tunnel_stopped tx=" << counters.tx << " rx=" << counters.rx
              << " unknown_teid=" << counters.unknown_teid << " invalid=" << counters.invalid
              << " io_errors=" << counters.io_errors << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "gtp_tunnel: " << error.what() << '\n';
    return 1;
}
