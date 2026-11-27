#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rpl {

using Bytes = std::vector<std::uint8_t>;
using Rank = std::uint16_t;
inline constexpr Rank infinite_rank = 0xffff;
inline constexpr std::uint8_t icmp_type = 155;
inline constexpr std::uint8_t single_path_control = 0x80;

struct Address {
    std::array<std::uint8_t, 16> bytes{};
    auto operator<=>(const Address&) const = default;
    [[nodiscard]] static Address parse(std::string_view text);
    [[nodiscard]] std::string text() const;
    [[nodiscard]] bool link_local() const;
    [[nodiscard]] bool unicast() const;
};

inline constexpr Address all_rpl_nodes{{0xff, 0x02, 0, 0, 0, 0, 0, 0,
                                       0, 0, 0, 0, 0, 0, 0, 0x1a}};

struct DodagConfig {
    std::uint8_t path_control_size = 0;
    std::uint8_t interval_doublings = 20;
    std::uint8_t interval_min = 3;
    std::uint8_t redundancy = 10;
    Rank max_rank_increase = 0;
    Rank min_hop_rank_increase = 256;
    std::uint16_t objective_code_point = 0;
    std::uint8_t default_lifetime = 12;
    std::uint16_t lifetime_unit = 1;
    bool operator==(const DodagConfig&) const = default;
};

struct Solicited {
    std::optional<std::uint8_t> instance;
    std::optional<std::uint8_t> version;
    std::optional<Address> dodag;
    bool operator==(const Solicited&) const = default;
};

struct Dis {
    std::optional<Solicited> solicited;
    bool operator==(const Dis&) const = default;
};

struct Dio {
    std::uint8_t instance = 0;
    std::uint8_t version = 240;
    Rank rank = infinite_rank;
    bool grounded = true;
    std::uint8_t mop = 2;
    std::uint8_t preference = 0;
    std::uint8_t dtsn = 240;
    Address dodag;
    std::optional<DodagConfig> config;
    bool operator==(const Dio&) const = default;
};

struct Prefix {
    Address address;
    std::uint8_t length = 128;
    bool operator==(const Prefix&) const = default;
};

struct Transit {
    bool external = false;
    std::uint8_t path_control = single_path_control;
    std::uint8_t path_sequence = 240;
    std::uint8_t path_lifetime = 0;
    std::vector<Address> parents;
    bool operator==(const Transit&) const = default;
};

struct DaoGroup {
    std::vector<Prefix> targets;
    std::vector<Transit> transits;
    bool operator==(const DaoGroup&) const = default;
};

struct Dao {
    std::uint8_t instance = 0;
    bool ack_requested = true;
    std::uint8_t sequence = 240;
    std::optional<Address> dodag;
    std::vector<DaoGroup> groups;
    bool operator==(const Dao&) const = default;
};

struct DaoAck {
    std::uint8_t instance = 0;
    std::uint8_t sequence = 240;
    std::uint8_t status = 0;
    std::optional<Address> dodag;
    bool operator==(const DaoAck&) const = default;
};

using Control = std::variant<Dis, Dio, Dao, DaoAck>;
enum class Code : std::uint8_t { dis, dio, dao, dao_ack };

[[nodiscard]] std::string_view name(Code code);
[[nodiscard]] Code code_of(const Control& control);
[[nodiscard]] Bytes encode(const Control& control, const Address& source, const Address& destination);
[[nodiscard]] Control decode(std::span<const std::uint8_t> packet,
                             const Address& source, const Address& destination);
[[nodiscard]] std::uint16_t checksum(std::span<const std::uint8_t> packet,
                                     const Address& source, const Address& destination);
[[nodiscard]] std::string hex(std::span<const std::uint8_t> bytes);

}  // namespace rpl
