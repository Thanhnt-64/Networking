#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lab::rtcm {

inline constexpr std::uint8_t preamble = 0xd3;
inline constexpr std::size_t header_size = 3;
inline constexpr std::size_t crc_size = 3;

inline std::uint32_t crc24q(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0;
    for (const auto byte : bytes) {
        crc ^= std::uint32_t{byte} << 16;
        for (int bit = 0; bit < 8; ++bit) {
            crc <<= 1;
            if ((crc & 0x1000000) != 0) {
                crc ^= 0x1864cfb;
            }
        }
    }
    return crc;
}

inline unsigned message_type(std::span<const std::uint8_t> frame) {
    return (static_cast<unsigned>(frame[header_size]) << 4) |
           (frame[header_size + 1] >> 4);
}

class Parser {
public:
    using Frame = std::vector<std::uint8_t>;

    std::vector<Frame> feed(std::span<const std::uint8_t> bytes) {
        pending_.insert(pending_.end(), bytes.begin(), bytes.end());
        return parse(false);
    }

    // At EOF a candidate claiming bytes past the end cannot be a frame.
    std::vector<Frame> finish() {
        auto frames = parse(true);
        pending_.clear();
        return frames;
    }

    [[nodiscard]] std::size_t bad_crc() const {
        return bad_crc_;
    }

private:
    std::vector<Frame> parse(bool at_eof) {
        std::vector<Frame> frames;
        std::size_t cursor = 0;
        const std::span<const std::uint8_t> bytes{pending_};
        while (cursor < bytes.size()) {
            if (bytes[cursor] != preamble) {
                ++cursor;
                continue;
            }
            const auto remaining = bytes.subspan(cursor);
            if (remaining.size() < header_size) {
                break;
            }
            const std::size_t payload_length =
                (static_cast<unsigned>(remaining[1] & 0x03) << 8) | remaining[2];
            if ((remaining[1] & 0xfc) != 0 || payload_length < 2) {
                ++cursor;
                continue;
            }
            const std::size_t crc_offset = header_size + payload_length;
            const std::size_t frame_length = crc_offset + crc_size;
            if (remaining.size() < frame_length) {
                if (at_eof) {
                    ++cursor;
                    continue;
                }
                break;
            }
            const std::uint32_t expected = (std::uint32_t{remaining[crc_offset]} << 16) |
                                           (std::uint32_t{remaining[crc_offset + 1]} << 8) |
                                           remaining[crc_offset + 2];
            if (crc24q(remaining.first(crc_offset)) != expected) {
                ++bad_crc_;
                ++cursor;
                continue;
            }
            frames.emplace_back(remaining.begin(), remaining.begin() + frame_length);
            cursor += frame_length;
        }
        pending_.erase(pending_.begin(), pending_.begin() + cursor);
        return frames;
    }

    std::vector<std::uint8_t> pending_;
    std::size_t bad_crc_ = 0;
};

}  // namespace lab::rtcm
