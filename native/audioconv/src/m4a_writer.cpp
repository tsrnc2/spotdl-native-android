#include <algorithm>
#include <limits>

#include "writers.hpp"

namespace audioconv {
namespace {

constexpr std::uint32_t kPacketsPerChunk = 32;
constexpr std::size_t kFixedIndexSize = 1024;  // every box of `ftyp` and `moov` except the tables

// Writes a box whose size is filled in when it goes out of scope.
class BoxScope {
public:
    BoxScope(Bytes& out, std::string_view type) : out_(out), start_(out.size()) {
        put_u32(out_, 0);
        put_text(out_, type);
    }
    ~BoxScope() {
        const std::size_t size = out_.size() - start_;
        for (std::size_t i = 0; i < 4; ++i) out_[start_ + i] = static_cast<std::uint8_t>(size >> (8 * (3 - i)));
    }
    BoxScope(const BoxScope&) = delete;
    BoxScope& operator=(const BoxScope&) = delete;

private:
    Bytes& out_;
    std::size_t start_;
};

void put_zeros(Bytes& out, std::size_t count) { out.insert(out.end(), count, 0); }

void put_matrix(Bytes& out) {
    for (const std::uint32_t value : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) put_u32(out, value);
}

void put_ftyp(Bytes& out) {
    BoxScope box(out, "ftyp");
    put_text(out, "M4A ");
    put_u32(out, 512);
    put_text(out, "M4A isomiso2mp42");
}

std::uint32_t fit32(std::int64_t value) {
    if (value < 0 || value > std::numeric_limits<std::uint32_t>::max()) {
        throw ConvertError("the track is too long for an m4a file");
    }
    return static_cast<std::uint32_t>(value);
}

}  // namespace

M4aWriter::M4aWriter(OutputFile& out, std::size_t entry_size, std::size_t max_packets, std::size_t max_duration_runs)
    : out_(out),
      reserved_(kFixedIndexSize + entry_size + 4 * max_packets + 8 * max_duration_runs +
                4 * (max_packets / kPacketsPerChunk + 1)) {
    const Bytes zeros(4096);
    for (std::uint64_t left = reserved_; left > 0;) {
        const auto step = static_cast<std::size_t>(std::min<std::uint64_t>(left, zeros.size()));
        out_.write(ByteView(zeros).first(step));
        left -= step;
    }
    mdat_start_ = out_.position();
    Bytes header;
    put_u32(header, 0);  // filled in by finish()
    put_text(header, "mdat");
    out_.write(header);
}

void M4aWriter::add(ByteView packet, std::uint32_t duration) {
    if (sizes_.size() % kPacketsPerChunk == 0) chunks_.push_back(out_.position());
    out_.write(packet);
    sizes_.push_back(static_cast<std::uint32_t>(packet.size()));
    if (runs_.empty() || runs_.back().duration != duration) runs_.push_back({0, duration});
    ++runs_.back().count;
    total_ += duration;
}

void M4aWriter::finish(const Track& track, std::int64_t length) {
    const std::uint64_t end = out_.position();
    const std::uint32_t mdat_size = fit32(static_cast<std::int64_t>(end - mdat_start_));
    fit32(static_cast<std::int64_t>(end));  // chunk offsets are 32-bit too
    const std::uint32_t total = fit32(total_), shown = fit32(length);
    if (track.start_skip > std::numeric_limits<std::int32_t>::max()) throw ConvertError("start trim too long");

    Bytes index;
    put_ftyp(index);
    {
        BoxScope moov(index, "moov");
        {
            BoxScope mvhd(index, "mvhd");
            put_zeros(index, 12);
            put_u32(index, track.timescale);
            put_u32(index, shown);
            put_u32(index, 0x10000);  // rate 1.0
            put_u16(index, 0x0100);   // volume 1.0
            put_zeros(index, 10);
            put_matrix(index);
            put_zeros(index, 24);
            put_u32(index, 2);  // next track
        }
        BoxScope trak(index, "trak");
        {
            BoxScope tkhd(index, "tkhd");
            put_u32(index, 3);  // enabled, in movie
            put_zeros(index, 8);
            put_u32(index, 1);  // track
            put_u32(index, 0);
            put_u32(index, shown);
            put_zeros(index, 12);
            put_u16(index, 0x0100);
            put_u16(index, 0);
            put_matrix(index);
            put_zeros(index, 8);
        }
        {
            BoxScope edts(index, "edts");
            BoxScope elst(index, "elst");
            put_u32(index, 0);
            put_u32(index, 1);
            put_u32(index, shown);
            put_u32(index, static_cast<std::uint32_t>(track.start_skip));
            put_u32(index, 0x10000);
        }
        BoxScope mdia(index, "mdia");
        {
            BoxScope mdhd(index, "mdhd");
            put_zeros(index, 12);
            put_u32(index, track.timescale);
            put_u32(index, total);
            put_u16(index, 0x55C4);  // language: undetermined
            put_u16(index, 0);
        }
        {
            BoxScope hdlr(index, "hdlr");
            put_zeros(index, 8);
            put_text(index, "soun");
            put_zeros(index, 12);
            put_text(index, "SoundHandler");
            put_u8(index, 0);
        }
        BoxScope minf(index, "minf");
        {
            BoxScope smhd(index, "smhd");
            put_zeros(index, 8);
        }
        {
            BoxScope dinf(index, "dinf");
            BoxScope dref(index, "dref");
            put_u32(index, 0);
            put_u32(index, 1);
            BoxScope url(index, "url ");
            put_u32(index, 1);  // the data is in this file
        }
        BoxScope stbl(index, "stbl");
        {
            BoxScope stsd(index, "stsd");
            put_u32(index, 0);
            put_u32(index, 1);
            put_bytes(index, track.sample_entry);
        }
        {
            BoxScope stts(index, "stts");
            put_u32(index, 0);
            put_u32(index, runs_.size());
            for (const Run& run : runs_) {
                put_u32(index, run.count);
                put_u32(index, run.duration);
            }
        }
        {
            BoxScope stsc(index, "stsc");
            const std::uint32_t last = static_cast<std::uint32_t>(sizes_.size()) % kPacketsPerChunk;
            const bool full = sizes_.size() >= kPacketsPerChunk;
            put_u32(index, 0);
            put_u32(index, (full ? 1 : 0) + (last ? 1 : 0));
            if (full) {
                put_u32(index, 1);
                put_u32(index, kPacketsPerChunk);
                put_u32(index, 1);
            }
            if (last) {
                put_u32(index, chunks_.size());
                put_u32(index, last);
                put_u32(index, 1);
            }
        }
        {
            BoxScope stsz(index, "stsz");
            put_u32(index, 0);
            put_u32(index, 0);
            put_u32(index, sizes_.size());
            for (const std::uint32_t size : sizes_) put_u32(index, size);
        }
        {
            BoxScope stco(index, "stco");
            put_u32(index, 0);
            put_u32(index, chunks_.size());
            for (const std::uint64_t offset : chunks_) put_u32(index, offset);
        }
    }
    // A `free` box fills what is left of the reserved room; it needs 8 bytes itself.
    if (index.size() + 8 > reserved_) throw ConvertError("internal error: the m4a index outgrew its room");
    put_u32(index, reserved_ - index.size());
    put_text(index, "free");
    out_.write_at(0, index);

    Bytes size;
    put_u32(size, mdat_size);
    out_.write_at(mdat_start_, size);
}

Bytes aac_sample_entry(ByteView config, std::uint32_t sample_rate, std::uint32_t channels, std::uint32_t bitrate_bps) {
    if (config.empty() || config.size() > 64) throw ConvertError("the AAC encoder gave no usable configuration");
    const std::size_t dsi = 2 + config.size(), dec = 2 + 13 + dsi, es = 3 + dec + 3;
    Bytes out;
    {
        BoxScope entry(out, "mp4a");
        put_zeros(out, 6);
        put_u16(out, 1);  // data reference
        put_zeros(out, 8);
        put_u16(out, channels);
        put_u16(out, 16);
        put_u32(out, 0);
        put_u32(out, sample_rate <= 0xFFFF ? sample_rate << 16 : 0);
        BoxScope esds(out, "esds");
        put_u32(out, 0);
        put_u8(out, 0x03);
        put_u8(out, es);
        put_u16(out, 1);
        put_u8(out, 0);
        put_u8(out, 0x04);
        put_u8(out, dec - 2);
        put_u8(out, 0x40);  // MPEG-4 audio
        put_u8(out, 0x15);  // audio stream
        put_uint(out, 0, 3);
        put_u32(out, bitrate_bps);
        put_u32(out, bitrate_bps);
        put_u8(out, 0x05);
        put_u8(out, config.size());
        put_bytes(out, config);
        put_u8(out, 0x06);
        put_u8(out, 1);
        put_u8(out, 2);
    }
    return out;
}

}  // namespace audioconv
