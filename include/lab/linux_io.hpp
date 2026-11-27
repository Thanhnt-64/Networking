#pragma once

#include <arpa/inet.h>
#include <charconv>
#include <cerrno>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace lab {

[[noreturn]] inline void throw_errno(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

class Fd {
public:
    explicit Fd(int value, const char* operation) : value_(value) {
        if (value < 0) {
            throw_errno(operation);
        }
    }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}

    ~Fd() {
        if (value_ >= 0) {
            close(value_);
        }
    }

    [[nodiscard]] int get() const { return value_; }

private:
    int value_;
};

inline std::uint32_t positive_number(std::string_view text, std::uint32_t maximum,
                                     const char* label, int base = 10) {
    std::uint32_t value = 0;
    if (!text.empty()) {
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(),
                                                  value, base);
        if (error == std::errc{} && end == text.data() + text.size() &&
            value > 0 && value <= maximum) {
            return value;
        }
    }
    throw std::invalid_argument(std::string("invalid ") + label);
}

inline sockaddr_in endpoint(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) {
        throw std::invalid_argument("expected IPv4:port");
    }
    const std::string address{text.substr(0, colon)};
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(static_cast<std::uint16_t>(
        positive_number(text.substr(colon + 1), 65535, "port")));
    if (inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1) {
        throw std::invalid_argument("invalid IPv4 address");
    }
    return endpoint;
}

}  // namespace lab
