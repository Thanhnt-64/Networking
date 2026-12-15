#include "session.hpp"

#include "lab/linux_io.hpp"

#include <fstream>
#include <net/if.h>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace lab::tunnel {
namespace {

std::uint32_t read_address(std::span<const std::uint8_t> packet, std::size_t offset) {
    return (std::uint32_t{packet[offset]} << 24) |
           (std::uint32_t{packet[offset + 1]} << 16) |
           (std::uint32_t{packet[offset + 2]} << 8) |
           std::uint32_t{packet[offset + 3]};
}

std::uint32_t parse_ip(const std::string& text) {
    in_addr ip{};
    if (inet_pton(AF_INET, text.c_str(), &ip) != 1) {
        throw std::invalid_argument("invalid UE IPv4 address");
    }
    const auto address = ntohl(ip.s_addr);
    const auto first_octet = address >> 24;
    if (first_octet == 0 || first_octet == 127 || first_octet >= 224) {
        throw std::invalid_argument("UE address must be a routable unicast IPv4 address");
    }
    return address;
}

Role parse_role(const std::string& text) {
    if (text == "gnb") {
        return Role::gnb;
    }
    if (text == "upf") {
        return Role::upf;
    }
    throw std::invalid_argument("expected role gnb or upf");
}

}  // namespace

bool Session::accepts_inner(std::span<const std::uint8_t> packet, bool from_tun) const {
    if (!ue) {
        return true;
    }
    const bool source_is_ue = (role == Role::gnb) == from_tun;
    return packet.size() >= 20 && read_address(packet, source_is_ue ? 12 : 16) == *ue;
}

SessionTable::SessionTable(std::vector<Session> sessions) : entries_(std::move(sessions)) {
    if (entries_.empty() || entries_.size() > 64) {
        throw std::invalid_argument("expected 1 to 64 tunnel sessions");
    }
    std::set<std::string_view> devices;
    std::set<std::tuple<std::uint32_t, std::uint16_t, std::uint32_t>> outbound;
    for (std::size_t index = 0; index < entries_.size(); ++index) {
        const auto& session = entries_[index];
        if (session.device.empty() || session.device.size() >= IFNAMSIZ ||
            !devices.insert(session.device).second) {
            throw std::invalid_argument("invalid or duplicate TUN interface");
        }
        if (session.rx_teid == 0 || !receive_index_.emplace(session.rx_teid, index).second) {
            throw std::invalid_argument("zero or duplicate receive TEID");
        }
        if (session.tx_teid == 0 ||
            !outbound.emplace(session.peer.address, session.peer.port, session.tx_teid).second) {
            throw std::invalid_argument("zero or duplicate transmit TEID for peer");
        }
    }
}

Received SessionTable::receive(Endpoint peer, std::span<const std::uint8_t> datagram) const {
    const auto decoded = gtpu::parse(datagram);
    if (decoded.error != gtpu::DecodeError::none) {
        return {decoded.error, Received::no_session, {}, decoded.teid};
    }
    const auto found = receive_index_.find(decoded.teid);
    if (found == receive_index_.end()) {
        return {gtpu::DecodeError::unknown_teid, Received::no_session, {}, decoded.teid};
    }
    const auto index = found->second;
    const auto& session = entries_[index];
    if (peer != session.peer) {
        return {gtpu::DecodeError::unexpected_peer, index, {}, decoded.teid};
    }
    if (!session.accepts_inner(decoded.packet, false)) {
        return {gtpu::DecodeError::unexpected_ue, index, {}, decoded.teid};
    }
    return {gtpu::DecodeError::none, index, decoded.packet, decoded.teid};
}

Endpoint parse_endpoint(std::string_view text) {
    const auto parsed = endpoint(text);
    return {ntohl(parsed.sin_addr.s_addr), ntohs(parsed.sin_port)};
}

std::uint32_t parse_teid(std::string_view text) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    if (text.starts_with("0x") || text.starts_with("0X")) {
        return positive_number(text.substr(2), maximum, "TEID", 16);
    }
    return positive_number(text, maximum, "TEID");
}

Config parse_config(std::istream& input) {
    std::optional<Endpoint> local;
    std::vector<Session> sessions;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        line.erase(std::min(line.size(), line.find('#')));
        std::istringstream fields(line);
        std::string directive;
        if (!(fields >> directive)) {
            continue;
        }
        try {
            std::string extra;
            if (directive == "listen") {
                std::string value;
                if (local || !(fields >> value) || fields >> extra) {
                    throw std::invalid_argument("expected one listen IP:PORT");
                }
                local = parse_endpoint(value);
            } else if (directive == "session") {
                std::string device, peer, tx, rx, ue, role;
                if (!(fields >> device >> peer >> tx >> rx >> ue >> role) || fields >> extra) {
                    throw std::invalid_argument("expected session TUN PEER TX_TEID RX_TEID UE_IP ROLE");
                }
                if (sessions.size() == 64) {
                    throw std::invalid_argument("at most 64 sessions are supported");
                }
                sessions.push_back({std::move(device), parse_endpoint(peer), parse_teid(tx),
                                    parse_teid(rx), parse_ip(ue), parse_role(role)});
            } else {
                throw std::invalid_argument("unknown directive " + directive);
            }
        } catch (const std::invalid_argument& error) {
            throw std::invalid_argument("line " + std::to_string(line_number) + ": " + error.what());
        }
    }
    if (input.bad() || !input.eof()) {
        throw std::runtime_error("error reading tunnel configuration");
    }
    if (!local) {
        throw std::invalid_argument("missing listen directive");
    }
    return {*local, SessionTable{std::move(sessions)}};
}

Config load_config(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot open tunnel configuration: " + path);
    }
    return parse_config(input);
}

bool same_interfaces(const Config& active, const Config& candidate) {
    return active.listen == candidate.listen &&
           std::ranges::equal(active.sessions.entries(), candidate.sessions.entries(),
                              {}, &Session::device, &Session::device);
}

}  // namespace lab::tunnel
