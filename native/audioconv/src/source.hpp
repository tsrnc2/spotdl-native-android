// audioconv: the compressed audio track of a downloaded file.
//
// YouTube serves AAC in MP4 (.m4a) and Opus in WebM. Both are read here, in the
// program, so that packets, start and end trims are the same on every Android version.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "file.hpp"

namespace audioconv {

enum class SourceCodec { Aac, Opus };

struct Packet {
    std::uint64_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t duration = 0;  // in timescale units
};

struct AudioSource {
    std::unique_ptr<InputFile> file;
    SourceCodec codec = SourceCodec::Aac;
    std::uint32_t sample_rate = 0;  // what the decoder is configured with
    std::uint32_t channels = 0;
    Bytes config;                   // AudioSpecificConfig or OpusHead
    Bytes mp4_sample_entry;         // the whole `mp4a` box, MP4 only, for bit-exact copies
    std::uint64_t codec_delay_ns = 0;    // WebM only
    std::uint64_t seek_preroll_ns = 0;   // WebM only

    std::uint32_t timescale = 0;
    std::vector<Packet> packets;
    std::int64_t total = 0;       // sum of packet durations
    std::int64_t start_skip = 0;  // encoder start samples that are not part of the track
    std::int64_t length = 0;      // audible length after both trims

    std::int64_t length_us() const { return rescale(length, 1'000'000, timescale); }
    Bytes read_packet(std::size_t index) const { return file->read(packets[index].offset, packets[index].size); }
    std::uint32_t largest_packet() const;
    // The most samples per channel a decoder can make of the packets that are really there.
    std::int64_t most_frames() const;
};

// Durations and timescales come from the file and can claim anything. Both readers call this
// before they calculate with them: it keeps every later rescale() inside 64 bits.
void check_claimed_length(const AudioSource& source);

// Recognises the file by content, not by name.
AudioSource open_source(const std::string& path);

AudioSource read_mp4(std::unique_ptr<InputFile> file);
AudioSource read_webm(std::unique_ptr<InputFile> file);

struct AacConfig {
    unsigned object_type = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;  // 0: described elsewhere in the stream
};
AacConfig parse_aac_config(ByteView config);

// Samples at 48 kHz in one Opus packet (RFC 6716, section 3.1).
std::uint32_t opus_packet_duration(ByteView start_of_packet);

}  // namespace audioconv
