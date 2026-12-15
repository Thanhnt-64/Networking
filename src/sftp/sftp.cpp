#include "sftp.hpp"
#include "ssh_crypto.hpp"

#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>

namespace lab::file_transfer {
namespace {

constexpr std::uint64_t file_limit = 8 * 1024 * 1024;
constexpr std::uint32_t read_limit = max_sftp_message - 9;  // DATA type, request ID and string length
constexpr std::size_t handle_limit = 16;
constexpr std::size_t directory_limit = 512;

enum Type : std::uint8_t {
    init = 1, version = 2, open_file = 3, close_file = 4, read_file = 5, write_file = 6,
    lstat = 7, fstat = 8, opendir = 11, readdir = 12, realpath = 16, stat = 17,
    status = 101, handle = 102, data = 103, name = 104, attrs = 105,
};

enum Status : std::uint32_t {
    ok = 0, eof = 1, no_such_file = 2, permission_denied = 3, failure = 4,
    bad_message = 5, unsupported = 8,
};

class FileError : public std::runtime_error {
public:
    FileError(Status status, const char* message) : std::runtime_error(message), status(status) {}
    Status status;
};

bool simple_name(std::string_view value) {
    return !value.empty() && value.size() <= 128 && value.front() != '.' &&
           std::ranges::all_of(value, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
           });
}

std::string export_path(std::string_view path) {
    // The export has one directory level. An empty result is its root.
    if (path.empty() || path == "." || path == "./" || path == "/") {
        return {};
    }
    if (path.starts_with("./")) {
        path.remove_prefix(2);
    } else if (path.starts_with('/')) {
        path.remove_prefix(1);
    }
    if (!simple_name(path)) {
        throw FileError(permission_denied, "path must be a simple name inside the export");
    }
    return std::string(path);
}

Bytes frame(const Writer& message) {
    Writer result;
    result.u32(static_cast<std::uint32_t>(message.bytes.size())).raw(message.bytes);
    return std::move(result.bytes);
}

Bytes reply_status(std::uint32_t id, Status code, std::string_view message) {
    Writer result;
    result.u8(status).u32(id).u32(code).text(message).text("");
    return frame(result);
}

void put_attributes(Writer& result, const struct ::stat& info) {
    constexpr std::uint32_t size_and_permissions = 0x01 | 0x04;
    result.u32(size_and_permissions).u64(static_cast<std::uint64_t>(info.st_size))
          .u32(static_cast<std::uint32_t>(info.st_mode));
}

void read_attributes(Reader& fields) {
    const auto flags = fields.u32();
    constexpr std::uint32_t defined = 0x8000000f;
    if (flags & ~defined) {
        throw FileError(bad_message, "unknown SFTP v3 attribute flags");
    }
    if (flags & 0x01) (void)fields.u64();                    // size
    if (flags & 0x02) { (void)fields.u32(); (void)fields.u32(); }  // uid, gid
    if (flags & 0x04) (void)fields.u32();                    // permissions
    if (flags & 0x08) { (void)fields.u32(); (void)fields.u32(); }  // atime, mtime
    if (flags & 0x80000000) {
        const auto count = fields.u32();
        for (std::uint32_t index = 0; index < count; ++index) {
            (void)fields.blob();
            (void)fields.blob();
        }
    }
}

std::uint32_t read_handle(Reader& fields) {
    const auto blob = fields.blob();
    if (blob.size() != 4) {
        throw FileError(failure, "invalid handle");
    }
    return read_u32(blob);
}

struct ::stat file_info(int root, const std::string& path) {
    struct ::stat info{};
    const auto result = path.empty() ? ::fstat(root, &info) :
                        ::fstatat(root, path.c_str(), &info, AT_SYMLINK_NOFOLLOW);
    if (result < 0) {
        lab::throw_errno("stat export entry");
    }
    if (!path.empty() && !S_ISREG(info.st_mode)) {
        throw FileError(permission_denied, "only regular files are exported");
    }
    return info;
}

struct ::stat fd_info(int fd) {
    struct ::stat info{};
    if (::fstat(fd, &info) < 0) {
        lab::throw_errno("fstat open file");
    }
    return info;
}

std::vector<std::string> directory_names(int root) {
    const int dir_fd = ::openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd < 0) {
        lab::throw_errno("open export directory");
    }
    DIR* raw = ::fdopendir(dir_fd);
    if (!raw) {
        const int error = errno;
        ::close(dir_fd);
        throw std::system_error(error, std::generic_category(), "fdopendir");
    }
    const auto close = [](DIR* dir) { ::closedir(dir); };
    const std::unique_ptr<DIR, decltype(close)> directory{raw, close};
    std::vector<std::string> names;
    for (;;) {
        errno = 0;
        const auto* entry = ::readdir(directory.get());
        if (!entry) {
            if (errno != 0) {
                lab::throw_errno("read export directory");
            }
            break;
        }
        struct ::stat info{};
        if (!simple_name(entry->d_name) ||
            ::fstatat(root, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISREG(info.st_mode)) {
            continue;
        }
        if (names.size() >= directory_limit) {
            throw FileError(failure, "export directory exceeds 512 entries");
        }
        names.emplace_back(entry->d_name);
    }
    std::ranges::sort(names);
    return names;
}

Status file_status(const std::system_error& error) {
    switch (error.code().value()) {
    case ENOENT: return no_such_file;
    case EACCES:
    case EPERM:
    case ELOOP:
    case EEXIST: return permission_denied;
    default: return failure;
    }
}

}  // namespace

