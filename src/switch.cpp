#include "lab/trace.hpp"
#include "net/packet_io.hpp"

#include <iostream>
#include <set>
#include <stdexcept>

using namespace lab::net;

int main(int argc, char** argv) {
    if (argc < 3 || std::string_view(argv[1]) == "--help") {
        std::cerr << "Usage: l2_switch IF:access:VID IF:trunk:VID[,VID...] [PORT...]\n";
        return argc >= 2 && std::string_view(argv[1]) == "--help" ? 0 : 2;
    }
    try {
        std::vector<std::string> names;
        std::vector<SwitchPort> config;
        std::set<std::string_view> used;
        for (int i = 1; i < argc; ++i) {
            const auto fields = split(argv[i], ':');
            if (fields.size() != 3 || fields[0].empty() ||
                (fields[1] != "access" && fields[1] != "trunk") || !used.insert(fields[0]).second) {
                throw std::invalid_argument("invalid or duplicate switch port: " + std::string(argv[i]));
            }
            SwitchPort port{fields[1] == "trunk", {}};
            for (const auto vlan : split(fields[2], ',')) {
                port.vlans.push_back(static_cast<std::uint16_t>(decimal(vlan, 4094)));
            }
            config.push_back(std::move(port));
            names.emplace_back(fields[0]);
        }
        const bool debug = lab::trace::enabled();
        Switch bridge(std::move(config), debug);
        std::vector<PacketPort> ports;
        for (const auto& name : names) {
            if (debug) {
                lab::trace::log("switch_port", " port=", ports.size(), " iface=", name);
            }
            ports.emplace_back(name);
        }
        std::cerr << "l2_switch ready ports=" << ports.size() << '\n';
        serve(ports, [&](std::size_t port, Frame frame, Clock::time_point now) {
            return bridge.ingest(port, std::move(frame), now);
        });
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "l2_switch: " << error.what() << '\n';
        return 1;
    }
}
