#include "lab/gtpu.hpp"
#include "lab/rtcm.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* label) {
    if (!condition) {
        throw std::runtime_error(label);
    }
}

void gtpu_tests() {
    using namespace lab::gtpu;
    constexpr std::array<std::uint8_t, 20> packet{
        0x45, 0, 0, 20, 0, 0, 0, 0, 64, 1, 0, 0,
        10, 10, 0, 1, 10, 20, 0, 1,
    };
    constexpr std::uint32_t teid = 0x01020304;
    constexpr std::array<std::uint8_t, 8> wire_header{0x30, 0xff, 0, 20, 1, 2, 3, 4};
    const auto bytes = encode(teid, packet);
    check(bytes.size() == header_size + packet.size(), "GTP-U encoded size");
    check(std::equal(wire_header.begin(), wire_header.end(), bytes.begin()),
          "GTP-U wire header");
    const auto decoded = decode(bytes, teid);
    check(decoded.error == DecodeError::none &&
              std::ranges::equal(decoded.packet, packet), "GTP-U round trip");
    check(decode(bytes, 0x80000000).error == DecodeError::unknown_teid, "GTP-U wrong TEID");
    check(decode(std::span{bytes}.first(7), teid).error == DecodeError::malformed,
          "GTP-U truncated header");
    check(decode(std::span{bytes}.first(bytes.size() - 1), teid).error == DecodeError::malformed,
          "GTP-U truncated payload");

    auto mutated = bytes;
    mutated[0] = 0x34;
    check(decode(mutated, teid).error == DecodeError::unsupported, "GTP-U E flag");
    mutated = bytes;
    mutated[1] = 1;
    check(decode(mutated, teid).error == DecodeError::unsupported, "GTP-U Echo Request");
    mutated = bytes;
    mutated[8] = 0x44;
    check(decode(mutated, teid).error == DecodeError::bad_ipv4, "IPv4 IHL minimum");
    mutated = bytes;
    mutated[11] -= 1;
    check(decode(mutated, teid).error == DecodeError::bad_ipv4, "IPv4 total length mismatch");
    check(encode(0, packet).empty(), "GTP-U zero TEID");
}

lab::rtcm::Parser::Frame rtcm_frame() {
    lab::rtcm::Parser::Frame frame{0xd3, 0, 3, 0x43, 0x20, 9};
    const auto crc = lab::rtcm::crc24q(frame);
    frame.push_back(static_cast<std::uint8_t>(crc >> 16));
    frame.push_back(static_cast<std::uint8_t>(crc >> 8));
    frame.push_back(static_cast<std::uint8_t>(crc));
    return frame;
}

void rtcm_tests() {
    using namespace lab::rtcm;
    constexpr std::array<std::uint8_t, 9> crc_input{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    check(crc24q(crc_input) == 0xcde703, "CRC-24Q known vector");

    const auto frame = rtcm_frame();
    Parser parser;
    for (std::size_t i = 0; i + 1 < frame.size(); ++i) {
        check(parser.feed(std::span{frame}.subspan(i, 1)).empty(), "RTCM waits for full CRC");
    }
    auto frames = parser.feed(std::span{frame}.last(1));
    check(frames.size() == 1 && frames[0] == frame && message_type(frames[0]) == 1074,
          "RTCM incremental parser");

    auto corrupt = frame;
    corrupt.back() ^= 1;
    std::vector<std::uint8_t> batch{0, 1, 0xd3, 0xfc, 0, 0xd3, 0, 0};
    batch.insert(batch.end(), corrupt.begin(), corrupt.end());
    batch.insert(batch.end(), frame.begin(), frame.end());
    batch.insert(batch.end(), frame.begin(), frame.end());
    frames = parser.feed(batch);
    check(frames.size() == 2 && frames[0] == frame && frames[1] == frame && parser.bad_crc() == 1,
          "RTCM CRC rejection, resynchronization, and coalesced TCP frames");

    std::vector<std::uint8_t> interrupted{0xd3, 3, 0xff};
    interrupted.insert(interrupted.end(), frame.begin(), frame.end());
    check(parser.feed(interrupted).empty(), "RTCM buffers a candidate until length is known");
    frames = parser.finish();
    check(frames.size() == 1 && frames[0] == frame, "RTCM EOF resynchronization");
    check(parser.finish().empty(), "RTCM EOF clears pending data");
}
}  // namespace

int main() try {
    gtpu_tests();
    rtcm_tests();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
