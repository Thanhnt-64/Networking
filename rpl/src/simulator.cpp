#include "rpl/simulator.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <type_traits>

namespace rpl {
namespace {

Identity identity(NodeId id) {
    Address local{{0xfe, 0x80}};
    Address global{{0xfd, 0x00, 0, 1}};
    local.bytes[14] = global.bytes[14] = static_cast<std::uint8_t>(id >> 8);
    local.bytes[15] = global.bytes[15] = static_cast<std::uint8_t>(id);
    return {id, local, global, id == 1};
}

std::string node_label(NodeId id) {
    return "N" + std::to_string(id);
}

std::string describe(const Control& packet) {
    return std::visit([](const auto& body) -> std::string {
        using T = std::decay_t<decltype(body)>;
        if constexpr (std::is_same_v<T, Dio>) {
            return "Rank " + (body.rank == infinite_rank ? std::string("INFINITE") :
                                 std::to_string(body.rank)) +
                   " · Version " + std::to_string(body.version) +
                   " · DTSN " + std::to_string(body.dtsn);
        } else if constexpr (std::is_same_v<T, Dao>) {
            std::size_t count = 0;
            std::size_t withdrawals = 0;
            for (const auto& group : body.groups) {
                count += group.targets.size();
                if (group.transits.front().path_lifetime == 0) {
                    withdrawals += group.targets.size();
                }
            }
            return "DAOSequence " + std::to_string(body.sequence) + " · " +
                   std::to_string(count) + " Targets · " + std::to_string(withdrawals) + " No-Path";
        } else if constexpr (std::is_same_v<T, DaoAck>) {
            return "DAOSequence " + std::to_string(body.sequence) +
                   " · Status " + std::to_string(body.status);
        }
        return "Solicit DODAG information";
    }, packet);
}

}  // namespace

Scenario scenario(std::string_view key) {
    if (key == "diamond") {
        return {"diamond", "Diamond · hai parent",
                {{"Root", 50, 17}, {"Relay A", 28, 43}, {"Relay B", 72, 43},
                 {"Sensor A", 31, 76}, {"Sensor B", 69, 76}},
                {{1, 2, 1, 0, 16}, {1, 3, 1, 0, 20}, {2, 4, 1, 0, 24},
                 {3, 4, 2, 0, 25}, {2, 5, 2, 0, 21}, {3, 5, 3, 0, 25},
                 {4, 5, 2, 0, 18}}};
    }
    if (key == "line") {
        return {"line", "Line · chia cắt mạng",
                {{"Root", 50, 14}, {"Relay A", 35, 37}, {"Relay B", 60, 61},
                 {"Sensor A", 46, 84}},
                {{1, 2, 1, 0, 20}, {2, 3, 1, 0, 20}, {3, 4, 1, 0, 20}}};
    }
    if (key == "mesh") {
        return {"mesh", "Mesh · link mất gói",
                {{"Root", 51, 15}, {"Relay A", 24, 41}, {"Relay B", 53, 43},
                 {"Relay C", 79, 38}, {"Sensor A", 22, 76}, {"Sensor B", 53, 82},
                 {"Sensor C", 82, 74}},
                {{1, 2, 2, 15, 18}, {1, 3, 1, 12, 20}, {1, 4, 2, 16, 24},
                 {2, 3, 2, 15, 22}, {3, 4, 2, 13, 24}, {2, 5, 1, 22, 20},
                 {3, 5, 3, 20, 27}, {3, 6, 2, 25, 28}, {4, 6, 4, 15, 20},
                 {4, 7, 2, 20, 25}, {6, 7, 1, 12, 19}, {5, 6, 3, 20, 21}}};
    }
    throw std::invalid_argument("unknown scenario");
}

Profile lab_profile(Mode mode) {
    Profile profile;
    profile.mode = mode;
    profile.config.interval_min = 8;
    profile.config.interval_doublings = 4;
    profile.config.redundancy = 2;
    profile.config.max_rank_increase = 1536;
    return profile;
}

Simulator::Simulator(Scenario scenario, Profile profile, std::uint32_t seed)
    : topology_(std::move(scenario)), profile_(profile), seed_(seed), random_(seed) {
    if (topology_.layout.empty() || topology_.layout.size() > 32) {
        throw std::invalid_argument("topology needs 1–32 nodes");
    }
    std::set<std::pair<NodeId, NodeId>> seen;
    for (const auto& link : topology_.links) {
        const auto pair = std::minmax(link.a, link.b);
        if (link.a == 0 || link.b == 0 || link.a == link.b ||
            link.a > topology_.layout.size() || link.b > topology_.layout.size() ||
            link.cost < 1 || link.cost > 9 || link.loss > 100 || link.delay == 0 ||
            !seen.emplace(pair.first, pair.second).second) {
            throw std::invalid_argument("invalid or duplicate link");
        }
    }
    nodes_.reserve(topology_.layout.size());
    for (NodeId id = 1; id <= topology_.layout.size(); ++id) {
        nodes_.emplace_back(identity(id), profile_, static_cast<NodeIo&>(*this));
    }
    note(1, "START", "Instance 0 · DODAG " + node(1).identity().global.text() +
         " · Root Rank " + std::to_string(profile_.config.min_hop_rank_increase));
    for (auto& router : nodes_) {
        router.start();
    }
}

bool Simulator::Later::operator()(const Queued& left, const Queued& right) const {
    return left->when > right->when ||
           (left->when == right->when && left->order > right->order);
}

const Node& Simulator::node(NodeId id) const {
    if (id == 0 || id > nodes_.size()) {
        throw std::invalid_argument("node outside the current topology");
    }
    return nodes_[id - 1];
}

Node& Simulator::mutable_node(NodeId id) {
    if (id == 0 || id > nodes_.size()) {
        throw std::invalid_argument("node outside the current topology");
    }
    return nodes_[id - 1];
}

std::optional<std::size_t> Simulator::link_between(NodeId a, NodeId b) const {
    for (std::size_t index = 0; index < topology_.links.size(); ++index) {
        const auto& link = topology_.links[index];
        if ((link.a == a && link.b == b) || (link.b == a && link.a == b)) {
            return index;
        }
    }
    return std::nullopt;
}

std::optional<unsigned> Simulator::step(NodeId source, NodeId neighbor) const {
    const auto index = link_between(source, neighbor);
    if (index && topology_.links[*index].up) {
        return topology_.links[*index].cost;
    }
    return std::nullopt;
}

void Simulator::schedule(NodeId node, Timer timer, Millis delay, std::uint64_t token) {
    scheduled_.push(std::make_shared<Event>(now_ + delay, ++next_event_, Alarm{node, timer, token}));
}

void Simulator::append(LogEntry entry) {
    constexpr std::size_t history = 320;
    entry.id = ++next_log_;
    log_.push_back(std::move(entry));
    if (log_.size() > history) {
        log_.pop_front();
    }
}

void Simulator::note(NodeId id, std::string_view kind, std::string text) {
    if (kind == "SUPPRESS") {
        ++stats_.suppressed;
    }
    append({0, now_, std::string(kind), id, std::nullopt, std::move(text), {}, {}, {}});
}

bool Simulator::lost(const Link& link) {
    if (link.loss == 0) {
        return false;
    }
    std::uniform_int_distribution<unsigned> chance(1, 100);
    return chance(random_) <= link.loss;
}

void Simulator::enqueue_hop(NodeId source, NodeId destination, bool multi,
                            std::size_t link_index, const std::shared_ptr<const Bytes>& bytes) {
    const auto& link = topology_.links[link_index];
    if (!link.up || lost(link)) {
        ++stats_.drops;
        append({0, now_, "DROP", source, destination,
                std::string(name(static_cast<Code>((*bytes)[1]))) +
                (link.up ? " · modeled packet loss" : " · link down"), {}, {}, {}});
        return;
    }
    scheduled_.push(std::make_shared<Event>(now_ + link.delay, ++next_event_,
                     Delivery{source, destination, multi, link_index, link.epoch, bytes}));
}

void Simulator::transmit(NodeId source, std::optional<NodeId> destination, const Control& packet) {
    const auto& from = node(source).identity().local;
    const auto to = destination ? node(*destination).identity().local : all_rpl_nodes;
    const auto bytes = std::make_shared<const Bytes>(encode(packet, from, to));
    const auto code = code_of(packet);
    ++stats_.sent[static_cast<std::size_t>(code)];
    append({0, now_, std::string(name(code)), source, destination, describe(packet), hex(*bytes),
            from.text(), to.text()});
    if (destination) {
        if (const auto index = link_between(source, *destination)) {
            enqueue_hop(source, *destination, false, *index, bytes);
        }
    } else {
        for (std::size_t index = 0; index < topology_.links.size(); ++index) {
            const auto& link = topology_.links[index];
            if (!link.up) {
                continue;
            }
            if (link.a == source) {
                enqueue_hop(source, link.b, true, index, bytes);
            } else if (link.b == source) {
                enqueue_hop(source, link.a, true, index, bytes);
            }
        }
    }
}

void Simulator::deliver(const Delivery& delivery) {
    const auto& link = topology_.links[delivery.link];
    if (!link.up || delivery.epoch != link.epoch) {
        ++stats_.drops;
        append({0, now_, "DROP", delivery.from, delivery.to,
                "Link changed while frame was in flight", {}, {}, {}});
        return;
    }
    std::optional<Control> control;
    try {
        control = decode(*delivery.bytes, node(delivery.from).identity().local,
                    delivery.multicast ? all_rpl_nodes : node(delivery.to).identity().local);
    } catch (const std::invalid_argument& error) {
        ++stats_.drops;
        note(delivery.to, "DROP", error.what());
        return;
    }
    ++stats_.delivered;
    mutable_node(delivery.to).on_control(delivery.from, delivery.multicast, *control);
}

void Simulator::step_event() {
    if (scheduled_.empty()) {
        return;
    }
    const auto event = scheduled_.top();
    scheduled_.pop();
    now_ = event->when;
    if (const auto* alarm = std::get_if<Alarm>(&event->data)) {
        mutable_node(alarm->node).on_timer(alarm->timer, alarm->token);
    } else {
        deliver(std::get<Delivery>(event->data));
    }
}

void Simulator::run(Millis duration) {
    if (duration > 60000 || duration > std::numeric_limits<Millis>::max() - now_) {
        throw std::invalid_argument("step exceeds 60 seconds");
    }
    const auto until = now_ + duration;
    while (!scheduled_.empty() && scheduled_.top()->when <= until) {
        step_event();
    }
    now_ = until;
}

void Simulator::set_link(std::size_t index, bool up, unsigned loss, unsigned cost) {
    if (index >= topology_.links.size() || loss > 100 || cost < 1 || cost > 9) {
        throw std::invalid_argument("invalid link, loss or cost");
    }
    auto& link = topology_.links[index];
    last_probe_.reset();
    const bool state_change = link.up != up;
    const bool reselect = state_change || link.cost != cost;
    link.loss = loss;
    link.cost = cost;
    if (state_change) {
        link.up = up;
        ++link.epoch;
    }
    append({0, now_, "LINK", link.a, link.b, std::string(up ? "UP" : "DOWN") +
            " · loss " + std::to_string(loss) + "% · OF0 step " + std::to_string(cost),
            {}, {}, {}});
    if (reselect) {
        mutable_node(link.a).on_link(link.b, up);
        mutable_node(link.b).on_link(link.a, up);
    }
}

void Simulator::repair() {
    last_probe_.reset();
    mutable_node(1).global_repair();
}

void Simulator::refresh() {
    mutable_node(1).refresh_children();
    if (profile_.mode == Mode::storing) {
        note(1, "DTSN", "Root increased DTSN; children refresh DAO");
    }
}

void Simulator::discover(NodeId source, std::optional<NodeId> neighbor) {
    if (neighbor && !step(source, *neighbor)) {
        throw std::invalid_argument("DIS target must be an adjacent reachable node");
    }
    mutable_node(source).solicit(neighbor);
}

void Simulator::probe(NodeId source, NodeId target) {
    const auto& to = node(target).identity();
    (void)node(source);
    Probe result{source, target, false, {source}, {}};
    bool down = false;
    bool rank_error = false;
    NodeId current = source;
    for (unsigned hop = 0; hop < 32; ++hop) {
        if (current == target) {
            result.delivered = true;
            result.reason = "Reached " + node_label(target);
            break;
        }
        auto& router = mutable_node(current);
        auto next = router.down(to.global);
        if (next) {
            down = true;
        } else if (!down) {
            next = router.parent();
        }
        if (!next) {
            if (down && result.path.size() >= 2) {
                mutable_node(result.path[result.path.size() - 2]).forwarding_error(to.global, current);
            }
            result.reason = "No " + std::string(down || current == 1 ? "downward" : "upward") +
                            " route at " + node_label(current);
            break;
        }
        const auto index = link_between(current, *next);
        if (!index || !topology_.links[*index].up || lost(topology_.links[*index])) {
            result.reason = "Link did not deliver " + node_label(current) + " → " + node_label(*next);
            break;
        }
        auto& receiver = mutable_node(*next);
        const auto check = check_rank(router.sender_rank(*next), receiver.rank(),
                                       receiver.min_hop(), down, rank_error);
        result.path.push_back(*next);
        if (check.drop) {
            receiver.rank_inconsistency();
            result.reason = "Second Rank inconsistency at " + node_label(*next);
            break;
        }
        if (check.rank_error && !rank_error) {
            note(*next, "RANK-ERROR", "Set R flag for first Rank inconsistency");
        }
        rank_error = check.rank_error;
        current = *next;
    }
    if (result.reason.empty()) {
        result.reason = "Hop limit reached";
    }
    append({0, now_, "PROBE", source, target, result.reason, {}, {}, {}});
    last_probe_ = std::move(result);
}

}  // namespace rpl
