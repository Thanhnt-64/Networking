#include "dataplane.hpp"
#include "lab/trace.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace lab::net {
namespace {

using namespace std::chrono_literals;
constexpr std::size_t ethernet_size = 14;
constexpr std::size_t ipv4_min_size = 20;
constexpr std::size_t arp_size = 28;
constexpr std::uint16_t vlan_type = 0x8100;
constexpr std::uint16_t provider_vlan_type = 0x88a8;
constexpr std::uint16_t arp_type = 0x0806;
constexpr std::uint16_t ipv4_type = 0x0800;
constexpr Mac broadcast{255, 255, 255, 255, 255, 255};
constexpr std::uint8_t icmp_protocol = 1;
constexpr std::uint16_t fragment_offset_mask = 0x1fff;
constexpr std::uint16_t dont_fragment = 0x4000;

Mac mac_at(const Frame& frame, std::size_t offset) {
    Mac address{};
    std::copy_n(frame.data() + offset, address.size(), address.begin());
    return address;
}

void put_mac(Frame& frame, std::size_t offset, const Mac& address) {
    std::copy(address.begin(), address.end(), frame.data() + offset);
}

bool is_group_mac(const Mac& mac) {
    return (mac[0] & 1) != 0;
}

bool is_unicast_mac(const Mac& mac) {
    return !is_group_mac(mac) && mac != Mac{};
}

bool has_vlan(const SwitchPort& port, std::uint16_t vlan) {
    return std::ranges::find(port.vlans, vlan) != port.vlans.end();
}

bool is_vlan_tag(std::uint16_t type) {
    return type == vlan_type || type == provider_vlan_type;
}

std::uint32_t mask(unsigned prefix) {
    return prefix == 0 ? 0 : UINT32_MAX << (32 - prefix);
}

bool is_special_ip(std::uint32_t address) {
    const auto first_octet = address >> 24;
    return first_octet == 0 || first_octet == 127 || first_octet >= 224;
}

bool is_directed_broadcast(std::uint32_t address, const RouterPort& port) {
    const auto netmask = mask(port.prefix);
    return port.prefix < 31 && address == (port.ip | ~netmask);
}

Frame ethernet_frame(const Mac& destination, const Mac& source, std::uint16_t type,
                     std::span<const std::uint8_t> payload) {
    Frame frame(std::max<std::size_t>(60, ethernet_size + payload.size()), 0);
    put_mac(frame, 0, destination);
    put_mac(frame, 6, source);
    write16(frame, 12, type);
    std::ranges::copy(payload, frame.begin() + ethernet_size);
    return frame;
}

Frame arp_frame(const RouterPort& port, const Mac& destination, std::uint16_t opcode,
                const Mac& target_mac, std::uint32_t target_ip) {
    Frame payload(arp_size, 0);
    write16(payload, 0, 1);  // Ethernet
    write16(payload, 2, ipv4_type);
    payload[4] = 6;
    payload[5] = 4;
    write16(payload, 6, opcode);
    put_mac(payload, 8, port.mac);
    write32(payload, 14, port.ip);
    put_mac(payload, 18, target_mac);
    write32(payload, 24, target_ip);
    return ethernet_frame(destination, port.mac, arp_type, payload);
}

Frame icmp_packet(std::uint32_t source, std::uint32_t destination, Frame message) {
    write16(message, 2, 0);
    write16(message, 2, checksum(message));
    Frame packet(ipv4_min_size + message.size(), 0);
    packet[0] = 0x45;
    write16(packet, 2, static_cast<std::uint16_t>(packet.size()));
    write16(packet, 6, dont_fragment);
    packet[8] = 64;
    packet[9] = icmp_protocol;
    write32(packet, 12, source);
    write32(packet, 16, destination);
    write16(packet, 10, checksum(std::span(packet).first(ipv4_min_size)));
    std::ranges::copy(message, packet.begin() + ipv4_min_size);
    return packet;
}

bool is_icmp_error(std::uint8_t type) {
    return type == 3 || type == 4 || type == 5 || type == 11 || type == 12;
}

}  // namespace

std::uint16_t read16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return static_cast<std::uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

std::uint32_t read32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(read16(bytes, offset)) << 16) | read16(bytes, offset + 2);
}

