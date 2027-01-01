// audioconv: MD5 (RFC 1321). FLAC files carry it so that decoders can prove the audio is unchanged.
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace audioconv {

class Md5 {
public:
    void update(std::span<const std::uint8_t> data);
    std::array<std::uint8_t, 16> finish();

private:
    void block(const std::uint8_t* data);

    std::array<std::uint32_t, 4> state_ = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
    std::array<std::uint8_t, 64> buffer_{};
    std::uint64_t size_ = 0;
};

}  // namespace audioconv
