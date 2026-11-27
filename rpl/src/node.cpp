#include "rpl/node.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace rpl {
namespace {

constexpr Millis ack_delay = 360;
constexpr unsigned max_attempts = 3;
constexpr Millis dis_delay = 950;
constexpr std::uint8_t infinity_lifetime = 0xff;

bool supports(const DodagConfig& config) {
    return config.objective_code_point == 0 && config.path_control_size == 0 &&
           config.min_hop_rank_increase != 0 && config.min_hop_rank_increase != infinite_rank &&
           config.interval_min > 0 && config.interval_min <= 32 && config.interval_doublings <= 32 &&
           config.interval_min + config.interval_doublings <= 48 &&
           config.default_lifetime > 0 && config.lifetime_unit > 0;
}

std::string peer_name(NodeId peer) {
    return "N" + std::to_string(peer);
}

}  // namespace

RankCheck check_rank(Rank sender, Rank receiver, Rank min_hop, bool down, bool rank_error) {
    if (min_hop == 0 || sender == infinite_rank || receiver == infinite_rank) {
        return {rank_error, false};
    }
    const auto from = sender / min_hop;
    const auto to = receiver / min_hop;
    const bool inconsistent = down ? from > to : from < to;
    return {rank_error || inconsistent, rank_error && inconsistent};
}

Node::Node(Identity identity, Profile profile, NodeIo& io)
    : identity_(std::move(identity)), profile_(profile), io_(io),
      config_(profile.config), mode_(profile.mode) {
    if (!supports(config_) || profile_.dao_delay == 0) {
        throw std::invalid_argument("unsupported DODAG configuration");
    }
}

void Node::start() {
    if (identity_.root) {
        dodag_ = identity_.global;
        version_ = initial_sequence;
        rank_ = lowest_rank_ = previous_rank_ = config_.min_hop_rank_increase;
        restart_trickle();
    } else {
        std::uniform_int_distribution<Millis> jitter(20, 180);
        io_.schedule(identity_.id, Timer::discover, jitter(io_.random()), ++discovery_token_);
    }
}

void Node::schedule_discovery() {
    std::uniform_int_distribution<Millis> jitter(0, 220);
    io_.schedule(identity_.id, Timer::discover, dis_delay + jitter(io_.random()),
                 ++discovery_token_);
}

void Node::schedule_dio() {
    const auto time = trickle_.begin_interval(io_.random());
    const auto token = ++trickle_token_;
    io_.schedule(identity_.id, Timer::dio_send, time, token);
    io_.schedule(identity_.id, Timer::dio_end, trickle_.interval(), token);
}

void Node::restart_trickle() {
    trickle_.configure(config_.interval_min, config_.interval_doublings, config_.redundancy);
    schedule_dio();
}

void Node::reset_trickle() {
    if (sending_dio() && trickle_.reset()) {
        schedule_dio();
    }
}

void Node::send_dio(std::optional<NodeId> peer) {
    if (version_ && sending_dio()) {
        io_.transmit(identity_.id, peer, Dio{instance_, *version_, rank_, true,
                    static_cast<std::uint8_t>(mode_), 0, dtsn_, dodag_, config_});
    }
}

void Node::solicit(std::optional<NodeId> peer) {
    io_.transmit(identity_.id, peer, Dis{});
}

void Node::on_timer(Timer timer, std::uint64_t token) {
    switch (timer) {
    case Timer::dio_send:
        if (token == trickle_token_ && sending_dio()) {
            if (trickle_.should_transmit()) {
                send_dio(std::nullopt);
            } else {
                io_.note(identity_.id, "SUPPRESS", "Trickle suppressed DIO");
            }
        }
        break;
    case Timer::dio_end:
        if (token == trickle_token_ && sending_dio()) {
            trickle_.next_interval();
            schedule_dio();
        }
        break;
    case Timer::discover:
        if (token == discovery_token_ && !active()) {
            solicit(std::nullopt);
            schedule_discovery();
        }
        break;
    case Timer::settle:
        if (token == settle_token_ && !active()) {
            reconsider();
        }
        break;
    case Timer::dao:
        if (token == dao_token_ && dao_scheduled_) {
            dao_scheduled_ = false;
            advertise();
        }
        break;
    case Timer::ack:
        retry_dao(token);
        break;
    case Timer::refresh:
        if (token == refresh_token_ && active()) {
            schedule_dao(true);
        }
        break;
    case Timer::expire:
        if (token == expiry_token_) {
            expire_routes();
        }
        break;
    }
}