void write16(std::span<std::uint8_t> bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value >> 8);
    bytes[offset + 1] = static_cast<std::uint8_t>(value);
}

void write32(std::span<std::uint8_t> bytes, std::size_t offset, std::uint32_t value) {
    write16(bytes, offset, static_cast<std::uint16_t>(value >> 16));
    write16(bytes, offset + 2, static_cast<std::uint16_t>(value));
}

std::uint16_t checksum(std::span<const std::uint8_t> bytes) {
    std::uint32_t sum = 0;
    std::size_t index = 0;
    while (index + 1 < bytes.size()) {
        sum += read16(bytes, index);
        sum = (sum & 0xffff) + (sum >> 16);
        index += 2;
    }
    if (index != bytes.size()) {
        sum += static_cast<std::uint32_t>(bytes[index]) << 8;
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum);
}

Frame insert_vlan_tag(const Frame& frame, std::uint16_t type, std::uint16_t tag) {
    Frame tagged(frame.size() + 4);
    std::copy_n(frame.begin(), 12, tagged.begin());
    write16(tagged, 12, type);
    write16(tagged, 14, tag);
    std::copy(frame.begin() + 12, frame.end(), tagged.begin() + 16);
    return tagged;
}

Switch::Switch(std::vector<SwitchPort> ports, bool debug)
    : ports_(std::move(ports)), debug_(debug) {
    if (ports_.size() < 2) {
        throw std::invalid_argument("switch requires at least two ports");
    }
    for (const auto& port : ports_) {
        if (port.vlans.empty() || (!port.trunk && port.vlans.size() != 1) ||
            std::ranges::any_of(port.vlans, [](std::uint16_t vlan) {
                return vlan < 1 || vlan > 4094;
            })) {
            throw std::invalid_argument("invalid switch port VLAN configuration");
        }
    }
}

std::vector<Transmission> Switch::ingest(std::size_t ingress, Frame frame, Clock::time_point now) {
    const auto drop = [&](std::string_view reason, std::uint16_t vlan = 0) {
        if (debug_) {
            trace::log("switch_drop", " in=", ingress, " vlan=", vlan, " reason=", reason);
        }
    };
    if (ingress >= ports_.size() || frame.size() < ethernet_size) {
        drop("invalid_frame");
        return {};
    }

    const auto source = mac_at(frame, 6);
    const auto destination = mac_at(frame, 0);
    // Reserved link-local control frames such as STP and LLDP stay on their link.
    constexpr Mac reserved_prefix{0x01, 0x80, 0xc2, 0, 0, 0};
    if (!is_unicast_mac(source) ||
        (std::equal(destination.begin(), destination.begin() + 5, reserved_prefix.begin()) &&
         destination.back() <= 0x0f)) {
        drop("filtered_mac");
        return {};
    }

    const auto& input = ports_[ingress];
    const auto type = read16(frame, 12);
    std::uint16_t tag = input.vlans.front();
    if (input.trunk) {
        if (type != vlan_type || frame.size() < ethernet_size + 4 || is_vlan_tag(read16(frame, 16))) {
            drop("trunk_requires_single_tag");
            return {};
        }
        tag = read16(frame, 14);
    } else if (is_vlan_tag(type)) {
        drop("tagged_on_access");
        return {};
    }
    const auto vlan = static_cast<std::uint16_t>(tag & 0x0fff);
    if (!has_vlan(input, vlan)) {
        drop("vlan_not_allowed", vlan);
        return {};
    }

    std::erase_if(mac_table_, [now](const auto& item) { return now - item.second.seen >= 300s; });
    const auto source_key = std::pair{vlan, source};
    constexpr std::size_t max_mac_entries = 4096;
    if (mac_table_.size() < max_mac_entries || mac_table_.contains(source_key)) {
        mac_table_[source_key] = {ingress, now};
    }

    const auto learned = is_group_mac(destination) ? mac_table_.end() :
                         mac_table_.find({vlan, destination});
    std::vector<Transmission> output;
    for (std::size_t index = 0; index < ports_.size(); ++index) {
        if (index == ingress || !has_vlan(ports_[index], vlan) ||
            (learned != mac_table_.end() && learned->second.port != index)) {
            continue;
        }
        if (!input.trunk && ports_[index].trunk) {
            output.push_back({index, insert_vlan_tag(frame, vlan_type, tag)});
            continue;
        }
        Frame forwarded = frame;
        if (input.trunk && !ports_[index].trunk) {
            forwarded.erase(forwarded.begin() + 12, forwarded.begin() + 16);
        }
        output.push_back({index, std::move(forwarded)});
    }
    if (debug_) {
        if (output.empty()) {
            const bool same_port = learned != mac_table_.end() && learned->second.port == ingress;
            drop(same_port ? "destination_on_ingress" : "no_egress_for_vlan", vlan);
        }
        const auto payload = std::span<const std::uint8_t>(frame).subspan(
            ethernet_size + (input.trunk ? 4 : 0));
        const auto protocol = input.trunk ? read16(frame, 16) : type;
        for (const auto& item : output) {
            trace::log("switch_forward", " in=", ingress, " out=", item.port,
                       " vlan=", vlan, " out_tagged=", ports_[item.port].trunk,
                       " mode=", learned == mac_table_.end() ? "flood" : "unicast",
                       " ethertype=", protocol,
                       trace::IPv4{protocol == ipv4_type ? payload : std::span<const std::uint8_t>{}});
        }
    }
    return output;
}

