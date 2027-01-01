// Reads the AAC track of an MP4 file: plain files and the fragmented (DASH) files YouTube serves.
#include <algorithm>
#include <limits>
#include <optional>

#include "source.hpp"

namespace audioconv {
namespace {

constexpr std::uint64_t kMaxHeaderBox = 256u << 20;
constexpr std::size_t kMaxPackets = 20'000'000;

constexpr std::uint32_t tag(const char (&name)[5]) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value = value << 8 | static_cast<std::uint8_t>(name[i]);
    return value;
}

[[noreturn]] void damaged(const std::string& what) { throw ConvertError("the input file is damaged: " + what); }
[[noreturn]] void unsupported(const std::string& what) {
    throw ConvertError("the input cannot be read: " + what, ExitCode::NotAvailable);
}

struct Box {
    std::uint32_t type;
    ByteView body;
    ByteView whole;
};

// Next child box of a parent already in memory.
std::optional<Box> next_box(ByteView& parent) {
    if (parent.size() < 8) return std::nullopt;  // a few trailing bytes are tolerated
    Cursor cursor(parent);
    std::uint64_t size = cursor.u32();
    const std::uint32_t type = cursor.u32();
    std::size_t header = 8;
    if (size == 1) {
        size = cursor.u64();
        header = 16;
    } else if (size == 0) {
        size = parent.size();
    }
    if (size < header || size > parent.size()) damaged("box size");
    const ByteView whole = parent.first(static_cast<std::size_t>(size));
    parent = parent.subspan(whole.size());
    return Box{type, whole.subspan(header), whole};
}

std::optional<Box> find(ByteView parent, std::uint32_t type) {
    while (auto box = next_box(parent)) {
        if (box->type == type) return box;
    }
    return std::nullopt;
}

ByteView require(ByteView parent, std::uint32_t type, const char* name) {
    const auto box = find(parent, type);
    if (!box) damaged(std::string("no '") + name + "' box");
    return box->body;
}

struct Track {
    std::uint32_t id = 0;
    std::uint32_t timescale = 0;
    ByteView stbl;
    ByteView edts;
};

struct FragmentDefaults {
    std::uint32_t duration = 0;
    std::uint32_t size = 0;
};

class Mp4 {
public:
    explicit Mp4(std::unique_ptr<InputFile> file) { source_.file = std::move(file); }

    AudioSource read() {
        std::uint64_t at = 0;
        const InputFile& file = *source_.file;
        while (file.size() - at >= 8) {
            const Bytes head = file.read(at, 8);
            Cursor cursor(head);
            std::uint64_t size = cursor.u32();
            const std::uint32_t type = cursor.u32();
            std::uint64_t header = 8;
            if (size == 1) {
                const Bytes large = file.read(at + 8, 8);
                size = Cursor(large).u64();
                header = 16;
            } else if (size == 0) {
                size = file.size() - at;
            }
            if (size < header) damaged("box size");
            if (size > file.size() - at) throw ConvertError("the input file is cut short or damaged");
            if (type == tag("moov") || type == tag("moof")) {
                if (size > kMaxHeaderBox) damaged("header box too large");
                const Bytes body = file.read(at + header, static_cast<std::size_t>(size - header));
                if (type == tag("moov")) {
                    if (!moov_.empty()) damaged("two 'moov' boxes");
                    if (body.empty()) damaged("empty 'moov' box");
                    moov_ = body;
                    read_moov();
                } else {
                    if (moov_.empty()) unsupported("a fragment comes before the 'moov' box");
                    read_moof(body, at);
                }
            }
            at += size;
        }
        if (moov_.empty()) damaged("no 'moov' box");
        finish();
        return std::move(source_);
    }

private:
    void read_moov() {
        ByteView rest = moov_;
        bool found = false;
        while (auto box = next_box(rest)) {
            if (box->type == tag("mvhd")) {
                Cursor cursor(box->body);
                const bool wide = cursor.u32() >> 24 == 1;
                cursor.skip(wide ? 16 : 8);
                movie_timescale_ = cursor.u32();
            } else if (box->type == tag("trak") && !found) {
                found = read_trak(box->body);
            }
        }
        if (!found) unsupported("it has no audio track");
        read_defaults();
        read_edits();
        read_sample_entry();
        read_sample_table();
    }

    bool read_trak(ByteView trak) {
        const ByteView mdia = require(trak, tag("mdia"), "mdia");
        Cursor handler(require(mdia, tag("hdlr"), "hdlr"));
        handler.skip(8);
        if (handler.u32() != tag("soun")) return false;

        Cursor tkhd(require(trak, tag("tkhd"), "tkhd"));
        tkhd.skip(tkhd.u32() >> 24 == 1 ? 16 : 8);
        track_.id = tkhd.u32();
        Cursor mdhd(require(mdia, tag("mdhd"), "mdhd"));
        mdhd.skip(mdhd.u32() >> 24 == 1 ? 16 : 8);
        track_.timescale = mdhd.u32();
        if (track_.timescale == 0) damaged("track timescale");
        track_.stbl = require(require(mdia, tag("minf"), "minf"), tag("stbl"), "stbl");
        if (const auto edts = find(trak, tag("edts"))) track_.edts = edts->body;
        source_.timescale = track_.timescale;
        return true;
    }

