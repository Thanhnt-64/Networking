#pragma once

#include "lab/linux_io.hpp"

#include <csignal>
#include <initializer_list>
#include <optional>
#include <sys/signalfd.h>

namespace lab {

// Construct before spawning workers so they inherit the blocked signal mask.
inline Fd signal_source(std::initializer_list<int> signals) {
    sigset_t mask;
    sigemptyset(&mask);
    for (const auto signal : signals) {
        sigaddset(&mask, signal);
    }
    if (sigprocmask(SIG_BLOCK, &mask, nullptr) < 0) {
        throw_errno("sigprocmask");
    }
    return Fd{signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC), "signalfd"};
}

inline std::optional<std::uint32_t> next_signal(int fd) {
    signalfd_siginfo info{};
    const auto result = read(fd, &info, sizeof(info));
    if (result < 0 && (errno == EAGAIN || errno == EINTR)) {
        return std::nullopt;
    }
    if (result != sizeof(info)) {
        throw std::runtime_error("could not read signal event");
    }
    return info.ssi_signo;
}

}  // namespace lab
