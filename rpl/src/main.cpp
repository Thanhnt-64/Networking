#include "rpl/simulator.hpp"

#include <charconv>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace {

void json_string(std::ostream& out, std::string_view value) {
    out << '"';
    for (const auto ch : value) {
        if (ch == '"' || ch == '\\') {
            out << '\\' << ch;
        } else if (static_cast<unsigned char>(ch) < 0x20) {
            constexpr std::string_view hex = "0123456789abcdef";
            const auto byte = static_cast<unsigned char>(ch);
            out << "\\u00" << hex[byte >> 4] << hex[byte & 0x0f];
        } else {
            out << ch;
        }
    }
    out << '"';
}

template<class T>
void optional_number(std::ostream& out, std::optional<T> number) {
    if (number) {
        out << +*number;
    } else {
        out << "null";
    }
}

void write_nodes(std::ostream& out, const rpl::Simulator& sim) {
    bool comma = false;
    for (const auto& node : sim.nodes()) {
        if (comma) out << ',';
        comma = true;
        const auto& id = node.identity();
        const auto& layout = sim.topology().layout[id.id - 1];
        out << "{\"id\":" << id.id << ",\"name\":";
        json_string(out, layout.label);
        out << ",\"x\":" << layout.x << ",\"y\":" << layout.y
            << ",\"root\":" << (id.root ? "true" : "false") << ",\"parent\":";
        optional_number(out, node.parent());
        out << ",\"rank\":" << node.rank() << ",\"version\":";
        optional_number(out, node.version());
        out << ",\"dtsn\":" << +node.dtsn() << ",\"interval\":" << node.dio_interval()
            << ",\"address\":";
        json_string(out, id.global.text());
        out << ",\"local\":";
        json_string(out, id.local.text());
        out << ",\"parents\":[";
        for (std::size_t index = 0; index < node.parents().size(); ++index) {
            if (index) out << ',';
            out << node.parents()[index];
        }
        out << "],\"routes\":[";
        bool route_comma = false;
        for (const auto& [target, entry] : node.routes()) {
            if (!node.down(target)) {
                continue;
            }
            if (route_comma) out << ',';
            route_comma = true;
            out << "{\"target\":";
            json_string(out, target.text());
            out << ",\"via\":" << entry.via << ",\"sequence\":" << +entry.sequence
                << ",\"expires\":";
            optional_number(out, entry.expires);
            out << '}';
        }
        out << "]}";
    }
}

void write_events(std::ostream& out, const rpl::Simulator& sim) {
    bool comma = false;
    for (const auto& event : sim.events()) {
        if (comma) out << ',';
        comma = true;
        out << "{\"id\":" << event.id << ",\"time\":" << event.time << ",\"kind\":";
        json_string(out, event.kind);
        out << ",\"node\":" << event.node << ",\"peer\":";
        optional_number(out, event.peer);
        out << ",\"text\":";
        json_string(out, event.text);
        out << ",\"bytes\":";
        json_string(out, event.bytes);
        out << ",\"source\":";
        json_string(out, event.source);
        out << ",\"destination\":";
        json_string(out, event.destination);
        out << '}';
    }
}

void write_probe(std::ostream& out, const std::optional<rpl::Probe>& probe) {
    if (!probe) {
        out << "null";
        return;
    }
    out << "{\"source\":" << probe->source << ",\"target\":" << probe->target
        << ",\"delivered\":" << (probe->delivered ? "true" : "false") << ",\"reason\":";
    json_string(out, probe->reason);
    out << ",\"path\":[";
    for (std::size_t index = 0; index < probe->path.size(); ++index) {
        if (index) out << ',';
        out << probe->path[index];
    }
    out << "]}";
}