Router::Router(std::vector<RouterPort> ports, std::vector<Route> static_routes, bool debug)
    : ports_(std::move(ports)), debug_(debug) {
    if (ports_.size() < 2) {
        throw std::invalid_argument("router requires at least two ports");
    }
    for (std::size_t index = 0; index < ports_.size(); ++index) {
        const auto& port = ports_[index];
        if (port.prefix < 1 || port.prefix > 32 || port.mtu < 68 || port.mtu > 65535 ||
            !is_unicast_mac(port.mac) || is_special_ip(port.ip) || is_directed_broadcast(port.ip, port)) {
            throw std::invalid_argument("invalid router port configuration");
        }
        const auto network = port.ip & mask(port.prefix);
        routes_.insert(network, port.prefix, {network, port.prefix, index, std::nullopt});
    }
    for (auto route : static_routes) {
        if (route.prefix > 32 || route.port >= ports_.size()) {
            throw std::invalid_argument("invalid route prefix or port");
        }
        if (route.next_hop) {
            const auto& port = ports_[route.port];
            if (((port.ip ^ *route.next_hop) & mask(port.prefix)) != 0 ||
                is_special_ip(*route.next_hop) || is_directed_broadcast(*route.next_hop, port) ||
                *route.next_hop == port.ip) {
                throw std::invalid_argument("next hop must be a unicast neighbor on the egress port");
            }
        }
        route.network &= mask(route.prefix);
        routes_.insert(route.network, route.prefix, route);
    }
}

const Route* Router::route_to(std::uint32_t address) const {
    return routes_.lookup(address);
}

std::vector<Transmission> Router::ingest(std::size_t ingress, Frame frame, Clock::time_point now) {
    std::vector<Transmission> output;
    if (ingress >= ports_.size() || frame.size() < ethernet_size ||
        !is_unicast_mac(mac_at(frame, 6))) {
        return output;
    }
    const auto destination = mac_at(frame, 0);
    const auto type = read16(frame, 12);
    if (type == arp_type && (destination == ports_[ingress].mac || destination == broadcast)) {
        receive_arp(ingress, frame, now, output);
    } else if (type == ipv4_type && destination == ports_[ingress].mac) {
        frame.erase(frame.begin(), frame.begin() + ethernet_size);
        receive_ipv4(ingress, std::move(frame), now, output);
    }
    return output;
}

