#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <span>
#include <sstream>
#include <string_view>

namespace lab::trace {

inline bool enabled() {
    const auto* value = std::getenv("LAB_DEBUG");
    return value && std::string_view(value) == "1";
}

struct Address {
    std::uint32_t host_order;
};

inline std::ostream& operator<<(std::ostream& out, Address address) {
    const auto ip = address.host_order;
    return out << (ip >> 24) << '.' << ((ip >> 16) & 255) << '.'
               << ((ip >> 8) & 255) << '.' << (ip & 255);
}

struct IPv4 {
    std::span<const std::uint8_t> bytes;
};

inline std::ostream& operator<<(std::ostream& out, IPv4 packet) {
    const auto bytes = packet.bytes;
    if (bytes.size() < 20 || (bytes[0] >> 4) != 4) {
        return out;
    }
    const auto address = [bytes](std::size_t offset) {
        return Address{(std::uint32_t{bytes[offset]} << 24) |
                       (std::uint32_t{bytes[offset + 1]} << 16) |
                       (std::uint32_t{bytes[offset + 2]} << 8) |
                       std::uint32_t{bytes[offset + 3]}};
    };
    const auto word = [bytes](std::size_t offset) {
        return (unsigned{bytes[offset]} << 8) | bytes[offset + 1];
    };
    out << " src=" << address(12) << " dst=" << address(16)
        << " proto=" << unsigned{bytes[9]} << " ip_id=" << word(4)
        << " ttl=" << unsigned{bytes[8]};
    const auto ihl = std::size_t{bytes[0] & 0x0fU} * 4;
    const auto end = std::min(bytes.size(), static_cast<std::size_t>(word(2)));
    if (ihl >= 20 && end >= ihl + 8 && (word(6) & 0x1fff) == 0 &&
        bytes[9] == 1 && (bytes[ihl] == 0 || bytes[ihl] == 8)) {
        out << " icmp_type=" << unsigned{bytes[ihl]} << " icmp_id=" << word(ihl + 4)
            << " icmp_seq=" << word(ihl + 6);
    }
    return out;
}

template<class... Fields>
void log(std::string_view event, const Fields&... fields) {
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::ostringstream line;
    line << event << " ts_us=" << timestamp;
    (line << ... << fields);
    line << '\n';
    std::cerr << line.str();
}

}  // namespace lab::trace
