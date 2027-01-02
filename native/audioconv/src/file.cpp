#include "file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace audioconv {
namespace {

constexpr std::size_t kWriteBuffer = 256 * 1024;

std::string reason() { return std::strerror(errno); }

void write_fully(int fd, const std::uint8_t* data, std::size_t size, std::uint64_t offset) {
    while (size > 0) {
        const ssize_t n = ::pwrite(fd, data, size, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw ConvertError("cannot write the output file: " + reason());
        data += n;
        offset += static_cast<std::uint64_t>(n);
        size -= static_cast<std::size_t>(n);
    }
}

}  // namespace

InputFile::InputFile(const std::string& path) {
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) throw ConvertError("cannot open the input file: " + reason(), ExitCode::FileError);
    struct stat info {};
    if (::fstat(fd_, &info) != 0 || info.st_size < 0) {
        ::close(fd_);
        throw ConvertError("cannot read the input file's size: " + reason(), ExitCode::FileError);
    }
    size_ = static_cast<std::uint64_t>(info.st_size);
}

InputFile::~InputFile() { ::close(fd_); }

void InputFile::read(std::uint64_t offset, std::uint8_t* out, std::size_t size) const {
    if (offset > size_ || size > size_ - offset) throw ConvertError("the input file is cut short or damaged");
    while (size > 0) {
        const ssize_t n = ::pread(fd_, out, size, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw ConvertError("cannot read the input file: " + (n < 0 ? reason() : "it became shorter"));
        out += n;
        offset += static_cast<std::uint64_t>(n);
        size -= static_cast<std::size_t>(n);
    }
}

Bytes InputFile::read(std::uint64_t offset, std::size_t size) const {
    // Checked before the allocation: `size` can come from a damaged file.
    if (offset > size_ || size > size_ - offset) throw ConvertError("the input file is cut short or damaged");
    Bytes data(size);
    read(offset, data.data(), size);
    return data;
}

OutputFile::OutputFile(std::string path) : path_(std::move(path)), part_path_(path_ + ".part") {
    fd_ = ::open(part_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd_ < 0) throw ConvertError("cannot create the output file: " + reason());
    buffer_.reserve(kWriteBuffer);
}

OutputFile::~OutputFile() {
    if (fd_ < 0) return;
    ::close(fd_);
    ::unlink(part_path_.c_str());
}

void OutputFile::flush() {
    write_fully(fd_, buffer_.data(), buffer_.size(), position_ - buffer_.size());
    buffer_.clear();
}

void OutputFile::write(ByteView data) {
    if (buffer_.size() + data.size() > kWriteBuffer) flush();
    position_ += data.size();
    if (data.size() >= kWriteBuffer) {
        write_fully(fd_, data.data(), data.size(), position_ - data.size());
    } else {
        put_bytes(buffer_, data);
    }
}

void OutputFile::write_at(std::uint64_t offset, ByteView data) {
    flush();
    if (offset + data.size() > position_) throw ConvertError("internal error: write past the end of the output");
    write_fully(fd_, data.data(), data.size(), offset);
}

void OutputFile::commit() {
    flush();
    const int fd = fd_;
    fd_ = -1;
    const bool closed = ::close(fd) == 0;
    if (!closed || std::rename(part_path_.c_str(), path_.c_str()) != 0) {
        const std::string why = reason();
        ::unlink(part_path_.c_str());
        throw ConvertError("cannot finish the output file: " + why);
    }
}

ByteView Cursor::take(std::size_t size) {
    if (size > remaining()) throw ConvertError("damaged data: a structure ends too early");
    const ByteView out = data_.subspan(at_, size);
    at_ += size;
    return out;
}

std::uint64_t Cursor::uint(std::size_t bytes) {
    std::uint64_t value = 0;
    for (const std::uint8_t byte : take(bytes)) value = value << 8 | byte;
    return value;
}

void put_uint(Bytes& out, std::uint64_t value, std::size_t bytes) {
    for (std::size_t i = bytes; i-- > 0;) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void put_bytes(Bytes& out, ByteView data) { out.insert(out.end(), data.begin(), data.end()); }

void put_text(Bytes& out, std::string_view text) { out.insert(out.end(), text.begin(), text.end()); }

std::int64_t rescale(std::int64_t value, std::int64_t to, std::int64_t from) {
    return value / from * to + (value % from * to + from / 2) / from;
}

}  // namespace audioconv
