#include "lab/linux_io.hpp"
#include "lab/rtcm.hpp"

#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sys/socket.h>
#include <thread>

namespace {
using lab::rtcm::Parser;

std::vector<Parser::Frame> load_frames(const char* path) {
    std::ifstream input{path, std::ios::binary};
    if (!input) {
        throw std::runtime_error(std::string("cannot open RTCM file ") + path);
    }

    Parser parser;
    std::vector<Parser::Frame> frames;
    auto append = [&frames](std::vector<Parser::Frame> batch) {
        frames.insert(frames.end(), std::make_move_iterator(batch.begin()),
                      std::make_move_iterator(batch.end()));
    };

    std::array<std::uint8_t, 4096> buffer;
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        append(parser.feed(std::span{buffer}.first(static_cast<std::size_t>(input.gcount()))));
    }
    if (!input.eof() || input.bad()) {
        throw std::runtime_error("error reading RTCM file");
    }
    append(parser.finish());
    if (frames.empty()) {
        throw std::runtime_error("RTCM file contains no valid frame");
    }
    std::cerr << "rtcm_server_frames=" << frames.size() << " bad_crc=" << parser.bad_crc()
              << '\n';
    return frames;
}

bool send_frame(int socket, std::span<const std::uint8_t> frame) {
    while (!frame.empty()) {
        const auto sent = send(socket, frame.data(), frame.size(), MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return false;
        }
        frame = frame.subspan(static_cast<std::size_t>(sent));
    }
    return true;
}

void replay(int socket, const std::vector<Parser::Frame>& frames,
            std::chrono::milliseconds interval) {
    while (true) {
        for (const auto& frame : frames) {
            if (!send_frame(socket, frame)) {
                return;
            }
            std::this_thread::sleep_for(interval);
        }
    }
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 4) {
        std::cerr << "usage: rtcm_server <listen-ip:port> <file> <interval-ms>\n";
        return 2;
    }
    const auto endpoint = lab::endpoint(argv[1]);
    const auto interval = std::chrono::milliseconds{
        lab::positive_number(argv[3], 60000, "interval-ms")};
    const auto frames = load_frames(argv[2]);
    const lab::Fd listener{socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "TCP socket"};
    constexpr int reuse = 1;
    if (setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        lab::throw_errno("setsockopt SO_REUSEADDR");
    }
    if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) < 0) {
        lab::throw_errno("bind TCP");
    }
    if (listen(listener.get(), 8) < 0) {
        lab::throw_errno("listen TCP");
    }
    std::cerr << "rtcm_server_ready endpoint=" << argv[1] << '\n';
    while (true) {
        const int fd = accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0 && errno == EINTR) {
            continue;
        }
        const lab::Fd client{fd, "accept"};
        constexpr timeval timeout{2, 0};
        if (setsockopt(client.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
            lab::throw_errno("setsockopt SO_SNDTIMEO");
        }
        replay(client.get(), frames, interval);
    }
} catch (const std::exception& error) {
    std::cerr << "rtcm_server: " << error.what() << '\n';
    return 1;
}