void Node::on_control(NodeId sender, bool multicast, const Control& control) {
    std::visit([&](const auto& packet) { on(sender, multicast, packet); }, control);
}

void Node::on(NodeId from, bool multicast, const Dis& packet) {
    if (!sending_dio()) {
        return;
    }
    if (const auto& filter = packet.solicited) {
        if ((filter->instance && *filter->instance != instance_) ||
            (filter->version && filter->version != version_) ||
            (filter->dodag && *filter->dodag != dodag_)) {
            return;
        }
    }
    if (multicast) {
        reset_trickle();
    } else {
        send_dio(from);
    }
}

void Node::on(NodeId from, bool, const Dio& packet) {
    if (packet.instance != 0 || !packet.grounded || packet.preference != 0 ||
        !packet.dodag.unicast() || packet.dodag.link_local() ||
        (packet.mop != 0 && packet.mop != 2) ||
        (version_ && (packet.dodag != dodag_ || packet.mop != static_cast<std::uint8_t>(mode_)))) {
        return;
    }
    Dio learned = packet;
    if (!learned.config && version_ && *version_ == learned.version) {
        learned.config = config_;
    }
    if (!learned.config || !supports(*learned.config)) {
        if (!learned.config && !version_) {
            solicit(from);
        }
        return;
    }
    if ((version_ == learned.version && *learned.config != config_) ||
        learned.rank < learned.config->min_hop_rank_increase) {
        return;
    }

    const auto existing = neighbors_.find(from);
    if (existing != neighbors_.end()) {
        const auto order = compare_sequence(learned.version, existing->second.dio.version);
        if (order == Order::older || order == Order::unordered) {
            return;
        }
    }
    const auto previous = existing == neighbors_.end() ? std::optional<std::uint8_t>{} :
                                                         std::optional{existing->second.dio.dtsn};
    const bool was_parent = parent_ == from;
    const auto old_rank = rank_;
    const auto old_parents = parents_;
    const auto old_version = version_;
    neighbors_.insert_or_assign(from, Neighbor{std::move(learned), io_.now()});
    reconsider();

    if (was_parent && parent_ == from && old_version == version_ && previous && storing() &&
        compare_sequence(packet.dtsn, *previous) == Order::newer) {
        schedule_dao(true);
        // A storing router may refresh its immediate children in turn.
        refresh_children();
    }
    if (rank_ != infinite_rank && old_rank == rank_ && old_parents == parents_ &&
        old_version == version_ && version_ == packet.version &&
        packet.rank / min_hop() < rank_ / min_hop()) {
        trickle_.consistent();
    }
}

std::optional<Node::Candidate> Node::candidate(NodeId id, const Neighbor& neighbor) const {
    const auto& dio = neighbor.dio;
    const auto step = io_.step(identity_.id, id);
    if (!step || *step < 1 || *step > 9 || dio.rank == infinite_rank) {
        return std::nullopt;
    }
    const auto ordering = version_ ? compare_sequence(dio.version, *version_) : Order::newer;
    if (ordering == Order::older || ordering == Order::unordered) {
        return std::nullopt;
    }
    const auto min_hop_rank = dio.config->min_hop_rank_increase;
    const auto proposed = dio.rank + *step * min_hop_rank;  // OF0, Rf=1 and Sr=0.
    if (proposed >= infinite_rank) {
        return std::nullopt;
    }
    if (ordering == Order::equal) {
        const auto ceiling = rank_ != infinite_rank ? rank_ : previous_rank_;
        if (hold_until_ > io_.now() || dio.rank / min_hop_rank >= ceiling / min_hop_rank) {
            return std::nullopt;
        }
        if (config_.max_rank_increase != 0 &&
            proposed > static_cast<unsigned>(lowest_rank_) + config_.max_rank_increase) {
            return std::nullopt;
        }
    }
    return Candidate{id, static_cast<Rank>(proposed), dio.version};
}

