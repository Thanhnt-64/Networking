#pragma once

#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace lab::file_transfer {

using Bytes = std::vector<std::uint8_t>;

inline std::uint32_t read_u32(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 4) {
        throw std::runtime_error("truncated uint32");
    }
    return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) |
           (std::uint32_t{bytes[2]} << 8) | bytes[3];
}

// SSH and SFTP share these big-endian numbers and length-prefixed strings.
class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}

    std::size_t position() const { return position_; }
    bool empty() const { return position_ == data_.size(); }

    std::span<const std::uint8_t> take(std::size_t size) {
        if (size > data_.size() - position_) {
            throw std::runtime_error("truncated wire field");
        }
        const auto field = data_.subspan(position_, size);
        position_ += size;
        return field;
    }

    std::uint8_t u8() { return take(1)[0]; }
    std::uint32_t u32() { return read_u32(take(4)); }
    std::uint64_t u64() {
        const auto high = u32();
        return (std::uint64_t{high} << 32) | u32();
    }
    std::span<const std::uint8_t> blob() { return take(u32()); }
    std::string_view text() {
        const auto bytes = blob();
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }

    void finish() const {
        if (!empty()) {
            throw std::runtime_error("unexpected trailing wire data");
        }
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t position_ = 0;
};

class Writer {
public:
    Bytes bytes;

    Writer& raw(std::span<const std::uint8_t> value) {
        if (!value.empty()) {
            bytes.insert(bytes.end(), value.begin(), value.end());
        }
        return *this;
    }

    Writer& u8(std::uint8_t value) {
        bytes.push_back(value);
        return *this;
    }

    Writer& u32(std::uint32_t value) {
        for (int shift : {24, 16, 8, 0}) {
            u8(static_cast<std::uint8_t>(value >> shift));
        }
        return *this;
    }

    Writer& u64(std::uint64_t value) {
        return u32(static_cast<std::uint32_t>(value >> 32)).u32(static_cast<std::uint32_t>(value));
    }

    Writer& blob(std::span<const std::uint8_t> value) {
        if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("wire string is too large");
        }
        return u32(static_cast<std::uint32_t>(value.size())).raw(value);
    }

    Writer& text(std::string_view value) {
        return blob({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
    }

    // The SSH exchange hash uses a positive, minimally encoded mpint.
    Writer& positive_mpint(std::span<const std::uint8_t> value) {
        while (!value.empty() && value.front() == 0) {
            value = value.subspan(1);
        }
        if (!value.empty() && (value.front() & 0x80U) != 0) {
            return u32(static_cast<std::uint32_t>(value.size() + 1)).u8(0).raw(value);
        }
        return blob(value);
    }
};

}  // namespace lab::file_transfer
