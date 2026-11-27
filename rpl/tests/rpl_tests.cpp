#include "rpl/simulator.hpp"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace rpl;

namespace {

void require(bool passed, std::string_view description) {
    if (!passed) {
        throw std::runtime_error(std::string(description));
    }
}

Bytes octets(std::string_view input) {
    std::istringstream stream{std::string(input)};
    Bytes result;
    for (unsigned value; stream >> std::hex >> value;) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

void stamp(Bytes& packet, const Address& from, const Address& to) {
    packet[2] = packet[3] = 0;
    const auto value = checksum(packet, from, to);
    packet[2] = value >> 8;
    packet[3] = value & 0xff;
}

void bad_packet(const Bytes& bytes, const Address& from, const Address& to) {
    try {
        (void)decode(bytes, from, to);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("invalid packet was accepted");
}

void wire() {
    const auto n1 = Address::parse("fe80::1");
    const auto n2 = Address::parse("fe80::2");
    const auto n4 = Address::parse("fe80::4");
    const auto root = Address::parse("fd00:1::1");
    const auto sensor = Address::parse("fd00:1::4");
    // Vectors were constructed from the RFC field offsets and stamped by an
    // independent one's-complement sum over the IPv6 pseudo-header.
    const auto dis = octets("9b 00 67 1d 00 00");
    const auto dio = octets("9b 01 c3 f4 00 f0 01 00 90 f0 00 00 fd 00 00 01 "
                            "00 00 00 00 00 00 00 00 00 00 00 01 04 0e 00 04 "
                            "08 02 06 00 01 00 00 00 00 0c 00 01");
    const auto dao = octets("9b 02 6b ff 00 80 00 f1 05 12 00 80 fd 00 00 01 "
                            "00 00 00 00 00 00 00 00 00 00 00 04 06 04 00 80 f1 0c");
    const auto ack = octets("9b 03 76 b1 00 00 f1 00");
    const auto config = lab_profile(Mode::storing).config;
    const Dio expected_dio{0, 240, 256, true, 2, 0, 240, root, config};
    const Dao expected_dao{0, true, 241, std::nullopt,
                           {{{{sensor, 128}}, {{false, 0x80, 241, 12, {}}}}}};
    const DaoAck expected_ack{0, 241, 0, std::nullopt};
    require(encode(Dis{}, n4, all_rpl_nodes) == dis, "DIS golden octets");
    require(encode(expected_dio, n1, all_rpl_nodes) == dio, "DIO golden octets");
    require(encode(expected_dao, n4, n2) == dao, "DAO golden octets");
    require(encode(expected_ack, n2, n4) == ack, "DAO-ACK golden octets");
    require(std::get<Dio>(decode(dio, n1, all_rpl_nodes)) == expected_dio, "decode DIO");
    require(std::get<Dao>(decode(dao, n4, n2)) == expected_dao, "decode DAO");
    require(std::get<DaoAck>(decode(ack, n2, n4)) == expected_ack, "decode ACK");

    const Dis filter{Solicited{0, 240, root}};
    require(std::get<Dis>(decode(encode(filter, n2, n1), n2, n1)) == filter, "DIS predicates");
    Dao local{128, true, 240, root,
              {{{{Address::parse("fd00:1::"), 65}, {sensor, 128}},
                {{false, 0x80, 240, 0, {root}}}}}};
    require(std::get<Dao>(decode(encode(local, n4, n1), n4, n1)) == local,
            "D flag, non-octet prefix and 16-byte transit address");

    auto unknown = dio;
    unknown[11] = 255;  // A reserved field is ignored by the receiver.
    unknown.insert(unknown.begin() + 28, {0, 0xfd, 1, 42, 1, 0});
    stamp(unknown, n1, all_rpl_nodes);
    require(std::get<Dio>(decode(unknown, n1, all_rpl_nodes)) == expected_dio,
            "skip Pad1, PadN and unknown TLV ahead of known option");

    auto malformed = dao;
    bad_packet(dao, n4, n1);  // The destination is part of the checksum.
    malformed.pop_back();
    stamp(malformed, n4, n2);
    bad_packet(malformed, n4, n2);
    malformed = dao;
    malformed.erase(malformed.begin() + 8, malformed.begin() + 28);
    stamp(malformed, n4, n2);
    bad_packet(malformed, n4, n2);  // Transit without Target.
    malformed = dao;
    malformed[4] = 128;
    stamp(malformed, n4, n2);
    bad_packet(malformed, n4, n2);  // Local instance with no DODAGID.
}

void timers() {
    require(advance(255) == 0 && advance(127) == 0, "both lollipop wraps");
    require(compare_sequence(5, 250) == Order::newer, "linear to circular crossing");
    require(compare_sequence(5, 240) == Order::older, "restart in linear region");
    require(compare_sequence(0, 127) == Order::newer, "circular serial wrap");
    require(compare_sequence(44, 12) == Order::unordered &&
            compare_sequence(130, 160) == Order::unordered, "desynchronization window");
    require(compare_sequence(12, 12) == Order::equal, "same sequence");
    std::mt19937 gen(1);
    Trickle t;
    t.configure(8, 2, 2);
    const auto send = t.begin_interval(gen);
    require(send >= 128 && send < 256 && t.should_transmit(), "Trickle randomized window");
    t.consistent();
    t.consistent();
    require(!t.should_transmit(), "k suppresses transmission when c >= k");
    require(!t.reset(), "inconsistency at Imin does not restart interval");
    t.next_interval();
    t.next_interval();
    t.next_interval();
    require(t.interval() == 1024, "Imax caps exponential backoff");
    require(t.reset() && t.interval() == 256, "inconsistency returns to Imin");
    const auto next_send = t.begin_interval(gen);
    require(next_send >= 128 && t.should_transmit(), "new interval resets c");
    t.configure(8, 2, 0);
    t.consistent();
    require(t.should_transmit(), "RPL k=0 disables suppression");

    const auto first = check_rank(256, 512, 256, false, false);
    require(first.rank_error && !first.drop, "first upward inconsistency sets R");
    require(check_rank(768, 512, 256, true, first.rank_error).drop, "second inconsistency drops");
    require(!check_rank(infinite_rank, 512, 256, false, false).rank_error,
            "infinite sender rank when crossing known version boundary");
    require(!check_rank(510, 256, 256, true, false).rank_error, "compare DAGRank, not raw Rank");
}

void stable_dag(const Simulator& sim) {
    for (const auto& node : sim.nodes()) {
        require(node.version() == sim.node(1).version(), "same DODAG version");
        if (node.identity().root) {
            require(!node.parent() && node.rank() == node.min_hop(), "root rank and parent");
            continue;
        }
        require(node.parent().has_value(), "router has preferred parent");
        for (const auto upstream : node.parents()) {
            require(sim.node(upstream).rank() / node.min_hop() < node.rank() / node.min_hop(),
                    "each parent has a lesser DAGRank");
        }
    }
}

bool has_notice(const Simulator& sim, std::string_view kind) {
    return std::ranges::any_of(sim.events(), [kind](const auto& event) { return event.kind == kind; });
}

void expect_probe(Simulator& sim, NodeId from, NodeId to, std::vector<NodeId> path) {
    sim.probe(from, to);
    require(sim.last_probe()->delivered && sim.last_probe()->path == path, "expected probe path");
}

void discovery() {
    Simulator sim(scenario("diamond"), lab_profile(Mode::upward_only), 6550);
    const auto before = sim.now();
    sim.step_event();
    require(sim.now() > before, "event advances virtual clock");
    sim.run(3500);
    stable_dag(sim);
    require(sim.stats().sent[0] > 0 && sim.stats().suppressed > 0, "DIS and Trickle are exercised");
    require(sim.stats().sent[2] == 0 && sim.stats().sent[3] == 0, "MOP 0 emits no DAO");
    expect_probe(sim, 4, 1, {4, 2, 1});
    sim.probe(1, 4);
    require(!sim.last_probe()->delivered, "MOP 0 has no downward route");

    const auto dio_before = sim.stats().sent[1];
    const auto interval_before = sim.node(1).dio_interval();
    sim.discover(2, 1);
    sim.run(35);
    require(sim.stats().sent[1] > dio_before && sim.node(1).dio_interval() == interval_before,
            "unicast DIS obtains DIO without resetting Trickle");
}

void storing() {
    Simulator sim(scenario("diamond"), lab_profile(Mode::storing), 6550);
    sim.run(3000);
    stable_dag(sim);
    expect_probe(sim, 1, 4, {1, 2, 4});
    expect_probe(sim, 4, 5, {4, 2, 5});
    require(sim.node(1).down(sim.node(4).identity().global) == 2, "root learned relayed DAO");
    const auto seq = sim.node(1).routes().at(sim.node(4).identity().global).sequence;
    sim.refresh();
    sim.run(5000);
    const auto refreshed = sim.node(1).routes().at(sim.node(4).identity().global).sequence;
    require(compare_sequence(refreshed, seq) == Order::newer, "root DTSN refreshed descendant");
    sim.set_link(2, true, 0, 5);
    sim.run(3000);
    require(has_notice(sim, "NO-PATH"), "former parent is still reachable for No-Path");
    expect_probe(sim, 1, 4, {1, 3, 4});
}

void repair() {
    Simulator sim(scenario("line"), lab_profile(Mode::storing), 6550);
    sim.run(4500);
    expect_probe(sim, 1, 4, {1, 2, 3, 4});
    sim.set_link(1, false, 0, 1);
    sim.run(3000);
    require(sim.node(3).rank() == infinite_rank && sim.node(4).rank() == infinite_rank,
            "poison detaches downstream routers");
    require(!sim.node(1).down(sim.node(4).identity().global), "obsolete route withdrawn");
    sim.probe(1, 4);
    require(!sim.last_probe()->delivered, "partition interrupts traffic");
    sim.set_link(1, true, 0, 1);
    sim.run(4000);
    expect_probe(sim, 1, 4, {1, 2, 3, 4});
    sim.repair();
    require(sim.node(1).version() == 241 && sim.node(4).version() == 240,
            "version increments only at root and spreads through DIO");
    sim.run(4500);
    stable_dag(sim);
    expect_probe(sim, 4, 1, {4, 3, 2, 1});
    expect_probe(sim, 1, 4, {1, 2, 3, 4});
}

struct FixtureIo final : NodeIo {
    [[nodiscard]] Millis now() const override { return clock; }
    std::mt19937& random() override { return generator; }
    [[nodiscard]] std::optional<unsigned> step(NodeId, NodeId) const override { return 1; }
    void schedule(NodeId, Timer, Millis, std::uint64_t) override {}
    void transmit(NodeId, std::optional<NodeId>, const Control& packet) override { sent.push_back(packet); }
    void note(NodeId, std::string_view, std::string) override {}
    Millis clock = 0;
    std::mt19937 generator{1};
    std::vector<Control> sent;
};

void lifetime() {
    FixtureIo io;
    Node root({1, Address::parse("fe80::1"), Address::parse("fd00:1::1"), true},
              lab_profile(Mode::storing), io);
    root.start();
    const auto host = Address::parse("fd00:1::4");
    const auto da = [&](NodeId neighbor, std::uint8_t msg, std::uint8_t path, std::uint8_t time) {
        root.on_control(neighbor, false, Dao{0, true, msg, std::nullopt,
                          {{{{host, 128}}, {{false, 0x80, path, time, {}}}}}});
    };

    da(2, 241, 241, 2);
    require(root.down(host) == 2 && root.routes().at(host).expires == 2000, "install route lifetime");
    io.clock = 500;
    da(2, 241, 241, 2);
    require(root.routes().at(host).expires == 2000 && io.sent.size() == 2,
            "duplicate DAO re-ACKed without a new lifetime");
    da(2, 242, 241, 4);
    require(root.routes().at(host).expires == 2000, "same Path Sequence does not refresh route");
    da(3, 240, 242, 0);
    require(root.down(host) == 2, "No-Path from another neighbor does not erase live route");
    da(2, 240, 244, 0);
    require(root.down(host) == 2, "stale DAOSequence rejected even if Path Sequence is new");
    da(2, 243, 240, 0);
    require(root.down(host) == 2, "stale Path Sequence ignored on newer DAO");
    da(2, 244, 242, 0);
    require(!root.down(host), "No-Path from next hop clears route");
    da(3, 241, 243, 255);
    require(root.down(host) == 3 && !root.routes().at(host).expires, "255 is infinite lifetime");

    auto profile = lab_profile(Mode::storing);
    profile.config.default_lifetime = 2;
    profile.periodic_refresh = false;
    Simulator sim(scenario("line"), profile, 6550);
    sim.run(1700);
    expect_probe(sim, 1, 4, {1, 2, 3, 4});
    sim.run(4000);
    require(!sim.node(1).down(sim.node(4).identity().global) && has_notice(sim, "WITHDRAW"),
            "lifetime timer removes unrefreshed route");
}

void lossy() {
    Simulator one(scenario("mesh"), lab_profile(Mode::storing), 6550);
    Simulator two(scenario("mesh"), lab_profile(Mode::storing), 6550);
    one.run(15000);
    two.run(15000);
    stable_dag(one);
    require(one.stats().drops > 0 && has_notice(one, "RETRY"), "loss and DAO retransmission");
    require(one.stats().sent == two.stats().sent && one.stats().drops == two.stats().drops &&
            one.events().size() == two.events().size(), "deterministic seeded scenario");
    for (std::size_t i = 0; i < one.events().size(); ++i) {
        const auto& lhs = one.events()[i];
        const auto& rhs = two.events()[i];
        require(lhs.time == rhs.time && lhs.kind == rhs.kind && lhs.node == rhs.node &&
                lhs.peer == rhs.peer && lhs.bytes == rhs.bytes, "reproducible event trace");
    }
}

}  // namespace

int main(int argc, char** argv) try {
    const std::pair<std::string_view, void (*)()> cases[]{
        {"wire", wire}, {"timers", timers}, {"discovery", discovery},
        {"storing", storing}, {"repair", repair}, {"lifetime", lifetime}, {"lossy", lossy},
    };
    bool matched = false;
    for (const auto& [test, run] : cases) {
        if (argc == 1 || test == argv[1]) {
            run();
            std::cout << "PASS " << test << '\n';
            matched = true;
        }
    }
    require(matched, "unknown test case");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