std::optional<Node::Candidate> Node::best_parent() const {
    std::optional<Candidate> best;
    for (const auto& [id, neighbor] : neighbors_) {
        const auto value = candidate(id, neighbor);
        if (!value) {
            continue;
        }
        if (!best) {
            best = value;
            continue;
        }
        const auto ordering = compare_sequence(value->version, best->version);
        const bool preferred_tie = parent_ == id ||
            (parent_ != best->id && neighbor.heard_at > neighbors_.at(best->id).heard_at);
        if (ordering == Order::newer ||
            (ordering == Order::equal &&
             (value->rank < best->rank || (value->rank == best->rank && preferred_tie)))) {
            best = value;
        }
    }
    return best;
}

void Node::reconsider() {
    if (identity_.root) {
        return;
    }
    if (const auto best = best_parent()) {
        set_parent(*best);
    } else if (parent_) {
        detach();
    }
}

void Node::set_parent(const Candidate& next) {
    const auto old_parent = parent_;
    const auto old_rank = rank_;
    const auto& dio = neighbors_.at(next.id).dio;
    const bool new_version = version_ != next.version;
    if (new_version) {
        cleanup_version();
        config_ = *dio.config;
        mode_ = static_cast<Mode>(dio.mop);
        instance_ = dio.instance;
        dodag_ = dio.dodag;
        version_ = next.version;
        lowest_rank_ = infinite_rank;
    } else if (old_parent && old_parent != next.id) {
        withdraw_from(*old_parent);
    }
    parent_ = next.id;
    rank_ = previous_rank_ = next.rank;
    lowest_rank_ = std::min(lowest_rank_, rank_);
    hold_until_ = 0;
    parents_.clear();
    for (const auto& [id, neighbor] : neighbors_) {
        if (const auto potential = candidate(id, neighbor); potential && potential->version == version_) {
            parents_.push_back(id);
        }
    }
    if (new_version || old_parent != parent_) {
        ++discovery_token_;
        ++settle_token_;
        io_.note(identity_.id, new_version ? "JOIN" : "PARENT",
                 "Parent " + peer_name(next.id) + " · Rank " + std::to_string(rank_) +
                 " · Version " + std::to_string(*version_));
        schedule_dao(true);
        if (!new_version) {
            refresh_children();
        }
    }
    if (new_version || !old_parent) {
        restart_trickle();
    } else if (old_rank != rank_ || old_parent != parent_) {
        reset_trickle();
    }
}

void Node::detach() {
    withdraw_from(*parent_);
    parent_.reset();
    parents_.clear();
    rank_ = infinite_rank;
    ++refresh_token_;
    ++dao_token_;
    dao_scheduled_ = false;
    refresh_self_ = false;
    hold_until_ = io_.now() + 3 * (Millis{1} << config_.interval_min);
    io_.schedule(identity_.id, Timer::settle, hold_until_ - io_.now(), ++settle_token_);
    io_.note(identity_.id, "POISON", "Lost last feasible parent; advertise INFINITE_RANK");
    restart_trickle();
    schedule_discovery();
}

void Node::cleanup_version() {
    routes_.clear();
    last_dao_.clear();
    awaiting_.clear();
    ++expiry_token_;
    ++refresh_token_;
    ++dao_token_;
    dao_scheduled_ = false;
    refresh_self_ = false;
}

void Node::on_link(NodeId peer, bool up) {
    if (!up) {
        neighbors_.erase(peer);
        last_dao_.erase(peer);
        std::erase_if(awaiting_, [&](const auto& item) { return item.second.peer == peer; });
        for (auto& [address, route] : routes_) {
            if (route.reachable && route.via == peer) {
                withdraw_route(address, route, "Next hop unreachable");
            }
        }
        schedule_expiry();
        reconsider();
    } else {
        reconsider();
        solicit(peer);
    }
}

void Node::global_repair() {
    if (!identity_.root) {
        return;
    }
    version_ = advance(*version_);
    dtsn_ = advance(dtsn_);
    cleanup_version();
    io_.note(identity_.id, "REPAIR", "Root started DODAG Version " + std::to_string(*version_));
    restart_trickle();
}

void Node::refresh_children() {
    if (active() && storing()) {
        dtsn_ = advance(dtsn_);
        reset_trickle();
    }
}

void Node::rank_inconsistency() {
    reset_trickle();
}

DaoGroup Node::group(const Address& address, std::uint8_t sequence, std::uint8_t lifetime) const {
    return {{{address, 128}}, {{false, single_path_control, sequence, lifetime, {}}}};
}

