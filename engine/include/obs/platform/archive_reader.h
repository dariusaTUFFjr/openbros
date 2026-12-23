// Reads the installed game files, which do not change while the game runs. The game opens an archive
// again for every file it takes out of it and seeks around in it: here a file is opened once, a seek
// only moves a number, and small reads come from a buffer.

#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace obs::platform {

class SharedFile {
public:
    // Null if `path` is not a file that can be read.
    [[nodiscard]] static std::shared_ptr<const SharedFile> open(const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return nullptr;
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            ::close(fd);
            return nullptr;
        }
        return std::shared_ptr<const SharedFile>(new SharedFile(fd, static_cast<std::uint64_t>(st.st_size)));
    }

    ~SharedFile() { ::close(fd_); }
    SharedFile(const SharedFile&) = delete;
    SharedFile& operator=(const SharedFile&) = delete;

    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }

    [[nodiscard]] std::size_t read_at(void* dst, std::size_t n, std::uint64_t pos) const {
        std::size_t done = 0U;
        while (done < n) {
            const ssize_t got = ::pread(fd_, static_cast<char*>(dst) + done, n - done, static_cast<off_t>(pos + done));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            done += static_cast<std::size_t>(got);
        }
        return done;
    }

private:
    SharedFile(int fd, std::uint64_t size) : fd_(fd), size_(size) {}

    int fd_;
    std::uint64_t size_;
};

// One open handle: its own position and buffer. Not thread-safe.
class ArchiveReader {
public:
    explicit ArchiveReader(std::shared_ptr<const SharedFile> file) : file_(std::move(file)) {}

    [[nodiscard]] std::uint64_t size() const noexcept { return file_->size(); }
    [[nodiscard]] std::uint64_t position() const noexcept { return pos_; }

    // Like `fseek`: the end of the file may be passed, its start may not.
    [[nodiscard]] bool seek(std::int64_t offset, int origin) noexcept {
        const std::uint64_t from = origin == SEEK_CUR ? pos_ : (origin == SEEK_END ? file_->size() : 0U);
        const std::int64_t to = static_cast<std::int64_t>(from) + offset;
        if (to < 0) return false;
        pos_ = static_cast<std::uint64_t>(to);
        return true;
    }

    [[nodiscard]] std::size_t read(void* dst, std::size_t n) {
        std::size_t done = 0U;
        while (done < n) {
            if (pos_ >= buffer_pos_ && pos_ < buffer_pos_ + buffered_) {
                const std::size_t at = static_cast<std::size_t>(pos_ - buffer_pos_);
                const std::size_t part = std::min(n - done, buffered_ - at);
                std::memcpy(static_cast<char*>(dst) + done, buffer_.data() + at, part);
                done += part;
                pos_ += part;
                continue;
            }
            if (n - done >= kBuffer) {
                const std::size_t got = file_->read_at(static_cast<char*>(dst) + done, n - done, pos_);
                pos_ += got;
                return done + got;
            }
            if (buffer_.empty()) buffer_.resize(kBuffer);
            buffer_pos_ = pos_;
            buffered_ = file_->read_at(buffer_.data(), kBuffer, pos_);
            if (buffered_ == 0U) break;
        }
        return done;
    }

private:
    static constexpr std::size_t kBuffer = 16U * 1024U;

    std::shared_ptr<const SharedFile> file_;
    std::uint64_t pos_ = 0U;
    std::vector<char> buffer_;
    std::uint64_t buffer_pos_ = 0U;
    std::size_t buffered_ = 0U;
};

}  // namespace obs::platform
