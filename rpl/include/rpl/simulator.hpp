#pragma once

#include "rpl/node.hpp"

#include <deque>
#include <memory>
#include <queue>

namespace rpl {

struct LayoutNode {
    std::string label;
    unsigned x;
    unsigned y;
};

struct Link {
    NodeId a;
    NodeId b;
    unsigned cost;
    unsigned loss;
    Millis delay;
    bool up = true;
    std::uint64_t epoch = 0;
};

struct Scenario {
    std::string key;
    std::string title;
    std::vector<LayoutNode> layout;
    std::vector<Link> links;
};

struct LogEntry {
    std::uint64_t id;
    Millis time;
    std::string kind;
    NodeId node;
    std::optional<NodeId> peer;
    std::string text;
    std::string bytes;
    std::string source;
    std::string destination;
};

struct Statistics {
    std::array<unsigned, 4> sent{};
    unsigned drops = 0;
    unsigned delivered = 0;
    unsigned suppressed = 0;
};

struct Probe {
    NodeId source;
    NodeId target;
    bool delivered = false;
    std::vector<NodeId> path;
    std::string reason;
};

[[nodiscard]] Scenario scenario(std::string_view key);
[[nodiscard]] Profile lab_profile(Mode mode);

class Simulator final : private NodeIo {
public:
    Simulator(Scenario scenario, Profile profile, std::uint32_t seed);
    Simulator(const Simulator&) = delete;
    Simulator& operator=(const Simulator&) = delete;

    void step_event();
    void run(Millis duration);
    void set_link(std::size_t index, bool up, unsigned loss, unsigned cost);
    void repair();
    void refresh();
    void discover(NodeId source, std::optional<NodeId> neighbor);
    void probe(NodeId source, NodeId target);

    [[nodiscard]] Millis now() const override { return now_; }
    [[nodiscard]] const Scenario& topology() const { return topology_; }
    [[nodiscard]] const Profile& profile() const { return profile_; }
    [[nodiscard]] std::uint32_t seed() const { return seed_; }
    [[nodiscard]] std::span<const Node> nodes() const { return nodes_; }
    [[nodiscard]] const Node& node(NodeId id) const;
    [[nodiscard]] const Statistics& stats() const { return stats_; }
    [[nodiscard]] const std::deque<LogEntry>& events() const { return log_; }
    [[nodiscard]] const std::optional<Probe>& last_probe() const { return last_probe_; }

private:
    struct Alarm {
        NodeId node;
        Timer timer;
        std::uint64_t token;
    };
    struct Delivery {
        NodeId from;
        NodeId to;
        bool multicast;
        std::size_t link;
        std::uint64_t epoch;
        std::shared_ptr<const Bytes> bytes;
    };
    struct Event {
        Millis when;
        std::uint64_t order;
        std::variant<Alarm, Delivery> data;
    };
    using Queued = std::shared_ptr<const Event>;
    struct Later {
        bool operator()(const Queued& left, const Queued& right) const;
    };

    [[nodiscard]] std::optional<std::size_t> link_between(NodeId a, NodeId b) const;
    [[nodiscard]] Node& mutable_node(NodeId id);
    [[nodiscard]] std::mt19937& random() override { return random_; }
    [[nodiscard]] std::optional<unsigned> step(NodeId source, NodeId neighbor) const override;
    void schedule(NodeId node, Timer timer, Millis delay, std::uint64_t token) override;
    void transmit(NodeId source, std::optional<NodeId> destination, const Control& packet) override;
    void note(NodeId node, std::string_view kind, std::string text) override;
    void enqueue_hop(NodeId source, NodeId destination, bool multi,
                     std::size_t link_index, const std::shared_ptr<const Bytes>& bytes);
    void deliver(const Delivery& delivery);
    void append(LogEntry entry);
    [[nodiscard]] bool lost(const Link& link);

    Scenario topology_;
    Profile profile_;
    std::uint32_t seed_;
    std::mt19937 random_;
    std::vector<Node> nodes_;
    std::priority_queue<Queued, std::vector<Queued>, Later> scheduled_;
    std::deque<LogEntry> log_;
    Statistics stats_;
    std::optional<Probe> last_probe_;
    Millis now_ = 0;
    std::uint64_t next_event_ = 0;
    std::uint64_t next_log_ = 0;
};

}  // namespace rpl
