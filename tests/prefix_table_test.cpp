#include "net/prefix_table.hpp"

#include <iostream>
#include <random>
#include <stdexcept>

namespace {

struct Route {
    std::uint32_t address;
    unsigned prefix;
    unsigned id;
};

std::uint32_t mask(unsigned prefix) {
    return prefix == 0 ? 0 : UINT32_MAX << (32 - prefix);
}

void check_against_linear_scan() {
    lab::net::Ipv4PrefixTable<unsigned> table;
    if (table.lookup(0)) {
        throw std::runtime_error("empty trie has a route");
    }

    std::mt19937 random{0xa4fb318};
    std::vector<Route> routes{{0, 0, 0}, {0x0a000000, 8, 1},
                             {0x0a170000, 16, 2}, {0x0a170002, 32, 3}};
    for (unsigned index = 4; index < 4096; ++index) {
        const auto prefix = static_cast<unsigned>(random() % 25 + 8);
        const auto address = static_cast<std::uint32_t>(random()) & mask(prefix);
        routes.push_back({address, prefix, index});
    }
    for (const auto& route : routes) {
        table.insert(route.address, route.prefix, route.id);
    }
    if (table.insert(0x0a170002, 32, 9999) || *table.lookup(0x0a170002) != 3) {
        throw std::runtime_error("equal prefixes must keep the first route");
    }

    // Query exact routes as well as random destinations. Compare with the v1
    // lookup semantics, including /0 fallback and first-match tie breaking.
    for (unsigned index = 0; index < 8192; ++index) {
        const auto destination = index < routes.size() ?
            routes[index].address : static_cast<std::uint32_t>(random());
        const Route* expected = nullptr;
        for (const auto& route : routes) {
            if ((destination & mask(route.prefix)) == route.address &&
                (!expected || route.prefix > expected->prefix)) {
                expected = &route;
            }
        }
        const auto* match = table.lookup(destination);
        if (!match || !expected || *match != expected->id) {
            throw std::runtime_error("radix longest-prefix selection differs from linear scan");
        }
    }
}

}  // namespace

int main() try {
    check_against_linear_scan();
    std::cout << "radix trie passed 8192 differential lookups\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
