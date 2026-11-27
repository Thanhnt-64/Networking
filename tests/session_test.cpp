#include "tunnel/session.hpp"

#include <array>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace lab::tunnel;
using lab::gtpu::DecodeError;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

Config config(std::string_view rows) {
    std::istringstream source{std::string{"listen 198.51.100.2:2152\n"} +
                              std::string{rows}};
    return parse_config(source);
}

constexpr std::string_view rows =
    "session tun-upf 192.0.2.2:2152 1002 0x3e9 10.23.0.2 upf\n"
    "session tun-upf2 192.0.2.2:2152 2002 2001 10.23.0.3 upf # rover two\n";

std::array<std::uint8_t, 20> inner(std::uint8_t ue, bool uplink) {
    std::array<std::uint8_t, 20> packet{};
    packet[0] = 0x45;
    packet[3] = static_cast<std::uint8_t>(packet.size());
    const std::array<std::uint8_t, 4> rover{10, 23, 0, ue};
    const std::array<std::uint8_t, 4> server{10, 24, 0, 2};
    std::ranges::copy(rover, packet.begin() + (uplink ? 12 : 16));
    std::ranges::copy(server, packet.begin() + (uplink ? 16 : 12));
    return packet;
}

void reject_config(std::string_view extra) {
    try {
        const auto rejected = config(std::string{rows} + std::string{extra});
        (void) rejected;
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("configuration unexpectedly accepted");
}

void test_demux() {
    const auto system = config(rows);
    const auto peer = parse_endpoint("192.0.2.2:2152");
    const auto wrong_peer = parse_endpoint("192.0.2.2:2153");
    const auto one = inner(2, true);
    const auto two = inner(3, true);

    const auto uplink1 = lab::gtpu::encode(1001, one);
    const auto uplink2 = lab::gtpu::encode(2001, two);
    const auto accepted1 = system.sessions.receive(peer, uplink1);
    const auto accepted2 = system.sessions.receive(peer, uplink2);
    require(accepted1.error == DecodeError::none && accepted1.index == 0 &&
            std::ranges::equal(accepted1.packet, one), "session one demux");
    require(accepted2.error == DecodeError::none && accepted2.index == 1 &&
            std::ranges::equal(accepted2.packet, two), "session two demux");
    require(system.sessions.receive(wrong_peer, uplink1).error == DecodeError::unexpected_peer,
            "validate source port");
    require(system.sessions.receive(peer, lab::gtpu::encode(1001, two)).error ==
            DecodeError::unexpected_ue, "reject another UE on this tunnel");
    require(system.sessions.receive(peer, lab::gtpu::encode(999, one)).error ==
            DecodeError::unknown_teid, "reject unknown TEID");
    require(system.sessions.receive(peer, std::span{uplink1}.first(9)).error ==
            DecodeError::malformed, "reject truncated G-PDU");
    require(system.sessions.entries()[0].accepts_inner(inner(2, false), true) &&
            !system.sessions.entries()[0].accepts_inner(inner(3, false), true),
            "UPF checks downlink destination");

    const auto gnb = config("session tun-access 192.0.2.2:2152 1001 1002 10.23.0.2 gnb\n");
    require(gnb.sessions.entries()[0].accepts_inner(one, true) &&
            !gnb.sessions.entries()[0].accepts_inner(two, true),
            "gNB checks uplink source");
    const auto downlink = lab::gtpu::encode(1002, inner(2, false));
    require(gnb.sessions.receive(peer, downlink).error == DecodeError::none,
            "gNB checks downlink destination");

    std::array<std::uint8_t, 28> buffer{};
    require(lab::gtpu::encode_into(1001, one, buffer) == uplink1.size() &&
            std::ranges::equal(buffer, uplink1), "allocation-free encoder matches codec");
    require(lab::gtpu::encode_into(1001, one, std::span{buffer}.first(27)) == 0,
            "short buffer rejected");
}

void test_config() {
    reject_config("session tun-upf 192.0.2.2:2153 3002 3001 10.23.0.4 upf\n");
    reject_config("session tun-other 192.0.2.2:2153 3002 1001 10.23.0.4 upf\n");
    reject_config("session tun-other 192.0.2.2:2152 1002 3001 10.23.0.4 upf\n");
    reject_config("session tun-other 192.0.2.2:2152 3002 3001 224.0.0.1 upf\n");
    reject_config("listen 192.0.2.2:2152\n");

    const auto active = config(rows);
    const auto candidate = config(
        "session tun-upf 192.0.2.2:2152 1002 999 10.23.0.2 upf\n"
        "session tun-upf2 192.0.2.2:2152 2002 2001 10.23.0.3 upf\n");
    const auto new_ports = config(
        "session tun-upf 192.0.2.2:2152 1002 1001 10.23.0.2 upf\n");
    require(same_interfaces(active, candidate), "TEID can change without reopening TUN");
    require(!same_interfaces(active, new_ports), "TUN list changes require restart");
}

}  // namespace

int main() try {
    test_demux();
    test_config();
    std::cout << "session tests passed\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
