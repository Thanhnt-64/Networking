#include "lab/linux_io.hpp"
#include "lab/rtcm.hpp"
#include "lab/trace.hpp"

#include <array>
#include <chrono>
#include <iostream>
#include <limits>
#include <poll.h>
#include <sys/socket.h>

namespace {
using Clock = std::chrono::steady_clock;

bool wait_for(int fd, short events, Clock::time_point deadline) {
    pollfd watched{fd, events, 0};
    for (;;) {
        const auto remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) {
            return false;
        }
        const auto timeout_ms = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
        const int status = poll(&watched, 1, static_cast<int>(timeout_ms));
        if (status >= 0) {
            return status > 0;
        }
        if (errno != EINTR) {
            lab::throw_errno("poll socket");
        }
    }
}

void connect_before(int socket, const sockaddr_in& endpoint, Clock::time_point deadline) {
    if (connect(socket, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) == 0) {
        return;
    }
    if (errno != EINPROGRESS && errno != EINTR) {
        lab::throw_errno("connect TCP");
    }
    if (!wait_for(socket, POLLOUT, deadline)) {
        throw std::runtime_error("TCP connect timed out");
    }
    int result = 0;
    socklen_t size = sizeof(result);
    if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &result, &size) < 0) {
        lab::throw_errno("getsockopt SO_ERROR");
    }
    if (result != 0) {
        throw std::system_error(result, std::generic_category(), "connect TCP");
    }
}

void receive_rtcm(int socket, std::uint32_t target, Clock::time_point deadline,
                  Clock::time_point started) {
    lab::rtcm::Parser parser;
    std::array<std::uint8_t, 4096> buffer;
    std::uint32_t received = 0;

    auto report = [&](const std::vector<lab::rtcm::Parser::Frame>& frames) {
        for (const auto& frame : frames) {
            if (received == target) {
                return;
            }
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - started);
            std::cout << "rtcm_valid=" << ++received << " type=" << lab::rtcm::message_type(frame)
                      << " elapsed_ms=" << elapsed.count() << std::endl;
        }
    };

    while (received < target && wait_for(socket, POLLIN, deadline)) {
        const auto size = recv(socket, buffer.data(), buffer.size(), 0);
        if (size == 0) {
            report(parser.finish());
            break;
        }
        if (size < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                continue;
            }
            lab::throw_errno("recv TCP");
        }
        report(parser.feed(std::span{buffer}.first(static_cast<std::size_t>(size))));
    }
    if (lab::trace::enabled()) {
        lab::trace::log("rtcm_stream", " valid=", received, " target=", target,
                        " bad_crc=", parser.bad_crc());
    }
    if (received != target) {
        throw std::runtime_error("RTCM stream ended or timed out after " +
                                 std::to_string(received) + " valid frames");
    }
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 3 && argc != 4) {
        std::cerr << "usage: rover_client <server-ip:port> <target-frame-count> [timeout-ms]\n";
        return 2;
    }
    const auto endpoint = lab::endpoint(argv[1]);
    const auto target = lab::positive_number(argv[2], std::numeric_limits<std::uint32_t>::max(),
                                             "target-frame-count");
    const auto timeout_ms = argc == 4 ? lab::positive_number(argv[3], 300000, "timeout-ms") : 5000;
    const auto started = Clock::now();
    const auto deadline = started + std::chrono::milliseconds{timeout_ms};
    const lab::Fd socket_fd{socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0),
                           "TCP socket"};
    connect_before(socket_fd.get(), endpoint, deadline);
    if (lab::trace::enabled()) {
        lab::trace::log("rover_connected", " peer=", argv[1]);
    }
    receive_rtcm(socket_fd.get(), target, deadline, started);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "rover_client: " << error.what() << '\n';
    return 1;
}
