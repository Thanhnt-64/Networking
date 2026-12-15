#include "lab/trace.hpp"
#include "net/packet_io.hpp"

#include <iostream>
#include <map>
#include <stdexcept>

using namespace lab::net;

int main(int argc, char** argv) {
    if (argc < 3 || std::string_view(argv[1]) == "--help") {
        std::cerr << "Usage: ipv4_router IF:IP/CIDR IF:IP/CIDR [PORT...] "
                     "[--route NETWORK/CIDR:IF[:NEXT_HOP]]...\n";
        return argc >= 2 && std::string_view(argv[1]) == "--help" ? 0 : 2;
    }
    try {
        const bool debug = lab::trace::enabled();
        std::vector<PacketPort> ports;
        std::vector<RouterPort> config;
        std::map<std::string_view, std::size_t> indexes;
        std::vector<std::string_view> route_arguments;
        for (int i = 1; i < argc; ++i) {
            if (std::string_view(argv[i]) == "--route") {
                if (++i >= argc) {
                    throw std::invalid_argument("--route requires a value");
                }
                route_arguments.emplace_back(argv[i]);
                continue;
            }
            const auto fields = split(argv[i], ':');
            if (fields.size() != 2 || fields[0].empty() || !indexes.emplace(fields[0], ports.size()).second) {
                throw std::invalid_argument("invalid or duplicate router port: " + std::string(argv[i]));
            }
            const auto [ip, prefix] = cidr(fields[1]);
            if (debug) {
                lab::trace::log("router_port", " port=", ports.size(), " iface=", fields[0],
                                " ip=", lab::trace::Address{ip}, '/', prefix);
            }
            ports.emplace_back(std::string(fields[0]));
            config.push_back({ports.back().mac(), ip, prefix, ports.back().mtu()});
        }
        std::vector<Route> routes;
        for (const auto argument : route_arguments) {
            const auto fields = split(argument, ':');
            if ((fields.size() != 2 && fields.size() != 3) || !indexes.contains(fields[1])) {
                throw std::invalid_argument("invalid route: " + std::string(argument));
            }
            const auto [network, prefix] = cidr(fields[0]);
            const auto hop = fields.size() == 3 ? std::optional{address(fields[2])} : std::nullopt;
            routes.push_back({network, prefix, indexes.at(fields[1]), hop});
        }
        Router router(std::move(config), std::move(routes), debug);
        std::cerr << "ipv4_router ready ports=" << ports.size() << '\n';
        serve(ports, [&](std::size_t port, Frame frame, Clock::time_point now) {
            return router.ingest(port, std::move(frame), now);
        }, [&](Clock::time_point now) {
            return router.tick(now);
        });
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ipv4_router: " << error.what() << '\n';
        return 1;
    }
}
