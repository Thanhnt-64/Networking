#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lab::gtpu {

inline constexpr std::size_t header_size = 8;
inline constexpr std::size_t max_udp_payload = 65507;
inline constexpr std::uint8_t basic_flags = 0x30;  // Version 1, PT 1, E/S/PN clear.
inline constexpr std::uint8_t g_pdu = 0xff;

enum class DecodeError {
    none,
    malformed,
    unsupported,
    unknown_teid,
    bad_ipv4,
    unexpected_peer,
    unexpected_ue,
};

inline bool valid_ipv4(std::span<const std::uint8_t> packet) {
    if (packet.size() < 20 || (packet[0] >> 4) != 4) {
        return false;
    }
    const std::size_t header_length = (packet[0] & 0x0f) * 4U;
    const std::size_t total_length = (static_cast<unsigned>(packet[2]) << 8) | packet[3];
    return header_length >= 20 && header_length <= total_length &&
           total_length == packet.size();
}

inline std::size_t encode_into(std::uint32_t teid, std::span<const std::uint8_t> packet,
                               std::span<std::uint8_t> output) {
    if (teid == 0 || packet.size() > max_udp_payload - header_size ||
        output.size() < header_size + packet.size() || !valid_ipv4(packet)) {
        return 0;
    }

    const auto length = static_cast<std::uint16_t>(packet.size());
    const std::array<std::uint8_t, header_size> header{
        basic_flags, g_pdu,
        static_cast<std::uint8_t>(length >> 8), static_cast<std::uint8_t>(length),
        static_cast<std::uint8_t>(teid >> 24), static_cast<std::uint8_t>(teid >> 16),
        static_cast<std::uint8_t>(teid >> 8), static_cast<std::uint8_t>(teid),
    };
    std::copy(header.begin(), header.end(), output.begin());
    std::copy(packet.begin(), packet.end(), output.begin() + header_size);
    return header_size + packet.size();
}

inline std::vector<std::uint8_t> encode(std::uint32_t teid,
                                        std::span<const std::uint8_t> packet) {
    if (packet.size() > max_udp_payload - header_size) {
        return {};
    }
    std::vector<std::uint8_t> datagram(header_size + packet.size());
    datagram.resize(encode_into(teid, packet, datagram));
    return datagram;
}

struct Decoded {
    DecodeError error;
    std::span<const std::uint8_t> packet;
    std::uint32_t teid = 0;
};

// A successful packet view borrows the input datagram.
inline Decoded parse(std::span<const std::uint8_t> datagram) {
    if (datagram.size() < header_size || datagram.size() > max_udp_payload) {
        return {DecodeError::malformed, {}};
    }
    if (datagram[0] != basic_flags || datagram[1] != g_pdu) {
        return {DecodeError::unsupported, {}};
    }
    const std::size_t length = (static_cast<unsigned>(datagram[2]) << 8) | datagram[3];
    if (length != datagram.size() - header_size) {
        return {DecodeError::malformed, {}};
    }
    const std::uint32_t teid = (std::uint32_t{datagram[4]} << 24) |
                               (std::uint32_t{datagram[5]} << 16) |
                               (std::uint32_t{datagram[6]} << 8) | datagram[7];
    if (teid == 0) {
        return {DecodeError::unknown_teid, {}};
    }
    auto packet = datagram.subspan(header_size);
    if (!valid_ipv4(packet)) {
        return {DecodeError::bad_ipv4, {}, teid};
    }
    return {DecodeError::none, packet, teid};
}

inline Decoded decode(std::span<const std::uint8_t> datagram, std::uint32_t expected_teid) {
    const auto decoded = parse(datagram);
    if (decoded.error == DecodeError::none && decoded.teid != expected_teid) {
        return {DecodeError::unknown_teid, {}};
    }
    return decoded;
}

}  // namespace lab::gtpu
