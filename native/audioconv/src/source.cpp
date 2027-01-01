#include "source.hpp"

#include <algorithm>
#include <limits>

namespace audioconv {

std::uint32_t AudioSource::largest_packet() const {
    std::uint32_t largest = 0;
    for (const Packet& packet : packets) largest = std::max(largest, packet.size);
    return largest;
}

std::int64_t AudioSource::most_frames() const {
    // AAC: 4,096 is the longest frame of any MPEG-4 AAC kind. Opus: 120 ms at 48 kHz.
    return static_cast<std::int64_t>(packets.size()) * (codec == SourceCodec::Opus ? 5760 : 4096);
}

void check_claimed_length(const AudioSource& source) {
    constexpr std::int64_t kMaxSeconds = 100 * 60 * 60;  // also the most the progress lines can show
    if (source.timescale == 0 || source.timescale > std::numeric_limits<std::int32_t>::max()) {
        throw ConvertError("the input file is damaged: track timescale");
    }
    if (source.total / source.timescale >= kMaxSeconds) {
        throw ConvertError("the input file is damaged: it claims to last 100 hours or more");
    }
}

AudioSource open_source(const std::string& path) {
    auto file = std::make_unique<InputFile>(path);
    if (file->size() >= 12) {
        const Bytes head = file->read(0, 8);
        if (std::equal(head.begin() + 4, head.end(), "ftyp")) return read_mp4(std::move(file));
        if (head[0] == 0x1A && head[1] == 0x45 && head[2] == 0xDF && head[3] == 0xA3) return read_webm(std::move(file));
    }
    throw ConvertError("the input is neither an MP4 (m4a) nor a WebM file", ExitCode::NotAvailable);
}

AacConfig parse_aac_config(ByteView config) {
    static constexpr std::uint32_t kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                               22050, 16000, 12000, 11025, 8000,  7350};
    std::size_t bit = 0;
    const auto bits = [&](unsigned count) {
        unsigned value = 0;
        for (; count > 0; --count, ++bit) {
            if (bit / 8 >= config.size()) throw ConvertError("the input file is damaged: AAC configuration too short");
            value = value << 1 | (config[bit / 8] >> (7 - bit % 8) & 1u);
        }
        return value;
    };
    AacConfig out;
    out.object_type = bits(5);
    if (out.object_type == 31) out.object_type = 32 + bits(6);
    const unsigned index = bits(4);
    if (index == 15) {
        out.sample_rate = bits(24);
    } else if (index < std::size(kRates)) {
        out.sample_rate = kRates[index];
    }
    if (out.sample_rate == 0) throw ConvertError("the input file is damaged: AAC sample rate");
    const unsigned layout = bits(4);
    out.channels = layout == 7 ? 8 : layout <= 6 ? layout : 0;
    return out;
}

std::uint32_t opus_packet_duration(ByteView packet) {
    if (packet.empty()) return 0;
    const unsigned toc = packet[0], mode = toc >> 3;
    std::uint32_t frame;
    if (mode < 12) {
        static constexpr std::uint32_t kSilk[] = {480, 960, 1920, 2880};
        frame = kSilk[mode & 3];
    } else if (mode < 16) {
        frame = (mode & 1) ? 960 : 480;
    } else {
        frame = 120u << (mode & 3);
    }
    switch (toc & 3) {
        case 0: return frame;
        case 1:
        case 2: return 2 * frame;
        default: return packet.size() < 2 ? 0 : frame * (packet[1] & 0x3Fu);
    }
}

}  // namespace audioconv
