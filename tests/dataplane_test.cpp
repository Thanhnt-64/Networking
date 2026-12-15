#include "net/dataplane.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace lab::net;
using namespace std::chrono_literals;

constexpr Mac kFirst{0x02, 0, 0, 0, 0, 1};
constexpr Mac kSecond{0x02, 0, 0, 0, 0, 2};
constexpr Mac kThird{0x02, 0, 0, 0, 0, 3};
constexpr Mac kBroadcast{0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
constexpr Mac kRouterLeft{0x02, 0, 0, 0, 0, 9};
constexpr Mac kRouterRight{0x02, 0, 0, 0, 0, 10};
constexpr std::uint32_t kLeft = 0xc0000201;
constexpr std::uint32_t kSource = 0xc0000202;
constexpr std::uint32_t kRight = 0xc6336401;
constexpr std::uint32_t kNextHop = 0xc6336402;
constexpr std::uint32_t kDestination = 0xcb007109;
constexpr auto kNow = Clock::time_point{} + 1s;

void check(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

std::uint16_t word(const Frame& frame, std::size_t offset) {
    return static_cast<std::uint16_t>(frame.at(offset) * 256 + frame.at(offset + 1));
}

std::uint32_t address(const Frame& frame, std::size_t offset) {
    return (static_cast<std::uint32_t>(word(frame, offset)) << 16) |
           word(frame, offset + 2);
}

void store_word(Frame& frame, std::size_t offset, std::uint16_t value) {
    frame.at(offset) = static_cast<std::uint8_t>(value >> 8);
    frame.at(offset + 1) = static_cast<std::uint8_t>(value);
}

void store_address(Frame& frame, std::size_t offset, std::uint32_t value) {
    store_word(frame, offset, static_cast<std::uint16_t>(value >> 16));
    store_word(frame, offset + 2, static_cast<std::uint16_t>(value));
}

Frame ethernet(Mac source, Mac destination, std::uint16_t type, std::size_t size = 60) {
    Frame frame(size);
    std::copy(destination.begin(), destination.end(), frame.begin());
    std::copy(source.begin(), source.end(), frame.begin() + 6);
    store_word(frame, 12, type);
    return frame;
}

Frame tagged(Frame frame, std::uint16_t vlan) {
    frame.insert(frame.begin() + 12, {0x81, 0x00, 0, 0});
    store_word(frame, 14, vlan);
    return frame;
}

Frame ip_packet(std::uint8_t ttl = 64) {
    auto frame = ethernet(kFirst, kRouterLeft, 0x0800);
    frame[14] = 0x45;
    store_word(frame, 16, 28);
    frame[22] = ttl;
    frame[23] = 17;
    store_address(frame, 26, kSource);
    store_address(frame, 30, kDestination);
    store_word(frame, 34, 12345);
    store_word(frame, 36, 2152);
    store_word(frame, 38, 8);
    // Precomputed independently over the fixed wire header.
    store_word(frame, 24, ttl == 1 ? 0xbbc5 : 0x7cc5);
    return frame;
}

Frame arp_reply(Mac sender = kSecond, Mac receiver = kRouterRight,
                std::uint32_t sender_ip = kNextHop, std::uint32_t receiver_ip = kRight) {
    auto frame = ethernet(sender, receiver, 0x0806);
    store_word(frame, 14, 1);
    store_word(frame, 16, 0x0800);
    frame[18] = 6;
    frame[19] = 4;
    store_word(frame, 20, 2);
    std::copy(sender.begin(), sender.end(), frame.begin() + 22);
    store_address(frame, 28, sender_ip);
    std::copy(receiver.begin(), receiver.end(), frame.begin() + 32);
    store_address(frame, 38, receiver_ip);
    return frame;
}

void switch_vlan_and_learning() {
    Switch sw({{false, {100}}, {true, {100, 200}}, {false, {200}}, {false, {100}}});
    const auto broadcast = ethernet(kFirst, kBroadcast, 0x0806);
    const auto flood = sw.ingest(0, broadcast, kNow);
    check(flood.size() == 2, "VLAN 100 broadcast must reach only its other two members");
    const auto trunk = std::find_if(flood.begin(), flood.end(), [](const auto& egress) {
        return egress.port == 1;
    });
    check(trunk != flood.end() && trunk->frame == tagged(broadcast, 100),
          "access-to-trunk must insert one correct 802.1Q tag");
    const auto access = std::find_if(flood.begin(), flood.end(), [](const auto& egress) {
        return egress.port == 3;
    });
    check(access != flood.end() && access->frame == broadcast,
          "access-to-access must preserve the frame");

    const auto reply = ethernet(kSecond, kFirst, 0x0800);
    const auto learned = sw.ingest(1, tagged(reply, 100), kNow);
    check(learned.size() == 1 && learned.front().port == 0 && learned.front().frame == reply,
          "learned destination must unicast to access and remove the tag");
    const auto isolated = sw.ingest(1, tagged(reply, 200), kNow);
    check(isolated.size() == 1 && isolated.front().port == 2,
          "a VLAN 100 learned entry must never be used for VLAN 200");
    check(sw.ingest(0, tagged(reply, 100), kNow).empty(), "access ingress rejects tagged frames");
    check(sw.ingest(1, tagged(reply, 300), kNow).empty(), "trunk rejects VLANs outside allow list");
    check(sw.ingest(1, reply, kNow).empty(), "trunk rejects untagged frames");

    const auto forward = ethernet(kFirst, kSecond, 0x0800);
    check(sw.ingest(0, forward, kNow).size() == 1, "learned MAC should narrow forwarding");
    check(sw.ingest(0, forward, kNow + 1h).size() == 2, "expired MAC should flood again");
    check(sw.ingest(0, ethernet(kThird, kFirst, 0x0800), kNow + 1h).empty(),
          "the switch must never forward a known unicast back to ingress");
}

Router make_router(bool debug = false) {
    return Router({{kRouterLeft, kLeft, 24}, {kRouterRight, kRight, 24}},
                  {{0, 0, 0, kSource}, {0xcb007100, 24, 1, kNextHop}}, debug);
}

void router_arp_and_forwarding() {
    auto router = make_router();
    const auto original = ip_packet();
    const auto pending = router.ingest(0, original, kNow);
    check(pending.size() == 1 && pending.front().port == 1,
          "longest matching prefix must select the right port");
    const auto& request = pending.front().frame;
    check(word(request, 12) == 0x0806 && word(request, 20) == 1 &&
          address(request, 38) == kNextHop,
          "unresolved next hop must emit an ARP request for configured gateway");

    const auto flushed = router.ingest(1, arp_reply(), kNow + 1ms);
    check(flushed.size() == 1 && flushed.front().port == 1, "ARP reply must release queued datagram");
    const auto& forwarded = flushed.front().frame;
    check(std::equal(kSecond.begin(), kSecond.end(), forwarded.begin()) &&
          std::equal(kRouterRight.begin(), kRouterRight.end(), forwarded.begin() + 6),
          "router must rewrite both Ethernet addresses");
    check(forwarded.at(22) == 63, "router must decrement TTL once");
    check(address(forwarded, 26) == kSource && address(forwarded, 30) == kDestination,
          "router must preserve IPv4 endpoints");
    check(word(forwarded, 24) == 0x7dc5, "forwarded IPv4 header checksum must be valid");
    check(std::equal(original.begin() + 34, original.begin() + 42, forwarded.begin() + 34),
          "router must preserve the entire UDP datagram");

    const auto cached = router.ingest(0, original, kNow + 2ms);
    check(cached.size() == 1 && word(cached.front().frame, 12) == 0x0800,
          "cached next hop should forward immediately");
    auto malformed = original;
    malformed[24] ^= 1;
    check(router.ingest(0, malformed, kNow + 3ms).empty(), "bad IPv4 checksum must drop");
    check(router.ingest(0, Frame{0, 1}, kNow + 3ms).empty(), "short Ethernet frame must drop");
}

void router_ttl_expiry() {
    auto router = make_router();
    const auto learn = router.ingest(0, arp_reply(kFirst, kRouterLeft, kSource, kLeft), kNow);
    check(learn.empty(), "ARP reply without a queue must not emit data");

    const auto original = ip_packet(1);
    const auto result = router.ingest(0, original, kNow + 1ms);
    check(result.size() == 1 && result.front().port == 0, "TTL expiry must reply via ingress network");
    const auto& frame = result.front().frame;
    check(word(frame, 12) == 0x0800 && frame.at(23) == 1, "response must carry ICMP in IPv4");
    check(address(frame, 26) == kLeft && address(frame, 30) == kSource,
          "ICMP must reach the original sender");
    check(frame.at(34) == 11 && frame.at(35) == 0, "ICMP type/code must be Time Exceeded in transit");
    const auto icmp_size = word(frame, 16) - 20;
    check(icmp_size >= 36 &&
          std::equal(original.begin() + 14, original.begin() + 42, frame.begin() + 42),
          "ICMP must quote the offending IPv4 header and the first eight payload bytes");
    check(checksum(std::span<const std::uint8_t>(frame).subspan(34, icmp_size)) == 0,
          "ICMP checksum must be valid");
}

void trace_reports_forwarding_and_isolation() {
    std::ostringstream captured;
    {
        struct RestoreCerr {
            std::streambuf* previous;
            ~RestoreCerr() { std::cerr.rdbuf(previous); }
        };
        const RestoreCerr restore{std::cerr.rdbuf(captured.rdbuf())};
        const auto packet = ip_packet();

        Switch quiet({{false, {100}}, {true, {100}}});
        check(quiet.ingest(0, packet, kNow).size() == 1, "default switch still forwards");
        check(captured.str().empty(), "debug output must be opt-in");

        Switch isolated({{false, {200}}, {true, {100}}}, true);
        check(isolated.ingest(0, packet, kNow).empty(), "VLAN 200 has no member on trunk");
        auto router = make_router(true);
        check(router.ingest(0, packet, kNow).size() == 1, "forwarding starts ARP");
        check(router.ingest(1, arp_reply(), kNow + 1ms).size() == 1, "ARP flushes packet");
    }
    const auto log = captured.str();
    check(log.find("vlan=200 reason=no_egress_for_vlan") != std::string::npos,
          "VLAN isolation must include the rejected ingress VLAN");
    check(log.find("prefix=203.0.113.0/24 ttl_out=63 src=192.0.2.2") != std::string::npos,
          "route trace must include the match and outbound TTL");
    check(log.find("next_hop=198.51.100.2 via=arp_flush") != std::string::npos,
          "forward trace must distinguish the packet released by ARP");
}

}  // namespace

int main() {
    try {
        switch_vlan_and_learning();
        router_arp_and_forwarding();
        router_ttl_expiry();
        trace_reports_forwarding_and_isolation();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "L2/L3 dataplane tests passed\n";
    return EXIT_SUCCESS;
}
