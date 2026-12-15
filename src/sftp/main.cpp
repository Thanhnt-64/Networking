#include "ssh_server.hpp"
#include "lab/signal_fd.hpp"

#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>

namespace {

lab::Fd listen_at(const sockaddr_in& address) {
    lab::Fd listener{socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), "SSH socket"};
    const int reuse = 1;
    if (setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        lab::throw_errno("set SSH listener options");
    }
    if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        lab::throw_errno("bind SSH listener");
    }
    if (listen(listener.get(), 8) < 0) {
        lab::throw_errno("listen SSH");
    }
    return listener;
}

}  // namespace

int main(int argc, char** argv) try {
    using namespace lab::file_transfer;
    if (argc == 3 && std::string_view(argv[1]) == "--host-public-key") {
        const auto key = load_host_key(argv[2]);
        std::cout << public_key_line(key.get()) << '\n';
        return 0;
    }
    if (argc != 6) {
        std::cerr << "usage: sftp_server LISTEN_IP:PORT EXPORT_DIR HOST_KEY_PEM USER AUTHORIZED_KEY\n"
                     "       sftp_server --host-public-key HOST_KEY_PEM\n";
        return 2;
    }
    const auto address = lab::endpoint(argv[1]);
    const std::string_view user = argv[4];
    if (user.empty() || user.size() > 64) {
        throw std::invalid_argument("expected a lab username of 1 to 64 bytes");
    }
    const auto host = load_host_key(argv[3]);
    const auto authorized = load_authorized_key(argv[5]);
    const lab::Fd directory{open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC),
                            "open SFTP export directory"};
    const auto signals = lab::signal_source({SIGINT, SIGTERM});
    const auto listener = listen_at(address);
    std::cerr << "sftp_server_ready endpoint=" << argv[1] << '\n';

    pollfd watched[]{{listener.get(), POLLIN, 0}, {signals.get(), POLLIN, 0}};
    while (true) {
        if (poll(watched, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            lab::throw_errno("poll SFTP listener");
        }
        if (watched[1].revents != 0) {
            break;
        }
        if ((watched[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            throw std::runtime_error("SFTP listener became unavailable");
        }
        if ((watched[0].revents & POLLIN) == 0) {
            continue;
        }
        const auto accepted = accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC);
        if (accepted < 0 && (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED)) {
            continue;
        }
        const lab::Fd client{accepted, "accept SSH client"};
        try {
            serve_ssh(client.get(), signals.get(), host.get(), user, authorized, directory.get());
        } catch (const ServerStopping&) {
            break;
        } catch (const PeerClosed&) {
            // The connection and unfinished upload handles are cleaned up by RAII.
        } catch (const std::exception& error) {
            std::cerr << "sftp_session_closed reason=" << error.what() << '\n';
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "sftp_server: " << error.what() << '\n';
    return 1;
}