class StagedUpload {
public:
    explicit StagedUpload(int root)
        : root_(root), name_(temporary_name()),
          file_(::openat(root_, name_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600),
                "create temporary upload") {}

    ~StagedUpload() { ::unlinkat(root_, name_.c_str(), 0); }

    int fd() const { return file_.get(); }

    void write(std::uint64_t offset, std::span<const std::uint8_t> bytes) {
        if (failed_ || offset > file_limit || bytes.size() > file_limit - offset) {
            failed_ = true;
            throw FileError(failure, "upload exceeds 8 MiB or a write already failed");
        }
        while (!bytes.empty()) {
            const auto count = ::pwrite(file_.get(), bytes.data(), bytes.size(), static_cast<off_t>(offset));
            if (count < 0) {
                failed_ = true;
                lab::throw_errno("write upload");
            }
            if (count == 0) {
                failed_ = true;
                throw FileError(failure, "upload write made no progress");
            }
            bytes = bytes.subspan(static_cast<std::size_t>(count));
            offset += static_cast<std::uint64_t>(count);
        }
    }

    void publish(const std::string& target) const {
        if (failed_) {
            throw FileError(failure, "upload discarded after failed write");
        }
        if (::fsync(file_.get()) < 0) {
            lab::throw_errno("flush upload");
        }
        // A hard link makes the complete file visible atomically and fails
        // if the target already exists. Both names are in the export dir.
        if (::linkat(root_, name_.c_str(), root_, target.c_str(), 0) < 0) {
            lab::throw_errno("publish upload");
        }
    }

private:
    static std::string temporary_name() {
        constexpr std::string_view hex = "0123456789abcdef";
        std::array<std::uint8_t, 12> random{};
        fill_random(random);
        std::string result = ".sftp-";
        for (const auto byte : random) {
            result.push_back(hex[byte >> 4]);
            result.push_back(hex[byte & 0x0f]);
        }
        return result;
    }

    int root_;
    std::string name_;
    Fd file_;
    bool failed_ = false;
};

Sftp::Sftp(int export_directory) : root_(export_directory) {}
Sftp::~Sftp() = default;

Bytes Sftp::handle(std::span<const std::uint8_t> message) {
    Reader fields(message);
    const auto type = fields.u8();
    if (!initialized_) {
        if (type != init || fields.u32() < 3) {
            throw std::runtime_error("expected SFTP INIT with support for version 3");
        }
        while (!fields.empty()) {
            (void)fields.blob();
            (void)fields.blob();
        }
        initialized_ = true;
        Writer result;
        result.u8(version).u32(3);
        return frame(result);
    }

    const auto id = fields.u32();
    try {
        return dispatch(type, id, fields);
    } catch (const FileError& error) {
        return reply_status(id, error.status, error.what());
    } catch (const std::system_error& error) {
        return reply_status(id, file_status(error), "export filesystem operation failed");
    } catch (const std::runtime_error&) {
        return reply_status(id, bad_message, "invalid request fields");
    }
}

Bytes Sftp::add_handle(std::uint32_t request, Handle entry) {
    if (handles_.size() >= handle_limit) {
        throw FileError(failure, "too many open handles");
    }
    const auto number = ++next_handle_;
    handles_.emplace(number, std::move(entry));
    Writer opaque;
    opaque.u32(number);
    Writer result;
    result.u8(Type::handle).u32(request).blob(opaque.bytes);
    return frame(result);
}

Sftp::Handle& Sftp::find_handle(std::uint32_t handle) {
    const auto found = handles_.find(handle);
    if (found == handles_.end()) {
        throw FileError(failure, "unknown handle");
    }
    return found->second;
}

Bytes Sftp::close_handle(std::uint32_t request, std::uint32_t number) {
    (void)find_handle(number);
    auto entry = handles_.extract(number);
    if (entry.mapped().upload) {
        const auto bytes = fd_info(entry.mapped().upload->fd()).st_size;
        entry.mapped().upload->publish(entry.mapped().target);
        std::cerr << "sftp_upload_closed bytes=" << bytes << '\n';
    }
    return reply_status(request, ok, "");
}

