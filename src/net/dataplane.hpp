#pragma once

#include "prefix_table.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace lab::net {

using Frame = std::vector<std::uint8_t>;
using Mac = std::array<std::uint8_t, 6>;
using Clock = std::chrono::steady_clock;

// Offsets refer to fields whose presence was validated by the caller.
std::uint16_t read16(std::span<const std::uint8_t> bytes, std::size_t offset);
std::uint32_t read32(std::span<const std::uint8_t> bytes, std::size_t offset);
void write16(std::span<std::uint8_t> bytes, std::size_t offset, std::uint16_t value);
void write32(std::span<std::uint8_t> bytes, std::size_t offset, std::uint32_t value);
std::uint16_t checksum(std::span<const std::uint8_t> bytes);
Frame insert_vlan_tag(const Frame& frame, std::uint16_t type, std::uint16_t tag);

struct Transmission {
    std::size_t port;
    Frame frame;
};

struct SwitchPort {
    bool trunk;
    std::vector<std::uint16_t> vlans;
};

class Switch {
public:
    explicit Switch(std::vector<SwitchPort> ports, bool debug = false);
    std::vector<Transmission> ingest(std::size_t ingress, Frame frame, Clock::time_point now);

private:
    struct Entry {
        std::size_t port;
        Clock::time_point seen;
    };
    std::vector<SwitchPort> ports_;
    bool debug_;
    std::map<std::pair<std::uint16_t, Mac>, Entry> mac_table_;
};

struct RouterPort {
    Mac mac;
    std::uint32_t ip;
    unsigned prefix;
    std::size_t mtu = 1500;
};

// IPv4 values use host-order integers. A route without a next hop is on-link.
struct Route {
    std::uint32_t network;
    unsigned prefix;
    std::size_t port;
    std::optional<std::uint32_t> next_hop;
};

class Router {
public:
    explicit Router(std::vector<RouterPort> ports, std::vector<Route> static_routes = {},
                    bool debug = false);
    std::vector<Transmission> ingest(std::size_t ingress, Frame frame, Clock::time_point now);
    std::vector<Transmission> tick(Clock::time_point now);

private:
    struct Neighbor {
        Mac mac;
        Clock::time_point expires;
    };
    struct Pending {
        Clock::time_point last_attempt;
        unsigned attempts;
        std::vector<Frame> packets;
    };
    using Key = std::pair<std::size_t, std::uint32_t>;

    void receive_arp(std::size_t ingress, const Frame& frame, Clock::time_point now,
                     std::vector<Transmission>& output);
    void receive_ipv4(std::size_t ingress, Frame frame, Clock::time_point now,
                      std::vector<Transmission>& output);
    void resolve_and_send(const Route& route, Frame packet, Clock::time_point now,
                          std::vector<Transmission>& output);
    void send_icmp_error(std::size_t ingress, const Frame& original, std::uint8_t type,
                         std::uint8_t code, std::uint16_t mtu, Clock::time_point now,
                         std::vector<Transmission>& output);
    Frame arp_request(const Key& key) const;
    const Route* route_to(std::uint32_t address) const;

    std::vector<RouterPort> ports_;
    bool debug_;
    Ipv4PrefixTable<Route> routes_;
    std::map<Key, Neighbor> neighbors_;
    std::map<Key, Pending> pending_;
};

}  // namespace lab::net
