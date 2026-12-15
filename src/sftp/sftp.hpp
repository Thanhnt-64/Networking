#pragma once

#include "wire.hpp"
#include "lab/linux_io.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace lab::file_transfer {

inline constexpr std::uint32_t max_sftp_message = 128 * 1024;

class StagedUpload;

// One SFTP v3 subsystem. Messages exclude the leading length. Responses
// returned by handle() include it. The caller keeps the export fd open.
class Sftp {
public:
    explicit Sftp(int export_directory);
    ~Sftp();

    Bytes handle(std::span<const std::uint8_t> message);

private:
    struct Handle {
        std::optional<Fd> reader;
        std::unique_ptr<StagedUpload> upload;
        std::string target;
        std::vector<std::string> names;
        std::size_t listed = 0;
        bool directory = false;
    };

    Bytes dispatch(std::uint8_t type, std::uint32_t id, Reader& fields);
    Bytes add_handle(std::uint32_t request, Handle handle);
    Handle& find_handle(std::uint32_t handle);
    Bytes close_handle(std::uint32_t request, std::uint32_t handle);
    Bytes list_directory(std::uint32_t request, Handle& handle);

    int root_;
    bool initialized_ = false;
    std::uint32_t next_handle_ = 0;
    std::map<std::uint32_t, Handle> handles_;
};

}  // namespace lab::file_transfer