Bytes Sftp::list_directory(std::uint32_t request, Handle& entry) {
    if (!entry.directory) {
        throw FileError(failure, "not a directory handle");
    }
    Writer entries;
    std::uint32_t count = 0;
    while (entry.listed < entry.names.size() && count < 16) {
        const auto& filename = entry.names[entry.listed++];
        struct ::stat info{};
        if (::fstatat(root_, filename.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0 ||
            !S_ISREG(info.st_mode)) {
            continue;
        }
        entries.text(filename).text(filename);
        put_attributes(entries, info);
        ++count;
    }
    if (count == 0) {
        return reply_status(request, eof, "");
    }
    Writer result;
    result.u8(name).u32(request).u32(count).raw(entries.bytes);
    return frame(result);
}

Bytes Sftp::dispatch(std::uint8_t type, std::uint32_t id, Reader& fields) {
    switch (type) {
    case realpath: {
        const auto path = "/" + export_path(fields.text());
        fields.finish();
        Writer result;
        result.u8(name).u32(id).u32(1).text(path).text(path).u32(0);
        return frame(result);
    }
    case lstat:
    case stat: {
        const auto path = export_path(fields.text());
        fields.finish();
        Writer result;
        result.u8(attrs).u32(id);
        put_attributes(result, file_info(root_, path));
        return frame(result);
    }
    case fstat: {
        const auto& entry = find_handle(read_handle(fields));
        fields.finish();
        const auto fd = entry.directory ? root_ : (entry.upload ? entry.upload->fd() : entry.reader->get());
        Writer result;
        result.u8(attrs).u32(id);
        put_attributes(result, fd_info(fd));
        return frame(result);
    }
    case open_file: {
        constexpr std::uint32_t read = 0x01;
        constexpr std::uint32_t create_for_write = 0x02 | 0x08 | 0x10;
        constexpr std::uint32_t exclusive = 0x20;
        const auto path = export_path(fields.text());
        const auto flags = fields.u32();
        read_attributes(fields);
        fields.finish();
        if (path.empty()) {
            throw FileError(permission_denied, "OPEN needs a regular file name");
        }
        Handle entry;
        if (flags == read) {
            (void)file_info(root_, path);
            entry.reader.emplace(::openat(root_, path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC),
                                 "open exported file");
            const auto info = fd_info(entry.reader->get());
            if (!S_ISREG(info.st_mode) || static_cast<std::uint64_t>(info.st_size) > file_limit) {
                throw FileError(permission_denied, "file is not regular or exceeds 8 MiB");
            }
        } else if ((flags & ~exclusive) == create_for_write) {
            struct ::stat existing{};
            if (::fstatat(root_, path.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0) {
                throw FileError(permission_denied, "uploads require a new file name");
            }
            if (errno != ENOENT) {
                lab::throw_errno("check upload target");
            }
            entry.target = path;
            entry.upload = std::make_unique<StagedUpload>(root_);
        } else {
            throw FileError(unsupported, "OPEN supports read or creating a new upload");
        }
        return add_handle(id, std::move(entry));
    }
    case opendir: {
        const auto path = export_path(fields.text());
        fields.finish();
        if (!path.empty()) {
            throw FileError(permission_denied, "only the export directory can be listed");
        }
        Handle entry;
        entry.directory = true;
        entry.names = directory_names(root_);
        return add_handle(id, std::move(entry));
    }
    case readdir: {
        auto& entry = find_handle(read_handle(fields));
        fields.finish();
        return list_directory(id, entry);
    }
    case read_file: {
        auto& entry = find_handle(read_handle(fields));
        const auto offset = fields.u64();
        const auto length = fields.u32();
        fields.finish();
        if (!entry.reader) {
            throw FileError(permission_denied, "handle is not open for reading");
        }
        if (length > read_limit) {
            throw FileError(failure, "read exceeds SFTP packet limit");
        }
        if (offset >= file_limit && length != 0) {
            return reply_status(id, eof, "");
        }
        const auto available = file_limit - std::min(offset, file_limit);
        Bytes bytes(static_cast<std::size_t>(std::min<std::uint64_t>(length, available)));
        std::size_t read = 0;
        while (read < bytes.size()) {
            const auto count = ::pread(entry.reader->get(), bytes.data() + read, bytes.size() - read,
                                       static_cast<off_t>(offset + read));
            if (count < 0) {
                lab::throw_errno("read exported file");
            }
            if (count == 0) {
                break;
            }
            read += static_cast<std::size_t>(count);
        }
        if (read == 0 && length != 0) {
            return reply_status(id, eof, "");
        }
        Writer result;
        result.u8(data).u32(id).blob(std::span{bytes}.first(read));
        return frame(result);
    }
    case write_file: {
        auto& entry = find_handle(read_handle(fields));
        const auto offset = fields.u64();
        const auto bytes = fields.blob();
        fields.finish();
        if (!entry.upload) {
            throw FileError(permission_denied, "handle is not open for writing");
        }
        entry.upload->write(offset, bytes);
        return reply_status(id, ok, "");
    }
    case close_file: {
        const auto number = read_handle(fields);
        fields.finish();
        return close_handle(id, number);
    }
    default:
        return reply_status(id, unsupported, "operation outside the lab SFTP profile");
    }
}

}  // namespace lab::file_transfer