    void read_defaults() {
        const auto mvex = find(moov_, tag("mvex"));
        if (!mvex) return;
        ByteView rest = mvex->body;
        while (auto box = next_box(rest)) {
            if (box->type != tag("trex")) continue;
            Cursor cursor(box->body);
            cursor.skip(4);
            if (cursor.u32() != track_.id) continue;
            cursor.skip(4);
            defaults_.duration = cursor.u32();
            defaults_.size = cursor.u32();
        }
    }

    void read_edits() {
        const auto elst = find(track_.edts, tag("elst"));
        if (!elst) return;
        Cursor cursor(elst->body);
        const bool wide = cursor.u32() >> 24 == 1;
        int used = 0;
        for (std::uint32_t count = cursor.u32(); count > 0; --count) {
            const std::uint64_t duration = wide ? cursor.u64() : cursor.u32();
            const std::int64_t media_time =
                wide ? static_cast<std::int64_t>(cursor.u64()) : static_cast<std::int32_t>(cursor.u32());
            cursor.skip(4);
            if (media_time < 0) continue;  // a pause before the track starts
            if (++used > 1) unsupported("its edit list has several parts");
            if (duration > UINT32_MAX * 1000ull || media_time > INT32_MAX * 1000ll) damaged("edit list");
            source_.start_skip = media_time;
            edit_duration_ = static_cast<std::int64_t>(duration);
        }
    }

    void read_sample_entry() {
        ByteView stsd = require(track_.stbl, tag("stsd"), "stsd");
        if (stsd.size() < 8) damaged("'stsd' box");
        stsd = stsd.subspan(8);
        const auto entry = next_box(stsd);
        if (!entry) damaged("'stsd' box");
        if (entry->type == tag("enca")) unsupported("the audio is encrypted");
        if (entry->type != tag("mp4a")) unsupported("its audio is not AAC");
        source_.mp4_sample_entry.assign(entry->whole.begin(), entry->whole.end());

        Cursor cursor(entry->body);
        cursor.skip(8);
        const std::uint16_t version = cursor.u16();
        cursor.skip(18);
        if (version == 1) cursor.skip(16);  // QuickTime
        if (version > 1) unsupported("QuickTime sound description");
        const auto esds = find(cursor.take(cursor.remaining()), tag("esds"));
        if (!esds) damaged("no 'esds' box");
        read_esds(esds->body);
    }

    void read_esds(ByteView body) {
        Cursor cursor(body);
        cursor.skip(4);
        const auto descriptor = [&cursor](std::uint8_t wanted) {
            if (cursor.u8() != wanted) damaged("'esds' box");
            std::uint32_t size = 0;
            for (int i = 0; i < 4; ++i) {
                const std::uint8_t byte = cursor.u8();
                size = size << 7 | (byte & 0x7Fu);
                if (!(byte & 0x80)) break;
            }
            return size;
        };
        descriptor(0x03);
        cursor.skip(2);
        const std::uint8_t flags = cursor.u8();
        if (flags & 0x80) cursor.skip(2);
        if (flags & 0x40) cursor.skip(cursor.u8());
        if (flags & 0x20) cursor.skip(2);
        descriptor(0x04);
        if (cursor.u8() != 0x40) unsupported("its audio is not MPEG-4 AAC");
        cursor.skip(12);
        const ByteView config = cursor.take(descriptor(0x05));
        source_.config.assign(config.begin(), config.end());
        const AacConfig aac = parse_aac_config(config);
        source_.codec = SourceCodec::Aac;
        source_.sample_rate = aac.sample_rate;
        source_.channels = aac.channels;
        if (aac.channels == 0) unsupported("its channel layout is not a standard one");
    }

    void add_packet(std::uint64_t offset, std::uint32_t size, std::uint32_t duration) {
        if (source_.packets.size() >= kMaxPackets) damaged("too many samples");
        if (offset > source_.file->size() || size > source_.file->size() - offset) {
            throw ConvertError("the input file is cut short or damaged");
        }
        source_.packets.push_back({offset, size, duration});
        source_.total += duration;
    }