void Router::receive_arp(std::size_t ingress, const Frame& frame, Clock::time_point now,
                         std::vector<Transmission>& output) {
    if (frame.size() < ethernet_size + arp_size || read16(frame, 14) != 1 ||
        read16(frame, 16) != ipv4_type || frame[18] != 6 || frame[19] != 4) {
        return;
    }
    const auto opcode = read16(frame, 20);
    const auto sender_mac = mac_at(frame, 22);
    const auto sender = read32(frame, 28);
    const auto& port = ports_[ingress];
    if ((opcode != 1 && opcode != 2) || sender_mac != mac_at(frame, 6) ||
        read32(frame, 38) != port.ip || (opcode == 2 && mac_at(frame, 32) != port.mac)) {
        return;
    }
    if (sender == port.ip || is_directed_broadcast(sender, port)) {
        return;
    }
    if (opcode == 1 && sender == 0) {
        // An ARP address probe still needs a reply, but address zero cannot be cached.
        output.push_back({ingress, arp_frame(port, sender_mac, 2, sender_mac, sender)});
        return;
    }
    const bool connected = ((sender ^ port.ip) & mask(port.prefix)) == 0;
    const auto* sender_route = route_to(sender);
    const bool on_link_route = sender_route && sender_route->port == ingress && !sender_route->next_hop;
    if (is_special_ip(sender) || (!connected && !on_link_route)) {
        return;
    }

    const Key key{ingress, sender};
    auto pending = pending_.find(key);
    constexpr std::size_t max_neighbors = 1024;
    if (neighbors_.size() < max_neighbors || neighbors_.contains(key)) {
        neighbors_[key] = {sender_mac, now + 60s};
    }
    if (opcode == 1) {
        output.push_back({ingress, arp_frame(port, sender_mac, 2, sender_mac, sender)});
    }
    if (debug_) {
        trace::log("router_arp_resolved", " port=", ingress, " peer=", trace::Address{sender},
                   " flushed=", pending == pending_.end() ? 0 : pending->second.packets.size());
    }
    if (pending != pending_.end()) {
        for (const auto& packet : pending->second.packets) {
            output.push_back({ingress, ethernet_frame(sender_mac, port.mac, ipv4_type, packet)});
            if (debug_) {
                trace::log("router_forward", " out=", ingress, " next_hop=", trace::Address{sender},
                           " via=arp_flush", trace::IPv4{packet});
            }
        }
        pending_.erase(pending);
    }
}

void Router::receive_ipv4(std::size_t ingress, Frame packet, Clock::time_point now,
                          std::vector<Transmission>& output) {
    const auto drop = [&](std::string_view reason) {
        if (debug_) {
            trace::log("router_drop", " in=", ingress, " reason=", reason, trace::IPv4{packet});
        }
    };
    if (packet.size() < ipv4_min_size || (packet[0] >> 4) != 4) {
        drop("bad_ipv4");
        return;
    }
    const auto header_size = static_cast<std::size_t>(packet[0] & 0x0f) * 4;
    const auto total_size = read16(packet, 2);
    if (header_size < ipv4_min_size || total_size < header_size || total_size > packet.size() ||
        checksum(std::span(packet).first(header_size)) != 0) {
        drop("bad_length_or_checksum");
        return;
    }
    packet.resize(total_size);
    const auto destination = read32(packet, 16);
    const auto source = read32(packet, 12);
    if (is_special_ip(source) || is_special_ip(destination) ||
        std::ranges::any_of(ports_, [source, destination](const auto& port) {
            return is_directed_broadcast(destination, port) || is_directed_broadcast(source, port) ||
                   source == port.ip;
        })) {
        drop("invalid_unicast_address");
        return;
    }

    const auto local = std::ranges::find(ports_, destination, &RouterPort::ip);
    if (local != ports_.end()) {
        auto incoming = std::span(packet).subspan(header_size);
        if (packet[9] == icmp_protocol && (read16(packet, 6) & 0x3fff) == 0 &&
            incoming.size() >= 8 && incoming.size() <= 65535 - ipv4_min_size &&
            incoming[0] == 8 && incoming[1] == 0 && checksum(incoming) == 0) {
            if (const auto* route = route_to(source)) {
                Frame message(incoming.begin(), incoming.end());
                message[0] = 0;
                auto reply = icmp_packet(destination, source, std::move(message));
                if (reply.size() <= ports_[route->port].mtu) {
                    resolve_and_send(*route, std::move(reply), now, output);
                }
            }
        }
        return;
    }
    if (packet[8] <= 1) {
        drop("ttl_expired");
        send_icmp_error(ingress, packet, 11, 0, 0, now, output);
        return;
    }

    const auto* route = route_to(destination);
    if (!route) {
        drop("no_route");
        send_icmp_error(ingress, packet, 3, 0, 0, now, output);
        return;
    }
    const auto mtu = ports_[route->port].mtu;
    if (packet.size() > mtu) {
        drop("egress_mtu");
        if ((read16(packet, 6) & dont_fragment) != 0) {
            send_icmp_error(ingress, packet, 3, 4, static_cast<std::uint16_t>(mtu), now, output);
        }
        return;
    }

    if (debug_) {
        trace::log("router_route", " in=", ingress, " out=", route->port,
                   " prefix=", trace::Address{route->network}, '/', route->prefix,
                   " ttl_out=", unsigned{packet[8]} - 1, trace::IPv4{packet});
    }
    --packet[8];
    write16(packet, 10, 0);
    write16(packet, 10, checksum(std::span(packet).first(header_size)));
    resolve_and_send(*route, std::move(packet), now, output);
}

