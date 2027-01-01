// audioconv: Ogg pages (RFC 3533) and the two header packets of Ogg Opus (RFC 7845).
#pragma once

#include <cstdint>

#include "file.hpp"

namespace audioconv {

// Puts packets into pages of about one second. One stream, no seeking back.
class OggWriter {
public:
    // `serial` tells streams apart when files are joined. `page_length` is in granule units.
    OggWriter(OutputFile& out, std::uint32_t serial, std::int64_t page_length)
        : out_(out), serial_(serial), page_length_(page_length) {}

    // `granule` is the position, in samples, at the end of this packet.
    void add(ByteView packet, std::int64_t granule);
    // The next packet starts a new page. The formats demand that after some headers.
    void end_page() { page_done_ = true; }
    // Writes the page held back so far and marks it as the last one.
    void finish();

private:
    void emit(bool packet_goes_on, bool last);

    static constexpr std::int64_t kNoPacketEnds = -1;

    OutputFile& out_;
    std::uint32_t serial_;
    std::int64_t page_length_;
    std::uint32_t sequence_ = 0;
    std::int64_t page_start_ = 0;
    std::int64_t granule_ = kNoPacketEnds;
    bool continued_ = false;
    bool page_done_ = false;
    Bytes lacing_;
    Bytes body_;
};

// The checksum of Ogg pages: CRC-32 with polynomial 0x04C11DB7, not reflected, starting at 0.
std::uint32_t ogg_crc(ByteView data, std::uint32_t crc = 0);

// Checks the OpusHead of a WebM file and returns it without anything that follows it.
Bytes opus_head(ByteView codec_private);
Bytes opus_head(std::uint32_t channels, std::uint32_t pre_skip, std::uint32_t input_rate);
// A Vorbis comment without comments: length and vendor string, then a count of zero.
Bytes empty_comment();
Bytes opus_tags();

}  // namespace audioconv
