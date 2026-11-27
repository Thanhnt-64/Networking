#include "packet_io.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstring>
#include <stdexcept>
#include <system_error>

#include <arpa/inet.h>
#include <linux/if_arp.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lab::net {
namespace {

volatile std::sig_atomic_t stop = 0;

void stop_serving(int) {
    stop = 1;
}

[[noreturn]] void os_error(const std::string& operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

}  // namespace

PacketPort::PacketPort(const std::string& name) {
    if (name.empty() || name.size() >= IFNAMSIZ) {
        throw std::invalid_argument("invalid interface name: " + name);
    }
    fd_ = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (fd_ < 0) {
        os_error("AF_PACKET socket");
    }
    try {
        ifreq request{};
        std::copy(name.begin(), name.end(), request.ifr_name);
        if (ioctl(fd_, SIOCGIFINDEX, &request) < 0) {
            os_error("interface index " + name);
        }
        ifindex_ = request.ifr_ifindex;
        sockaddr_ll binding{};
        binding.sll_family = AF_PACKET;
        binding.sll_protocol = htons(ETH_P_ALL);
        binding.sll_ifindex = ifindex_;
        if (ioctl(fd_, SIOCGIFHWADDR, &request) < 0) {
            os_error("interface MAC " + name);
        }
        if (request.ifr_hwaddr.sa_family != ARPHRD_ETHER) {
            throw std::invalid_argument("interface must use Ethernet: " + name);
        }
        std::memcpy(mac_.data(), request.ifr_hwaddr.sa_data, mac_.size());
        if (ioctl(fd_, SIOCGIFMTU, &request) < 0) {
            os_error("interface MTU " + name);
        }
        mtu_ = static_cast<std::size_t>(request.ifr_mtu);
        if (bind(fd_, reinterpret_cast<const sockaddr*>(&binding), sizeof(binding)) < 0) {
            os_error("bind " + name);
        }
        const int on = 1;
        if (setsockopt(fd_, SOL_PACKET, PACKET_AUXDATA, &on, sizeof(on)) < 0) {
            os_error("PACKET_AUXDATA " + name);
        }
        if (setsockopt(fd_, SOL_PACKET, PACKET_IGNORE_OUTGOING, &on, sizeof(on)) < 0 && errno != ENOPROTOOPT) {
            os_error("PACKET_IGNORE_OUTGOING " + name);
        }
        packet_mreq membership{};
        membership.mr_ifindex = binding.sll_ifindex;
        membership.mr_type = PACKET_MR_PROMISC;
        if (setsockopt(fd_, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &membership, sizeof(membership)) < 0) {
            os_error("enable packet promiscuous membership " + name);
        }
    } catch (...) {
        close(fd_);
        throw;
    }
}

PacketPort::~PacketPort() {
    if (fd_ >= 0) {
        close(fd_);
    }
}

PacketPort::PacketPort(PacketPort&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)), ifindex_(other.ifindex_), mac_(other.mac_), mtu_(other.mtu_) {}

PacketPort& PacketPort::operator=(PacketPort&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            close(fd_);
        }
        fd_ = std::exchange(other.fd_, -1);
        ifindex_ = other.ifindex_;
        mac_ = other.mac_;
        mtu_ = other.mtu_;
    }
    return *this;
}

