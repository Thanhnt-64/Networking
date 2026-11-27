#pragma once

#include "lab/linux_io.hpp"
#include "session.hpp"

#include <functional>

namespace lab::tunnel {

// The Linux event loop only requires a nonblocking packet-oriented FD
// per device. The executable supplies a factory that attaches real TUNs.
using DeviceFactory = std::function<Fd(const std::string&)>;

void run_tunnel(Config config, std::string path, const DeviceFactory& open_device);

}  // namespace lab::tunnel