void Node::schedule_dao(bool refresh_self) {
    if (!storing() || !parent_) {
        return;
    }
    refresh_self_ = refresh_self_ || refresh_self;
    if (!dao_scheduled_) {
        dao_scheduled_ = true;
        io_.schedule(identity_.id, Timer::dao, profile_.dao_delay, ++dao_token_);
    }
}

void Node::schedule_refresh() {
    if (profile_.periodic_refresh && config_.default_lifetime != infinity_lifetime) {
        const auto lifetime_ms = Millis{config_.default_lifetime} * config_.lifetime_unit * 1000;
        io_.schedule(identity_.id, Timer::refresh, lifetime_ms * 3 / 4, ++refresh_token_);
    }
}

void Node::advertise() {
    if (!parent_) {
        return;
    }
    if (std::exchange(refresh_self_, false)) {
        path_sequence_ = advance(path_sequence_);
        schedule_refresh();
    }
    std::vector<DaoGroup> groups;
    groups.push_back(group(identity_.global, path_sequence_, config_.default_lifetime));
    for (const auto& [address, route] : routes_) {
        const bool usable = route.reachable && (!route.expires || *route.expires > io_.now());
        groups.push_back(group(address, route.sequence, usable ? route.lifetime : 0));
    }
    send_dao(*parent_, std::move(groups), false);
}

void Node::withdraw_from(NodeId peer) {
    std::erase_if(awaiting_, [&](const auto& item) { return item.second.peer == peer; });
    if (!storing() || !io_.step(identity_.id, peer)) {
        return;
    }
    path_sequence_ = advance(path_sequence_);
    std::vector<DaoGroup> groups;
    groups.push_back(group(identity_.global, path_sequence_, 0));
    for (const auto& [address, route] : routes_) {
        if (route.reachable) {
            groups.push_back(group(address, route.sequence, 0));
        }
    }
    io_.note(identity_.id, "NO-PATH", "Withdraw subtree from " + peer_name(peer));
    send_dao(peer, std::move(groups), true);
}

void Node::send_dao(NodeId peer, std::vector<DaoGroup> groups, bool withdrawal) {
    dao_sequence_ = advance(dao_sequence_);
    Dao packet{instance_, true, dao_sequence_, std::nullopt, std::move(groups)};
    // Each new advertisement is a full snapshot. A retry of its predecessor
    // would be stale according to the receiver's per-sender DAOSequence.
    std::erase_if(awaiting_, [&](const auto& item) { return item.second.peer == peer; });
    io_.transmit(identity_.id, peer, packet);
    const auto token = ++ack_token_;
    awaiting_.emplace(token, AckWait{peer, std::move(packet), 1, withdrawal});
    io_.schedule(identity_.id, Timer::ack, ack_delay, token);
}

void Node::retry_dao(std::uint64_t token) {
    const auto pending = awaiting_.find(token);
    if (pending == awaiting_.end()) {
        return;
    }
    auto& request = pending->second;
    if (request.attempts >= max_attempts || !io_.step(identity_.id, request.peer) ||
        (!request.withdrawal && parent_ != request.peer)) {
        io_.note(identity_.id, "TIMEOUT", "No DAO-ACK from " + peer_name(request.peer));
        awaiting_.erase(pending);
        return;
    }
    ++request.attempts;
    io_.note(identity_.id, "RETRY", "Retransmit DAO sequence " +
             std::to_string(request.packet.sequence) + " to " + peer_name(request.peer));
    io_.transmit(identity_.id, request.peer, request.packet);
    io_.schedule(identity_.id, Timer::ack, ack_delay, token);
}

void Node::on(NodeId from, bool multicast, const Dao& packet) {
    if (multicast || !storing() || !active() || packet.instance != instance_ ||
        (packet.dodag && packet.dodag != dodag_)) {
        return;
    }
    const auto previous = last_dao_.find(from);
    const auto order = previous == last_dao_.end() ? Order::newer :
                                                       compare_sequence(packet.sequence, previous->second);
    if (order == Order::older || order == Order::unordered) {
        return;
    }
    if (order == Order::newer) {
        // This profile maintains a single path to each on-mesh host address.
        std::set<Address> unique;
        for (const auto& section : packet.groups) {
            if (section.transits.size() != 1 || !section.transits.front().parents.empty() ||
                section.transits.front().external ||
                !(section.transits.front().path_control & single_path_control)) {
                return;
            }
            for (const auto& target : section.targets) {
                if (target.length != 128 || !target.address.unicast() || target.address.link_local() ||
                    target.address == identity_.global || !unique.insert(target.address).second) {
                    return;
                }
            }
        }
        last_dao_[from] = packet.sequence;
        for (const auto& section : packet.groups) {
            for (const auto& target : section.targets) {
                install_target(from, target.address, section.transits.front());
            }
        }
        schedule_expiry();
    }
    // A duplicate (e.g. after an ACK was lost) is acknowledged without
    // processing its route entries or restarting their lifetimes.
    if (packet.ack_requested) {
        io_.transmit(identity_.id, from, DaoAck{instance_, packet.sequence, 0, packet.dodag});
    }
}