    void read_sample_table() {
        const auto stsz = find(track_.stbl, tag("stsz"));
        if (!stsz) {
            if (find(track_.stbl, tag("stz2"))) unsupported("compact sample sizes");
            return;
        }
        Cursor sizes(stsz->body);
        sizes.skip(4);
        const std::uint32_t fixed_size = sizes.u32();
        const std::uint32_t count = sizes.u32();
        if (count == 0) return;  // fragmented file
        if (fixed_size == 0 && sizes.remaining() / 4 < count) damaged("'stsz' box");
        if (count > kMaxPackets) damaged("too many samples");

        Cursor times(require(track_.stbl, tag("stts"), "stts"));
        times.skip(8);
        std::uint32_t time_run = 0, duration = 0;

        const auto co64 = find(track_.stbl, tag("co64"));
        Cursor chunks(co64 ? co64->body : require(track_.stbl, tag("stco"), "stco"));
        chunks.skip(4);
        const std::uint32_t chunk_count = chunks.u32();

        Cursor map(require(track_.stbl, tag("stsc"), "stsc"));
        map.skip(4);
        std::uint32_t map_left = map.u32(), per_chunk = 0, next_first = 0, next_per_chunk = 0;
        const auto advance_map = [&] {
            per_chunk = next_per_chunk;
            next_first = UINT32_MAX;
            if (map_left == 0) return;
            --map_left;
            next_first = map.u32();
            next_per_chunk = map.u32();
            map.skip(4);
        };
        advance_map();
        if (next_first != 1) damaged("'stsc' box");

        std::uint32_t done = 0;
        for (std::uint32_t chunk = 1; chunk <= chunk_count && done < count; ++chunk) {
            if (chunk == next_first) advance_map();
            std::uint64_t offset = co64 ? chunks.u64() : chunks.u32();
            for (std::uint32_t i = 0; i < per_chunk && done < count; ++i, ++done) {
                while (time_run == 0) {
                    time_run = times.u32();
                    duration = times.u32();
                }
                --time_run;
                const std::uint32_t size = fixed_size ? fixed_size : sizes.u32();
                add_packet(offset, size, duration);
                offset += size;
            }
        }
        if (done != count) damaged("fewer chunks than samples");
    }

    void read_moof(ByteView moof, std::uint64_t moof_offset) {
        std::uint64_t previous_end = moof_offset;
        while (auto traf = next_box(moof)) {
            if (traf->type != tag("traf")) continue;
            Cursor tfhd(require(traf->body, tag("tfhd"), "tfhd"));
            const std::uint32_t flags = tfhd.u32() & 0xFFFFFF;
            const bool ours = tfhd.u32() == track_.id;
            // Without a stated base, the first track fragment counts from the
            // 'moof' box and later ones from the end of the previous data.
            std::uint64_t base = (flags & 0x020000) ? moof_offset : previous_end;
            if (flags & 0x01) base = tfhd.u64();
            if (flags & 0x02) tfhd.skip(4);
            FragmentDefaults defaults = defaults_;
            if (flags & 0x08) defaults.duration = tfhd.u32();
            if (flags & 0x10) defaults.size = tfhd.u32();

            std::uint64_t at = base;
            ByteView rest = traf->body;
            while (auto box = next_box(rest)) {
                if (box->type == tag("senc")) unsupported("the audio is encrypted");
                if (box->type != tag("trun")) continue;
                Cursor trun(box->body);
                const std::uint32_t run = trun.u32() & 0xFFFFFF;
                const std::uint32_t count = trun.u32();
                if (run & 0x01) at = base + static_cast<std::uint64_t>(static_cast<std::int32_t>(trun.u32()));
                if (run & 0x04) trun.skip(4);
                if (count > kMaxPackets) damaged("too many samples");
                for (std::uint32_t i = 0; i < count; ++i) {
                    const std::uint32_t duration = (run & 0x100) ? trun.u32() : defaults.duration;
                    const std::uint32_t size = (run & 0x200) ? trun.u32() : defaults.size;
                    if (run & 0x400) trun.skip(4);
                    if (run & 0x800) trun.skip(4);
                    if (ours) add_packet(at, size, duration);
                    at += size;
                }
            }
            previous_end = at;
        }
    }

    void finish() {
        if (source_.packets.empty()) damaged("it holds no audio");
        check_claimed_length(source_);
        const std::int64_t available = source_.total - source_.start_skip;
        if (available <= 0) damaged("the edit list skips the whole track");
        source_.length = available;
        if (movie_timescale_ > std::numeric_limits<std::int32_t>::max()) damaged("movie timescale");
        if (edit_duration_ > 0 && movie_timescale_ > 0) {
            // The edit is counted in movie units, often milliseconds. It only
            // shortens the track when the difference is more than rounding.
            // An edit longer than the track changes nothing, so its size is capped before the
            // multiplication, to at least a second more than the track.
            const std::int64_t longest = (source_.total / track_.timescale + 1) * movie_timescale_ + movie_timescale_;
            const std::int64_t edit = rescale(std::min(edit_duration_, longest), track_.timescale, movie_timescale_);
            const std::int64_t rounding = track_.timescale / movie_timescale_ + 1;
            if (edit + rounding < available) source_.length = edit;
        }
    }

    AudioSource source_;
    Bytes moov_;
    Track track_;
    FragmentDefaults defaults_;
    std::uint32_t movie_timescale_ = 0;
    std::int64_t edit_duration_ = 0;
};

}  // namespace

AudioSource read_mp4(std::unique_ptr<InputFile> file) { return Mp4(std::move(file)).read(); }

}  // namespace audioconv
