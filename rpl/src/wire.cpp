#include "rpl/wire.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <stdexcept>

namespace rpl {
namespace {

constexpr std::uint8_t pad1 = 0;
constexpr std::uint8_t configuration = 4;
constexpr std::uint8_t target = 5;
constexpr std::uint8_t transit = 6;
constexpr std::uint8_t solicited = 7;
constexpr std::size_t header_size = 4;

void word(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

std::uint16_t word(std::span<const std::uint8_t> from, std::size_t offset) {
    return static_cast<std::uint16_t>((static_cast<unsigned>(from[offset]) << 8) |
                                      from[offset + 1]);
}

void address(Bytes& out, const Address& value) {
    for (const auto octet : value.bytes) {
        out.push_back(octet);
    }
}

Address address(std::span<const std::uint8_t> from, std::size_t offset) {
    Address result;
    std::copy_n(from.begin() + static_cast<std::ptrdiff_t>(offset), 16, result.bytes.begin());
    return result;
}

void require(bool condition, const char* reason) {
    if (!condition) {
        throw std::invalid_argument(reason);
    }
}

struct Option {
    std::uint8_t type;
    std::span<const std::uint8_t> data;
};

class Options {
public:
    explicit Options(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    std::optional<Option> next() {
        while (!bytes_.empty()) {
            const auto type = bytes_.front();
            if (type == pad1) {
                bytes_ = bytes_.subspan(1);
                continue;
            }
            require(bytes_.size() >= 2, "truncated option header");
            const std::size_t length = bytes_[1];
            require(bytes_.size() >= 2 + length, "truncated option value");
            const auto data = bytes_.subspan(2, length);
            bytes_ = bytes_.subspan(2 + length);
            return Option{type, data};
        }
        return std::nullopt;
    }

    void skip_all() {
        while (next()) {}
    }

private:
    std::span<const std::uint8_t> bytes_;
};

void encode_body(Bytes& out, const Dis& message) {
    out.insert(out.end(), {0, 0});
    if (const auto& filter = message.solicited) {
        const auto flags = static_cast<std::uint8_t>((filter->version ? 0x80 : 0) |
                                                      (filter->instance ? 0x40 : 0) |
                                                      (filter->dodag ? 0x20 : 0));
        out.insert(out.end(), {solicited, 19, filter->instance.value_or(0), flags});
        address(out, filter->dodag.value_or(Address{}));
        out.push_back(filter->version.value_or(0));
    }
}

void encode_body(Bytes& out, const Dio& message) {
    require(message.mop <= 7 && message.preference <= 7, "invalid MOP or preference");
    out.push_back(message.instance);
    out.push_back(message.version);
    word(out, message.rank);
    const auto flags = static_cast<std::uint8_t>((message.grounded ? 0x80 : 0) |
                                                  (message.mop << 3) | message.preference);
    out.insert(out.end(), {flags, message.dtsn, 0, 0});
    address(out, message.dodag);
    if (const auto& config = message.config) {
        require(config->path_control_size <= 7, "invalid Path Control Size");
        out.insert(out.end(), {configuration, 14, config->path_control_size,
                               config->interval_doublings, config->interval_min, config->redundancy});
        word(out, config->max_rank_increase);
        word(out, config->min_hop_rank_increase);
        word(out, config->objective_code_point);
        out.insert(out.end(), {0, config->default_lifetime});
        word(out, config->lifetime_unit);
    }
}

std::uint8_t prefix_octet(const Prefix& prefix, std::size_t index) {
    const auto used = static_cast<unsigned>(prefix.length) - static_cast<unsigned>(index) * 8;
    const auto mask = used >= 8 ? 0xffU : 0xffU << (8 - used);
    return static_cast<std::uint8_t>(prefix.address.bytes[index] & mask);
}

void encode_body(Bytes& out, const Dao& message) {
    require(!(message.instance & 0x80) || message.dodag.has_value(), "local DAO requires DODAGID");
    require(!message.groups.empty(), "DAO requires target and transit");
    const auto flags = static_cast<std::uint8_t>((message.ack_requested ? 0x80 : 0) |
                                                  (message.dodag ? 0x40 : 0));
    out.insert(out.end(), {message.instance, flags, 0, message.sequence});
    if (message.dodag) {
        address(out, *message.dodag);
    }
    for (const auto& group : message.groups) {
        require(!group.targets.empty() && !group.transits.empty(), "incomplete DAO group");
        for (const auto& prefix : group.targets) {
            require(prefix.length <= 128, "invalid prefix length");
            const auto count = static_cast<std::uint8_t>((prefix.length + 7) / 8);
            out.insert(out.end(), {target, static_cast<std::uint8_t>(2 + count), 0, prefix.length});
            for (std::size_t index = 0; index < count; ++index) {
                out.push_back(prefix_octet(prefix, index));
            }
        }
        for (const auto& path : group.transits) {
            require(path.parents.size() <= 15, "too many Transit parents");
            out.insert(out.end(), {transit, static_cast<std::uint8_t>(4 + 16 * path.parents.size()),
                                   static_cast<std::uint8_t>(path.external ? 0x80 : 0),
                                   path.path_control, path.path_sequence, path.path_lifetime});
            for (const auto& parent : path.parents) {
                address(out, parent);
            }
        }
    }
}

void encode_body(Bytes& out, const DaoAck& message) {
    require(!(message.instance & 0x80) || message.dodag.has_value(), "local DAO-ACK requires DODAGID");
    const auto flags = static_cast<std::uint8_t>(message.dodag ? 0x80 : 0);
    out.insert(out.end(), {message.instance, flags, message.sequence, message.status});
    if (message.dodag) {
        address(out, *message.dodag);
    }
}

Dis decode_dis(std::span<const std::uint8_t> body) {
    require(body.size() >= 2, "short DIS");
    Dis result;
    Options options(body.subspan(2));
    while (const auto opt = options.next()) {
        if (opt->type != solicited) {
            continue;
        }
        require(opt->data.size() == 19 && !result.solicited, "invalid Solicited Information");
        const auto flags = opt->data[1];
        auto& fields = result.solicited.emplace();
        if (flags & 0x80) {
            fields.version = opt->data[18];
        }
        if (flags & 0x40) {
            fields.instance = opt->data[0];
        }
        if (flags & 0x20) {
            fields.dodag = address(opt->data, 2);
        }
    }
    return result;
}

Dio decode_dio(std::span<const std::uint8_t> body) {
    require(body.size() >= 24, "short DIO");
    const auto flags = body[4];
    Dio result{body[0], body[1], word(body, 2), (flags & 0x80) != 0,
               static_cast<std::uint8_t>((flags >> 3) & 7),
               static_cast<std::uint8_t>(flags & 7), body[5], address(body, 8), std::nullopt};
    Options options(body.subspan(24));
    while (const auto opt = options.next()) {
        if (opt->type != configuration) {
            continue;
        }
        const auto data = opt->data;
        require(data.size() == 14 && !result.config, "invalid DODAG Configuration");
        require((data[0] & 8) == 0, "unsecured DIO sets Authentication Enabled");
        result.config = DodagConfig{static_cast<std::uint8_t>(data[0] & 7), data[1], data[2],
                                    data[3], word(data, 4), word(data, 6), word(data, 8),
                                    data[11], word(data, 12)};
    }
    return result;
}

Prefix decode_prefix(std::span<const std::uint8_t> data) {
    require(data.size() >= 2 && data[1] <= 128, "invalid RPL Target");
    Prefix prefix{{}, data[1]};
    const auto count = static_cast<std::size_t>((prefix.length + 7) / 8);
    require(data.size() == 2 + count, "invalid Target prefix length");
    std::copy_n(data.begin() + 2, count, prefix.address.bytes.begin());
    if (count > 0) {
        prefix.address.bytes[count - 1] = prefix_octet(prefix, count - 1);
    }
    return prefix;
}

Transit decode_transit(std::span<const std::uint8_t> data) {
    require(data.size() >= 4 && (data.size() - 4) % 16 == 0, "invalid Transit Information");
    Transit result{(data[0] & 0x80) != 0, data[1], data[2], data[3], {}};
    for (std::size_t offset = 4; offset < data.size(); offset += 16) {
        result.parents.push_back(address(data, offset));
    }
    return result;
}

Dao decode_dao(std::span<const std::uint8_t> body) {
    require(body.size() >= 4, "short DAO");
    const bool has_address = (body[1] & 0x40) != 0;
    const std::size_t base = has_address ? 20 : 4;
    require(body.size() >= base && (!(body[0] & 0x80) || has_address), "invalid DAO DODAGID");
    Dao result{body[0], (body[1] & 0x80) != 0, body[3], std::nullopt, {}};
    if (has_address) {
        result.dodag = address(body, 4);
    }
    Options options(body.subspan(base));
    while (const auto opt = options.next()) {
        if (opt->type == target) {
            if (result.groups.empty() || !result.groups.back().transits.empty()) {
                result.groups.emplace_back();
            }
            result.groups.back().targets.push_back(decode_prefix(opt->data));
        } else if (opt->type == transit) {
            require(!result.groups.empty(), "Transit before Target");
            result.groups.back().transits.push_back(decode_transit(opt->data));
        }
    }
    require(!result.groups.empty() && !result.groups.back().transits.empty(), "incomplete DAO group");
    return result;
}

DaoAck decode_ack(std::span<const std::uint8_t> body) {
    require(body.size() >= 4, "short DAO-ACK");
    const bool has_address = (body[1] & 0x80) != 0;
    const std::size_t base = has_address ? 20 : 4;
    require(body.size() >= base && (!(body[0] & 0x80) || has_address), "invalid DAO-ACK DODAGID");
    Options(body.subspan(base)).skip_all();
    return {body[0], body[2], body[3], has_address ? std::optional{address(body, 4)} : std::nullopt};
}

}  // namespace

Address Address::parse(std::string_view text) {
    Address result;
    const std::string native(text);
    require(inet_pton(AF_INET6, native.c_str(), result.bytes.data()) == 1, "invalid IPv6 address");
    return result;
}

std::string Address::text() const {
    std::array<char, INET6_ADDRSTRLEN> result{};
    if (!inet_ntop(AF_INET6, bytes.data(), result.data(), result.size())) {
        throw std::runtime_error("cannot format IPv6 address");
    }
    return result.data();
}

bool Address::link_local() const {
    return bytes[0] == 0xfe && (bytes[1] & 0xc0) == 0x80;
}

bool Address::unicast() const {
    return bytes[0] != 0xff && *this != Address{};
}

std::string_view name(Code code) {
    switch (code) {
    case Code::dis: return "DIS";
    case Code::dio: return "DIO";
    case Code::dao: return "DAO";
    case Code::dao_ack: return "DAO-ACK";
    }
    return "unknown";
}

Code code_of(const Control& control) {
    return static_cast<Code>(control.index());
}

std::uint16_t checksum(std::span<const std::uint8_t> packet,
                       const Address& source, const Address& destination) {
    std::uint32_t sum = 58;  // IPv6 Next Header = ICMPv6
    const auto length = static_cast<std::uint32_t>(packet.size());
    sum += (length >> 16) + (length & 0xffff);
    const auto accumulate = [&sum](std::span<const std::uint8_t> bytes) {
        for (std::size_t index = 0; index + 1 < bytes.size(); index += 2) {
            sum += word(bytes, index);
            sum = (sum & 0xffff) + (sum >> 16);
        }
        if (bytes.size() % 2 != 0) {
            sum += static_cast<unsigned>(bytes.back()) << 8;
        }
    };
    accumulate(source.bytes);
    accumulate(destination.bytes);
    accumulate(packet);
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum);
}

Bytes encode(const Control& control, const Address& source, const Address& destination) {
    Bytes result{icmp_type, static_cast<std::uint8_t>(code_of(control)), 0, 0};
    std::visit([&](const auto& body) { encode_body(result, body); }, control);
    const auto sum = checksum(result, source, destination);
    result[2] = static_cast<std::uint8_t>(sum >> 8);
    result[3] = static_cast<std::uint8_t>(sum);
    return result;
}

Control decode(std::span<const std::uint8_t> packet,
               const Address& source, const Address& destination) {
    require(packet.size() >= header_size && packet[0] == icmp_type, "invalid ICMPv6 RPL header");
    require(checksum(packet, source, destination) == 0, "bad ICMPv6 checksum");
    const auto body = packet.subspan(header_size);
    switch (static_cast<Code>(packet[1])) {
    case Code::dis: return decode_dis(body);
    case Code::dio: return decode_dio(body);
    case Code::dao: return decode_dao(body);
    case Code::dao_ack: return decode_ack(body);
    }
    throw std::invalid_argument("RPL control code outside unsecured profile");
}

std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (const auto octet : bytes) {
        if (!result.empty()) {
            result.push_back(' ');
        }
        result.push_back(digits[octet >> 4]);
        result.push_back(digits[octet & 0x0f]);
    }
    return result;
}

}  // namespace rpl
