#include "lab/signal_fd.hpp"
#include "lab/rtcm.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <poll.h>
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

bool send_frame(std::stop_token stop, int socket, std::span<const std::uint8_t> frame) {
    while (!frame.empty() && !stop.stop_requested()) {
        const auto sent = send(socket, frame.data(), frame.size(), MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return false;
        }
        frame = frame.subspan(static_cast<std::size_t>(sent));
    }
    return frame.empty();
}

void replay(std::stop_token stop, int socket, const std::vector<Parser::Frame>& frames,
            std::chrono::milliseconds interval) {
    std::mutex mutex;
    std::condition_variable_any pacing;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
        for (const auto& frame : frames) {
            if (!send_frame(stop, socket, frame)) {
                return;
            }
            pacing.wait_for(lock, stop, interval, [] { return false; });
        }
    }
}

struct ReplayJob {
    std::atomic_bool done{false};
    std::jthread worker;

    ReplayJob(lab::Fd client, const std::vector<Parser::Frame>& frames,
              std::chrono::milliseconds interval)
        : worker([this, connection = std::move(client), &frames, interval](std::stop_token stop) mutable {
              try {
                  // Close on exit, before notifying the acceptor the slot is reusable.
                  const lab::Fd socket{std::move(connection)};
                  replay(stop, socket.get(), frames, interval);
              } catch (const std::exception& error) {
                  std::cerr << "rtcm_worker_error: " << error.what() << '\n';
              }
              done.store(true, std::memory_order_release);
          }) {}
};

class ReplayServer {
public:
    ReplayServer(const std::vector<Parser::Frame>& frames, std::chrono::milliseconds interval)
        : frames_(frames), interval_(interval) {}

    ~ReplayServer() {
        for (auto& job : jobs_) {
            if (job) {
                job->worker.request_stop();
            }
        }
    }

    void accept_one(int listener) {
        const int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0 && (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED)) {
            return;
        }
        lab::Fd client{fd, "accept"};
        const auto slot = std::ranges::find_if(jobs_, [](const auto& entry) {
            return !entry || entry->done.load(std::memory_order_acquire);
        });
        if (slot == jobs_.end()) {
            std::cerr << "rtcm_client_rejected reason=capacity\n";
            return;
        }
        constexpr timeval timeout{2, 0};
        if (setsockopt(client.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
            lab::throw_errno("setsockopt SO_SNDTIMEO");
        }
        *slot = std::make_unique<ReplayJob>(std::move(client), frames_, interval_);
    }

private:
    const std::vector<Parser::Frame>& frames_;
    std::chrono::milliseconds interval_;
    std::array<std::unique_ptr<ReplayJob>, 8> jobs_{};
};
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 4) {
        std::cerr << "usage: rtcm_server <listen-ip:port> <file> <interval-ms>\n";
        return 2;
    }
    const auto endpoint = lab::endpoint(argv[1]);
    const auto interval = std::chrono::milliseconds{
        lab::positive_number(argv[3], 60000, "interval-ms")};
    const auto signals = lab::signal_source({SIGINT, SIGTERM});
    const auto frames = load_frames(argv[2]);
    const lab::Fd listener{socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0),
                           "TCP socket"};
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
    ReplayServer server(frames, interval);
    pollfd fds[]{{signals.get(), POLLIN, 0}, {listener.get(), POLLIN, 0}};
    for (;;) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            lab::throw_errno("poll RTCM server");
        }
        if ((fds[0].revents & POLLIN) != 0 && lab::next_signal(signals.get())) {
            break;
        }
        if ((fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            throw std::runtime_error("RTCM listener became unavailable");
        }
        if ((fds[1].revents & POLLIN) != 0) {
            server.accept_one(listener.get());
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "rtcm_server: " << error.what() << '\n';
    return 1;
}
