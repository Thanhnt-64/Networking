#pragma once

#include "ssh_transport.hpp"

namespace lab::file_transfer {

void serve_ssh(int client, int stop_fd, EVP_PKEY* host_key, std::string_view user,
               const PeerKey& authorized, int export_directory);

}  // namespace lab::file_transfer
