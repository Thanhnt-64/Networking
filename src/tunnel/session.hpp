#pragma once

#include "lab/gtpu.hpp"

#include <istream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lab::tunnel {

// All addresses and ports in the domain model are in host byte order.
struct Endpoint {
    std::uint32_t address;
    std::uint16_t port;
    bool operator==(const Endpoint&) const = default;
};

enum class Role { gnb, upf };

struct Session {
    std::string device;
    Endpoint peer;
    std::uint32_t tx_teid;
    std::uint32_t rx_teid;
    std::optional<std::uint32_t> ue;
    Role role = Role::gnb;

    [[nodiscard]] bool accepts_inner(std::span<const std::uint8_t> packet, bool from_tun) const;
};

struct Received {
    gtpu::DecodeError error;
    static constexpr auto no_session = std::numeric_limits<std::size_t>::max();
    std::size_t index = no_session;
    std::span<const std::uint8_t> packet{};
    std::uint32_t teid = 0;
};

class SessionTable {
public:
    explicit SessionTable(std::vector<Session> sessions);

    [[nodiscard]] const std::vector<Session>& entries() const { return entries_; }
    [[nodiscard]] Received receive(Endpoint peer, std::span<const std::uint8_t> datagram) const;

private:
    std::vector<Session> entries_;
    std::unordered_map<std::uint32_t, std::size_t> receive_index_;
};

struct Config {
    Endpoint listen;
    SessionTable sessions;
};

[[nodiscard]] Endpoint parse_endpoint(std::string_view text);
[[nodiscard]] std::uint32_t parse_teid(std::string_view text);
[[nodiscard]] Config parse_config(std::istream& input);
[[nodiscard]] Config load_config(const std::string& path);
[[nodiscard]] bool same_interfaces(const Config& active, const Config& candidate);

}  // namespace lab::tunnel
