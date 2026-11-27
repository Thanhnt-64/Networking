#pragma once

#include "rpl/timers.hpp"
#include "rpl/wire.hpp"

#include <map>
#include <random>

namespace rpl {

using NodeId = std::uint16_t;
enum class Timer { dio_send, dio_end, discover, settle, dao, ack, refresh, expire };
enum class Mode : std::uint8_t { upward_only = 0, storing = 2 };

struct Identity {
    NodeId id;
    Address local;
    Address global;
    bool root;
};

struct Profile {
    Mode mode = Mode::storing;
    DodagConfig config;
    Millis dao_delay = 180;
    bool periodic_refresh = true;
};

// One modeled interface per node. This port exposes only one-hop state.
class NodeIo {
public:
    virtual ~NodeIo() = default;
    [[nodiscard]] virtual Millis now() const = 0;
    virtual std::mt19937& random() = 0;
    [[nodiscard]] virtual std::optional<unsigned> step(NodeId source, NodeId neighbor) const = 0;
    virtual void schedule(NodeId node, Timer timer, Millis delay, std::uint64_t token) = 0;
    virtual void transmit(NodeId source, std::optional<NodeId> destination, const Control& packet) = 0;
    virtual void note(NodeId node, std::string_view kind, std::string text) = 0;
};

struct DownRoute {
    NodeId via;
    std::uint8_t sequence;
    std::uint8_t lifetime;
    std::optional<Millis> expires;
    bool reachable;
};

struct RankCheck {
    bool rank_error;
    bool drop;
};

[[nodiscard]] RankCheck check_rank(Rank sender, Rank receiver, Rank min_hop,
                                   bool down, bool rank_error);

class Node {
public:
    Node(Identity identity, Profile profile, NodeIo& io);

    void start();
    void on_timer(Timer timer, std::uint64_t token);
    void on_control(NodeId sender, bool multicast, const Control& control);
    void on_link(NodeId peer, bool up);
    void global_repair();
    void refresh_children();
    void solicit(std::optional<NodeId> peer);
    void rank_inconsistency();
    void forwarding_error(const Address& target, NodeId via);

    [[nodiscard]] const Identity& identity() const { return identity_; }
    [[nodiscard]] Rank rank() const { return rank_; }
    [[nodiscard]] Rank min_hop() const { return config_.min_hop_rank_increase; }
    [[nodiscard]] std::optional<NodeId> parent() const { return parent_; }
    [[nodiscard]] std::optional<std::uint8_t> version() const { return version_; }
    [[nodiscard]] std::uint8_t dtsn() const { return dtsn_; }
    [[nodiscard]] Millis dio_interval() const { return trickle_.interval(); }
    [[nodiscard]] const std::vector<NodeId>& parents() const { return parents_; }
    [[nodiscard]] const std::map<Address, DownRoute>& routes() const { return routes_; }
    [[nodiscard]] std::optional<NodeId> down(const Address& target) const;
    [[nodiscard]] Rank sender_rank(NodeId next) const;

private:
    struct Candidate {
        NodeId id;
        Rank rank;
        std::uint8_t version;
    };
    struct Neighbor {
        Dio dio;
        Millis heard_at;
    };
    struct AckWait {
        NodeId peer;
        Dao packet;
        unsigned attempts;
        bool withdrawal;
    };

    [[nodiscard]] bool active() const { return identity_.root || parent_.has_value(); }
    [[nodiscard]] bool sending_dio() const { return active() || hold_until_ > io_.now(); }
    [[nodiscard]] bool storing() const { return mode_ == Mode::storing; }
    void on(NodeId from, bool multicast, const Dis& packet);
    void on(NodeId from, bool multicast, const Dio& packet);
    void on(NodeId from, bool multicast, const Dao& packet);
    void on(NodeId from, bool multicast, const DaoAck& packet);
    void send_dio(std::optional<NodeId> peer);
    void schedule_dio();
    void reset_trickle();
    void restart_trickle();
    void schedule_discovery();
    void reconsider();
    [[nodiscard]] std::optional<Candidate> best_parent() const;
    [[nodiscard]] std::optional<Candidate> candidate(NodeId id, const Neighbor& neighbor) const;
    void set_parent(const Candidate& next);
    void detach();
    void cleanup_version();

    void schedule_dao(bool refresh_self);
    void advertise();
    void withdraw_from(NodeId peer);
    [[nodiscard]] DaoGroup group(const Address& address, std::uint8_t sequence,
                                  std::uint8_t lifetime) const;
    void send_dao(NodeId peer, std::vector<DaoGroup> groups, bool withdrawal);
    void retry_dao(std::uint64_t token);
    void schedule_refresh();
    void schedule_expiry();
    void expire_routes();
    void install_target(NodeId from, const Address& address, const Transit& path);
    void withdraw_route(const Address& address, DownRoute& route, std::string_view reason);

    Identity identity_;
    Profile profile_;
    NodeIo& io_;
    Trickle trickle_;
    DodagConfig config_;
    Mode mode_;
    Address dodag_;
    std::optional<std::uint8_t> version_;
    std::uint8_t instance_ = 0;
    std::uint8_t dtsn_ = initial_sequence;
    std::uint8_t dao_sequence_ = initial_sequence;
    std::uint8_t path_sequence_ = initial_sequence;
    Rank rank_ = infinite_rank;
    Rank lowest_rank_ = infinite_rank;
    Rank previous_rank_ = infinite_rank;
    std::optional<NodeId> parent_;
    std::vector<NodeId> parents_;
    std::map<NodeId, Neighbor> neighbors_;
    std::map<Address, DownRoute> routes_;
    std::map<NodeId, std::uint8_t> last_dao_;
    std::map<std::uint64_t, AckWait> awaiting_;
    Millis hold_until_ = 0;
    std::uint64_t trickle_token_ = 0;
    std::uint64_t discovery_token_ = 0;
    std::uint64_t settle_token_ = 0;
    std::uint64_t dao_token_ = 0;
    std::uint64_t ack_token_ = 0;
    std::uint64_t refresh_token_ = 0;
    std::uint64_t expiry_token_ = 0;
    bool dao_scheduled_ = false;
    bool refresh_self_ = false;
};

}  // namespace rpl