std::optional<Frame> PacketPort::read() const {
    std::array<std::uint8_t, 65536 + 18> buffer{};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(tpacket_auxdata))> control{};
    sockaddr_ll sender{};
    iovec io{buffer.data(), buffer.size()};
    msghdr message{};
    message.msg_name = &sender;
    message.msg_namelen = sizeof(sender);
    message.msg_iov = &io;
    message.msg_iovlen = 1;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    const auto length = recvmsg(fd_, &message, MSG_TRUNC);
    if (length < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return std::nullopt;
        }
        os_error("packet receive");
    }
    if (sender.sll_pkttype == PACKET_OUTGOING || (message.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) != 0 ||
        static_cast<std::size_t>(length) > buffer.size() || length < ETH_HLEN) {
        return std::nullopt;
    }
    Frame frame(buffer.begin(), buffer.begin() + length);
    for (auto* entry = CMSG_FIRSTHDR(&message); entry != nullptr; entry = CMSG_NXTHDR(&message, entry)) {
        if (entry->cmsg_level != SOL_PACKET || entry->cmsg_type != PACKET_AUXDATA ||
            entry->cmsg_len < CMSG_LEN(sizeof(tpacket_auxdata))) {
            continue;
        }
        tpacket_auxdata aux{};
        std::memcpy(&aux, CMSG_DATA(entry), sizeof(aux));
        if ((aux.tp_status & TP_STATUS_VLAN_VALID) != 0) {
            const auto type = (aux.tp_status & TP_STATUS_VLAN_TPID_VALID) != 0 ? aux.tp_vlan_tpid : ETH_P_8021Q;
            return insert_vlan_tag(frame, static_cast<std::uint16_t>(type), aux.tp_vlan_tci);
        }
        break;
    }
    return frame;
}

void PacketPort::send(const Frame& frame) const {
    if (frame.size() < ETH_HLEN) {
        throw std::invalid_argument("truncated Ethernet transmit frame");
    }
    const auto type_or_length = read16(frame, 12);
    sockaddr_ll destination{};
    destination.sll_family = AF_PACKET;
    destination.sll_ifindex = ifindex_;
    destination.sll_protocol = htons(type_or_length >= ETH_P_802_3_MIN ? type_or_length : ETH_P_802_2);
    const auto length = sendto(fd_, frame.data(), frame.size(), 0,
                               reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
    if (length < 0) {
        if (errno == EAGAIN || errno == ENOBUFS || errno == EINTR) {
            return;
        }
        os_error("packet transmit");
    }
    if (static_cast<std::size_t>(length) != frame.size()) {
        throw std::runtime_error("incomplete packet transmit");
    }
}

void serve(const std::vector<PacketPort>& ports, const Ingress& ingest, const Tick& tick) {
    std::signal(SIGTERM, stop_serving);
    std::signal(SIGINT, stop_serving);
    std::vector<pollfd> ready;
    for (const auto& port : ports) {
        ready.push_back({port.fd(), POLLIN, 0});
    }
    const auto transmit = [&](const std::vector<Transmission>& output) {
        for (const auto& item : output) {
            ports.at(item.port).send(item.frame);
        }
    };
    while (stop == 0) {
        if (poll(ready.data(), ready.size(), 100) < 0) {
            if (errno == EINTR) {
                continue;
            }
            os_error("poll packet sockets");
        }
        const auto now = Clock::now();
        if (tick) {
            transmit(tick(now));
        }
        for (std::size_t index = 0; index < ports.size(); ++index) {
            if ((ready[index].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                throw std::runtime_error("packet socket unavailable at port " + std::to_string(index));
            }
            if ((ready[index].revents & POLLIN) != 0) {
                if (auto frame = ports[index].read()) {
                    transmit(ingest(index, std::move(*frame), now));
                }
            }
        }
    }
}

std::vector<std::string_view> split(std::string_view input, char delimiter) {
    std::vector<std::string_view> output;
    while (true) {
        const auto position = input.find(delimiter);
        output.push_back(input.substr(0, position));
        if (position == std::string_view::npos) {
            return output;
        }
        input.remove_prefix(position + 1);
    }
}

unsigned decimal(std::string_view input, unsigned max) {
    unsigned result = 0;
    const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), result);
    if (error != std::errc() || end != input.data() + input.size() || result > max) {
        throw std::invalid_argument("invalid number: " + std::string(input));
    }
    return result;
}

std::uint32_t address(std::string_view input) {
    in_addr parsed{};
    const std::string value(input);
    if (inet_pton(AF_INET, value.c_str(), &parsed) != 1) {
        throw std::invalid_argument("invalid IPv4 address: " + value);
    }
    return ntohl(parsed.s_addr);
}

std::pair<std::uint32_t, unsigned> cidr(std::string_view input) {
    const auto fields = split(input, '/');
    if (fields.size() != 2) {
        throw std::invalid_argument("expected address/prefix: " + std::string(input));
    }
    return {address(fields[0]), decimal(fields[1], 32)};
}

}  // namespace lab::net
