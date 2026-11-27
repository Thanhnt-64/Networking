#include "tunnel/reactor.hpp"

#include <fcntl.h>
#include <iostream>
#include <linux/if_tun.h>
#include <net/if.h>
#include <sys/ioctl.h>

namespace {

using lab::Fd;

Fd attach_tun(const std::string& device) {
    Fd tun{open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC), "open TUN"};
    ifreq request{};
    request.ifr_flags = IFF_TUN | IFF_NO_PI;
    device.copy(request.ifr_name, device.size());
    if (ioctl(tun.get(), TUNSETIFF, &request) < 0) {
        const auto message = "attach TUN " + device;
        lab::throw_errno(message.c_str());
    }
    return tun;
}

}  // namespace

int main(int argc, char** argv) try {
    using namespace lab::tunnel;
    if (argc == 3 && std::string_view(argv[1]) == "--check-config") {
        const auto config = load_config(argv[2]);
        std::cout << "valid sessions=" << config.sessions.entries().size() << '\n';
    } else if (argc == 3 && std::string_view(argv[1]) == "--config") {
        run_tunnel(load_config(argv[2]), argv[2], attach_tun);
    } else if (argc == 6) {
        Config config{parse_endpoint(argv[2]),
                      SessionTable{{Session{argv[1], parse_endpoint(argv[3]), parse_teid(argv[4]),
                                             parse_teid(argv[5]), std::nullopt}}}};
        run_tunnel(std::move(config), {}, attach_tun);
    } else {
        std::cerr << "usage: gtp_tunnel --config FILE\n"
                     "       gtp_tunnel --check-config FILE\n"
                     "       gtp_tunnel TUN LOCAL_IP:PORT PEER_IP:PORT TX_TEID RX_TEID\n";
        return 2;
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "gtp_tunnel: " << error.what() << '\n';
    return 1;
}
