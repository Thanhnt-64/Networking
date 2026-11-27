#include "tunnel/reactor.hpp"

#include <iostream>

int main(int argc, char** argv) try {
    if (argc != 4) {
        return 2;
    }
    const auto config = lab::tunnel::load_config(argv[1]);
    lab::tunnel::run_tunnel(config, argv[1], [&](const std::string& device) {
        const auto argument = device == "tun-rover" ? argv[2] : argv[3];
        return lab::Fd{static_cast<int>(lab::positive_number(argument, 65535, "test descriptor")),
                       "test device"};
    });
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