void Node::on(NodeId from, bool multicast, const DaoAck& packet) {
    if (multicast || packet.instance != instance_ ||
        (packet.dodag && packet.dodag != dodag_)) {
        return;
    }
    const auto pending = std::ranges::find_if(awaiting_, [&](const auto& entry) {
        return entry.second.peer == from && entry.second.packet.sequence == packet.sequence;
    });
    if (pending != awaiting_.end()) {
        awaiting_.erase(pending);
    }
}

void Node::install_target(NodeId from, const Address& address, const Transit& path) {
    const auto current = routes_.find(address);
    const auto ordering = current == routes_.end() ? Order::newer :
                           compare_sequence(path.path_sequence, current->second.sequence);
    if (ordering == Order::older || ordering == Order::unordered) {
        return;
    }
    if (path.path_lifetime == 0) {
        if (current != routes_.end() && current->second.via == from) {
            current->second.sequence = path.path_sequence;
            if (current->second.reachable) {
                withdraw_route(address, current->second, "No-Path DAO");
            }
        } else if (current == routes_.end()) {
            routes_.emplace(address, DownRoute{from, path.path_sequence, 0, std::nullopt, false});
        }
        return;
    }
    if (ordering == Order::equal &&
        (current->second.reachable || current->second.via == from)) {
        return;
    }
    const auto expiry = path.path_lifetime == infinity_lifetime ? std::optional<Millis>{} :
        std::optional{io_.now() + Millis{path.path_lifetime} * config_.lifetime_unit * 1000};
    routes_.insert_or_assign(address, DownRoute{from, path.path_sequence, path.path_lifetime, expiry, true});
    io_.note(identity_.id, "ROUTE", address.text() + " via " + peer_name(from) +
             " · Path Sequence " + std::to_string(path.path_sequence));
    schedule_dao(false);
}

void Node::withdraw_route(const Address& address, DownRoute& route, std::string_view reason) {
    route.reachable = false;
    route.lifetime = 0;
    route.expires.reset();
    io_.note(identity_.id, "WITHDRAW", address.text() + " · " + std::string(reason));
    schedule_dao(false);
}

void Node::schedule_expiry() {
    ++expiry_token_;
    std::optional<Millis> earliest;
    for (const auto& [address, route] : routes_) {
        if (route.expires && (!earliest || route.expires < earliest)) {
            earliest = route.expires;
        }
    }
    if (earliest) {
        io_.schedule(identity_.id, Timer::expire, *earliest > io_.now() ? *earliest - io_.now() : 0,
                     expiry_token_);
    }
}

void Node::expire_routes() {
    for (auto& [address, route] : routes_) {
        if (route.expires && *route.expires <= io_.now()) {
            withdraw_route(address, route, "Path Lifetime expired");
        }
    }
    schedule_expiry();
}

std::optional<NodeId> Node::down(const Address& target) const {
    const auto route = routes_.find(target);
    if (active() && route != routes_.end() && route->second.reachable &&
        (!route->second.expires || *route->second.expires > io_.now())) {
        return route->second.via;
    }
    return std::nullopt;
}

void Node::forwarding_error(const Address& target, NodeId via) {
    if (const auto route = routes_.find(target);
        route != routes_.end() && route->second.via == via && route->second.reachable) {
        withdraw_route(target, route->second, "Forwarding-Error from " + peer_name(via));
        schedule_expiry();
    }
}

Rank Node::sender_rank(NodeId next) const {
    const auto entry = neighbors_.find(next);
    if (version_ && entry != neighbors_.end() &&
        compare_sequence(entry->second.dio.version, *version_) == Order::newer) {
        return infinite_rank;
    }
    return rank_;
}

}  // namespace rpl
