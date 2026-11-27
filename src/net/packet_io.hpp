#pragma once

#include "dataplane.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lab::net {

class PacketPort {
public:
    explicit PacketPort(const std::string& name);
    ~PacketPort();
    PacketPort(PacketPort&& other) noexcept;
    PacketPort& operator=(PacketPort&& other) noexcept;
    PacketPort(const PacketPort&) = delete;
    PacketPort& operator=(const PacketPort&) = delete;

    int fd() const { return fd_; }
    const Mac& mac() const { return mac_; }
    std::size_t mtu() const { return mtu_; }
    std::optional<Frame> read() const;
    void send(const Frame& frame) const;

private:
    int fd_ = -1;
    int ifindex_ = 0;
    Mac mac_{};
    std::size_t mtu_ = 0;
};

using Ingress = std::function<std::vector<Transmission>(std::size_t, Frame, Clock::time_point)>;
using Tick = std::function<std::vector<Transmission>(Clock::time_point)>;
void serve(const std::vector<PacketPort>& ports, const Ingress& ingest, const Tick& tick = {});
std::vector<std::string_view> split(std::string_view value, char delimiter);
unsigned decimal(std::string_view input, unsigned max);
std::uint32_t address(std::string_view input);
std::pair<std::uint32_t, unsigned> cidr(std::string_view input);

}  // namespace lab::net
