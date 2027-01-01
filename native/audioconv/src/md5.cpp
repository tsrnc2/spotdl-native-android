#include "md5.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace audioconv {
namespace {

// floor(2^32 * |sin(i + 1)|), exact in double precision.
const std::array<std::uint32_t, 64> kSines = [] {
    std::array<std::uint32_t, 64> table{};
    for (std::size_t i = 0; i < 64; ++i) {
        table[i] = static_cast<std::uint32_t>(std::floor(std::fabs(std::sin(static_cast<double>(i + 1))) * 4294967296.0));
    }
    return table;
}();
constexpr int kShifts[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};

}  // namespace

void Md5::update(std::span<const std::uint8_t> data) {
    std::size_t used = size_ % 64;
    size_ += data.size();
    while (!data.empty()) {
        if (used == 0 && data.size() >= 64) {
            block(data.data());
            data = data.subspan(64);
            continue;
        }
        const std::size_t count = std::min(data.size(), 64 - used);
        std::copy_n(data.begin(), count, buffer_.begin() + static_cast<std::ptrdiff_t>(used));
        data = data.subspan(count);
        used = (used + count) % 64;
        if (used == 0) block(buffer_.data());
    }
}

std::array<std::uint8_t, 16> Md5::finish() {
    const std::uint64_t bits = size_ * 8;
    std::array<std::uint8_t, 72> tail{0x80};
    const std::size_t zeros = (119 - size_ % 64) % 64;  // 0x80 and zeros up to 8 bytes before a block ends
    for (std::size_t i = 0; i < 8; ++i) tail[1 + zeros + i] = static_cast<std::uint8_t>(bits >> (8 * i));
    update(std::span(tail).first(1 + zeros + 8));
    std::array<std::uint8_t, 16> digest{};
    for (std::size_t i = 0; i < 16; ++i) digest[i] = static_cast<std::uint8_t>(state_[i / 4] >> (8 * (i % 4)));
    return digest;
}

void Md5::block(const std::uint8_t* data) {
    std::uint32_t words[16];
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = static_cast<std::uint32_t>(data[4 * i] | data[4 * i + 1] << 8 | data[4 * i + 2] << 16) |
                   static_cast<std::uint32_t>(data[4 * i + 3]) << 24;
    }
    auto [a, b, c, d] = state_;
    for (std::uint32_t i = 0; i < 64; ++i) {
        std::uint32_t mix, word;
        switch (i / 16) {
            case 0: mix = (b & c) | (~b & d); word = i; break;
            case 1: mix = (d & b) | (~d & c); word = 5 * i + 1; break;
            case 2: mix = b ^ c ^ d; word = 3 * i + 5; break;
            default: mix = c ^ (b | ~d); word = 7 * i; break;
        }
        const std::uint32_t turned = std::rotl(a + mix + kSines[i] + words[word % 16], kShifts[i / 16][i % 4]);
        a = d;
        d = c;
        c = b;
        b += turned;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
}

}  // namespace audioconv
