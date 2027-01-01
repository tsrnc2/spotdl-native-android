// audioconv: files, big-endian helpers and the error type of the converters.
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "pipeline.hpp"

namespace audioconv {

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::span<const std::uint8_t>;

// Thrown by the readers, writers and codecs; the pipeline turns it into a PipelineResult.
class ConvertError : public std::runtime_error {
public:
    explicit ConvertError(const std::string& message, ExitCode code = ExitCode::ConversionFailed)
        : std::runtime_error(message), code_(code) {}
    ExitCode code() const { return code_; }

private:
    ExitCode code_;
};

class InputFile {
public:
    explicit InputFile(const std::string& path);
    ~InputFile();
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;

    std::uint64_t size() const { return size_; }
    // Reads exactly `size` bytes at `offset`; throws when the file is shorter.
    void read(std::uint64_t offset, std::uint8_t* out, std::size_t size) const;
    Bytes read(std::uint64_t offset, std::size_t size) const;

private:
    int fd_ = -1;
    std::uint64_t size_ = 0;
};

// Writes a part file and renames it to OUTPUT on commit(), so OUTPUT is never
// a half-written file. Without commit() the part file is removed. It is called
// OUTPUT.part, or audioconv-HASH.part when OUTPUT's name leaves no room for that.
class OutputFile {
public:
    explicit OutputFile(std::string path);
    ~OutputFile();
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;

    void write(ByteView data);
    void write_at(std::uint64_t offset, ByteView data);
    std::uint64_t position() const { return position_; }
    void commit();

private:
    void flush();

    std::string path_;
    std::string part_path_;
    int fd_ = -1;
    std::uint64_t position_ = 0;  // including buffered bytes
    Bytes buffer_;
};

// Bounds-checked big-endian cursor over bytes from a file.
class Cursor {
public:
    explicit Cursor(ByteView data) : data_(data) {}
    std::size_t remaining() const { return data_.size() - at_; }
    ByteView take(std::size_t size);
    void skip(std::size_t size) { take(size); }
    std::uint8_t u8() { return take(1)[0]; }
    std::uint16_t u16() { return static_cast<std::uint16_t>(uint(2)); }
    std::uint32_t u32() { return static_cast<std::uint32_t>(uint(4)); }
    std::uint64_t u64() { return uint(8); }
    std::uint64_t uint(std::size_t bytes);

private:
    ByteView data_;
    std::size_t at_ = 0;
};

void put_uint(Bytes& out, std::uint64_t value, std::size_t bytes);
inline void put_u8(Bytes& out, std::uint64_t v) { put_uint(out, v, 1); }
inline void put_u16(Bytes& out, std::uint64_t v) { put_uint(out, v, 2); }
inline void put_u32(Bytes& out, std::uint64_t v) { put_uint(out, v, 4); }
inline void put_u64(Bytes& out, std::uint64_t v) { put_uint(out, v, 8); }
void put_le(Bytes& out, std::uint64_t value, std::size_t bytes);  // little-endian
void put_bytes(Bytes& out, ByteView data);
void put_text(Bytes& out, std::string_view text);

// value * to / from, rounded to nearest, without calculating value * to. All arguments >= 0, from > 0.
// The result and from * to must fit 63 bits; check_claimed_length() sees to that for input files.
std::int64_t rescale(std::int64_t value, std::int64_t to, std::int64_t from);

}  // namespace audioconv