void Router::send_icmp_error(std::size_t ingress, const Frame& original, std::uint8_t type,
                             std::uint8_t code, std::uint16_t mtu, Clock::time_point now,
                             std::vector<Transmission>& output) {
    if ((read16(original, 6) & fragment_offset_mask) != 0) {
        return;
    }
    const auto header_size = static_cast<std::size_t>(original[0] & 0x0f) * 4;
    if (original[9] == icmp_protocol &&
        (header_size == original.size() || is_icmp_error(original[header_size]))) {
        return;
    }
    const auto source = read32(original, 12);
    const auto* route = route_to(source);
    if (!route) {
        return;
    }
    const auto quote_size = std::min(original.size(), header_size + 8);
    Frame message(8, 0);
    message[0] = type;
    message[1] = code;
    write16(message, 6, mtu);
    message.insert(message.end(), original.data(), original.data() + quote_size);
    auto error = icmp_packet(ports_[ingress].ip, source, std::move(message));
    if (error.size() <= ports_[route->port].mtu) {
        resolve_and_send(*route, std::move(error), now, output);
    }
}

void Router::resolve_and_send(const Route& route, Frame packet, Clock::time_point now,
                              std::vector<Transmission>& output) {
    const Key key{route.port, route.next_hop.value_or(read32(packet, 16))};
    if (const auto found = neighbors_.find(key); found != neighbors_.end() && found->second.expires > now) {
        output.push_back({route.port, ethernet_frame(found->second.mac, ports_[route.port].mac,
                                                    ipv4_type, packet)});
        if (debug_) {
            trace::log("router_forward", " out=", route.port, " next_hop=", trace::Address{key.second},
                       " via=arp_cache", trace::IPv4{packet});
        }
        return;
    }
    constexpr std::size_t max_pending_neighbors = 64;
    constexpr std::size_t max_packets_per_neighbor = 8;
    if (pending_.size() >= max_pending_neighbors && !pending_.contains(key)) {
        if (debug_) {
            trace::log("router_drop", " out=", route.port, " reason=arp_neighbor_queue_full",
                       trace::IPv4{packet});
        }
        return;
    }
    auto [pending, inserted] = pending_.try_emplace(key, Pending{now, 1, {}});
    if (pending->second.packets.size() < max_packets_per_neighbor) {
        if (debug_) {
            trace::log("router_arp_pending", " out=", route.port, " next_hop=", trace::Address{key.second},
                       " request=", inserted, trace::IPv4{packet});
        }
        pending->second.packets.push_back(std::move(packet));
    } else if (debug_) {
        trace::log("router_drop", " out=", route.port, " reason=arp_packet_queue_full",
                   trace::IPv4{packet});
    }
    if (inserted) {
        output.push_back({route.port, arp_request(key)});
    }
}

Frame Router::arp_request(const Key& key) const {
    return arp_frame(ports_[key.first], broadcast, 1, Mac{}, key.second);
}

std::vector<Transmission> Router::tick(Clock::time_point now) {
    std::erase_if(neighbors_, [now](const auto& item) { return item.second.expires <= now; });
    std::vector<Transmission> output;
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& pending = it->second;
        if (now - pending.last_attempt < 1s) {
            ++it;
            continue;
        }
        if (pending.attempts >= 3) {
            if (debug_) {
                trace::log("router_arp_timeout", " out=", it->first.first,
                           " next_hop=", trace::Address{it->first.second},
                           " dropped=", pending.packets.size());
            }
            it = pending_.erase(it);
            continue;
        }
        pending.last_attempt = now;
        ++pending.attempts;
        output.push_back({it->first.first, arp_request(it->first)});
        ++it;
    }
    return output;
}

}  // namespace lab::net