void snapshot(std::ostream& out, const rpl::Simulator& sim) {
    out << "{\"scenario\":";
    json_string(out, sim.topology().key);
    out << ",\"title\":";
    json_string(out, sim.topology().title);
    out << ",\"time\":" << sim.now() << ",\"seed\":" << sim.seed() << ",\"mop\":"
        << static_cast<unsigned>(sim.profile().mode) << ",\"minHop\":"
        << sim.profile().config.min_hop_rank_increase << ",\"nodes\":[";
    write_nodes(out, sim);
    out << "],\"links\":[";
    for (std::size_t index = 0; index < sim.topology().links.size(); ++index) {
        const auto& link = sim.topology().links[index];
        if (index) out << ',';
        out << "{\"id\":" << index << ",\"a\":" << link.a << ",\"b\":" << link.b
            << ",\"cost\":" << link.cost << ",\"loss\":" << link.loss << ",\"delay\":"
            << link.delay << ",\"up\":" << (link.up ? "true" : "false") << '}';
    }
    out << "],\"events\":[";
    write_events(out, sim);
    const auto& stats = sim.stats();
    out << "],\"stats\":{\"dis\":" << stats.sent[0] << ",\"dio\":" << stats.sent[1]
        << ",\"dao\":" << stats.sent[2] << ",\"ack\":" << stats.sent[3]
        << ",\"dropped\":" << stats.drops << ",\"delivered\":" << stats.delivered
        << ",\"suppressed\":" << stats.suppressed << "},\"probe\":";
    write_probe(out, sim.last_probe());
    out << "}\n";
}

std::uint32_t number(std::string_view value,
                     std::uint32_t max = std::numeric_limits<std::uint32_t>::max()) {
    std::uint32_t parsed = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (error != std::errc{} || end != value.data() + value.size() || parsed > max) {
        throw std::invalid_argument("invalid command argument");
    }
    return parsed;
}

rpl::NodeId node_id(std::string_view value) {
    return static_cast<rpl::NodeId>(number(value, std::numeric_limits<rpl::NodeId>::max()));
}

void execute(std::unique_ptr<rpl::Simulator>& sim, const std::vector<std::string>& args) {
    const auto& command = args.front();
    const auto count = args.size();
    if (command == "state" && count == 1) return;
    if (command == "step" && count == 1) {
        sim->step_event();
    } else if (command == "run" && count == 2) {
        sim->run(number(args[1], 60000));
    } else if (command == "reset" && count == 4) {
        const auto mop = number(args[3], 2);
        if (mop != 0 && mop != 2) {
            throw std::invalid_argument("mode must be 0 or 2");
        }
        sim = std::make_unique<rpl::Simulator>(rpl::scenario(args[1]),
            rpl::lab_profile(static_cast<rpl::Mode>(mop)), number(args[2]));
    } else if (command == "link" && count == 5) {
        sim->set_link(number(args[1]), number(args[2], 1) != 0, number(args[3], 100),
                      number(args[4], 9));
    } else if (command == "repair" && count == 1) {
        sim->repair();
    } else if (command == "refresh" && count == 1) {
        sim->refresh();
    } else if (command == "probe" && count == 3) {
        sim->probe(node_id(args[1]), node_id(args[2]));
    } else if (command == "dis" && count == 3) {
        const auto peer = node_id(args[2]);
        sim->discover(node_id(args[1]), peer ? std::optional{peer} : std::nullopt);
    } else {
        throw std::invalid_argument("unknown command or argument count");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        const bool help = argc == 2 && std::string_view(argv[1]) == "--help";
        std::cout << "rpl_sim reads commands on stdin and writes one JSON response per line.\n"
                  << "Commands: state, step, run MS, reset SCENARIO SEED MOP, link ID UP LOSS COST,\n"
                  << "          repair, refresh, probe SOURCE TARGET, dis SOURCE PEER_OR_0, quit\n";
        return help ? 0 : 2;
    }
    auto sim = std::make_unique<rpl::Simulator>(rpl::scenario("diamond"),
                                     rpl::lab_profile(rpl::Mode::storing), 6550);
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        std::vector<std::string> args;
        for (std::string word; input >> word;) {
            args.push_back(std::move(word));
        }
        if (args.size() == 1 && args[0] == "quit") {
            break;
        }
        try {
            if (args.empty()) {
                throw std::invalid_argument("empty command");
            }
            execute(sim, args);
            snapshot(std::cout, *sim);
        } catch (const std::exception& error) {
            std::cout << "{\"error\":";
            json_string(std::cout, error.what());
            std::cout << "}\n";
        }
        std::cout << std::flush;
    }
}
