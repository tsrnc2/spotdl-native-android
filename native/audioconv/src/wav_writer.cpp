#include <limits>

#include "writers.hpp"

namespace audioconv {
namespace {

constexpr std::uint64_t kHeader = 44;

void put_le(Bytes& out, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

}  // namespace

void WavWriter::begin(std::uint32_t sample_rate, std::uint32_t channels) {
    Bytes header;
    const std::uint32_t frame = channels * 2;
    put_text(header, "RIFF");
    put_le(header, 0, 4);  // filled in by finish()
    put_text(header, "WAVEfmt ");
    put_le(header, 16, 4);
    put_le(header, 1, 2);  // PCM
    put_le(header, channels, 2);
    put_le(header, sample_rate, 4);
    put_le(header, sample_rate * frame, 4);
    put_le(header, frame, 2);
    put_le(header, 16, 2);
    put_text(header, "data");
    put_le(header, 0, 4);  // filled in by finish()
    out_.write(header);
}

void WavWriter::write(Samples samples) {
    scratch_.clear();
    for (const std::int16_t sample : samples) put_le(scratch_, static_cast<std::uint16_t>(sample), 2);
    out_.write(scratch_);
}

void WavWriter::finish() {
    const std::uint64_t size = out_.position();
    if (size - 8 > std::numeric_limits<std::uint32_t>::max()) throw ConvertError("the track is too long for a WAV file");
    Bytes field;
    put_le(field, static_cast<std::uint32_t>(size - 8), 4);
    out_.write_at(4, field);
    field.clear();
    put_le(field, static_cast<std::uint32_t>(size - kHeader), 4);
    out_.write_at(kHeader - 4, field);
}

}  // namespace audioconv
