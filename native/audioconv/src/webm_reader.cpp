// Reads the Opus track of a WebM file.
#include <algorithm>
#include <string_view>

#include "source.hpp"

namespace audioconv {
namespace {

constexpr std::size_t kMaxPackets = 20'000'000;
constexpr std::uint64_t kMaxSmallElement = 1u << 20;

enum Id : std::uint32_t {
    kSegment = 0x18538067,
    kTracks = 0x1654AE6B,
    kTrackEntry = 0xAE,
    kTrackNumber = 0xD7,
    kTrackType = 0x83,
    kCodecId = 0x86,
    kCodecPrivate = 0x63A2,
    kCodecDelay = 0x56AA,
    kSeekPreRoll = 0x56BB,
    kContentEncodings = 0x6D80,
    kCluster = 0x1F43B675,
    kSimpleBlock = 0xA3,
    kBlockGroup = 0xA0,
    kBlock = 0xA1,
    kDiscardPadding = 0x75A2,
};

[[noreturn]] void damaged(const std::string& what) { throw ConvertError("the input file is damaged: " + what); }
[[noreturn]] void unsupported(const std::string& what) {
    throw ConvertError("the input cannot be read: " + what, ExitCode::NotAvailable);
}

struct TrackEntry {
    std::uint64_t number = 0;
    std::uint64_t type = 0;
    std::string codec;
    Bytes config;
    std::uint64_t codec_delay_ns = 0;
    std::uint64_t seek_preroll_ns = 0;
    bool encoded = false;
};

class WebM {
public:
    explicit WebM(std::unique_ptr<InputFile> file) { source_.file = std::move(file); }

    AudioSource read() {
        // Containers are entered and everything else is skipped, so the file is
        // walked as one flat list. That also covers clusters of unknown size.
        std::uint64_t at = 0;
        while (at < file().size()) at = element(at);
        finish();
        return std::move(source_);
    }

private:
    const InputFile& file() const { return *source_.file; }

    // An EBML variable-length number. IDs keep their length marker.
    std::uint64_t number(std::uint64_t& at, bool keep_marker, bool* unknown = nullptr) {
        std::uint8_t bytes[8];
        file().read(at, bytes, 1);
        int length = 1;
        for (std::uint8_t mask = 0x80; mask && !(bytes[0] & mask); mask >>= 1) ++length;
        if (length > (keep_marker ? 4 : 8)) damaged("element header");
        if (length > 1) file().read(at + 1, bytes + 1, static_cast<std::size_t>(length - 1));
        at += static_cast<std::uint64_t>(length);
        std::uint64_t value = keep_marker ? bytes[0] : bytes[0] & (0xFFu >> length);
        for (int i = 1; i < length; ++i) value = value << 8 | bytes[i];
        if (unknown) *unknown = value == (1ull << (7 * length)) - 1;
        return value;
    }

    std::uint64_t element(std::uint64_t at) {
        const std::uint64_t id = number(at, true);
        bool unknown = false;
        const std::uint64_t size = number(at, false, &unknown);
        const bool container =
            id == kSegment || id == kCluster || id == kTracks || id == kTrackEntry || id == kBlockGroup;
        if (unknown && id != kSegment && id != kCluster) damaged("element without a size");
        if (!unknown && size > file().size() - at) throw ConvertError("the input file is cut short or damaged");
        if (container) {
            if (id == kTrackEntry) tracks_.emplace_back();
            if (id == kCluster && !chosen_) choose_track();
            return at;
        }
        if (id == kSimpleBlock || id == kBlock) {
            block(at, size);
        } else if (id == kDiscardPadding) {
            if (last_block_ours_) discard_ns_ = static_cast<std::int64_t>(uint(at, size));
        } else if (!tracks_.empty() && !chosen_) {
            track_field(id, at, size);
        }
        return at + size;
    }

    std::uint64_t uint(std::uint64_t at, std::uint64_t size) {
        if (size > 8) damaged("number too long");
        const Bytes data = file().read(at, static_cast<std::size_t>(size));
        return Cursor(data).uint(data.size());
    }

    void track_field(std::uint64_t id, std::uint64_t at, std::uint64_t size) {
        TrackEntry& track = tracks_.back();
        switch (id) {
            case kTrackNumber: track.number = uint(at, size); break;
            case kTrackType: track.type = uint(at, size); break;
            case kCodecDelay: track.codec_delay_ns = uint(at, size); break;
            case kSeekPreRoll: track.seek_preroll_ns = uint(at, size); break;
            case kContentEncodings: track.encoded = true; break;
            case kCodecId:
            case kCodecPrivate: {
                if (size > kMaxSmallElement) damaged("codec description too large");
                Bytes data = file().read(at, static_cast<std::size_t>(size));
                if (id == kCodecPrivate) {
                    track.config = std::move(data);
                } else {
                    track.codec.assign(data.begin(), data.end());
                }
                break;
            }
            default: break;
        }
    }

    void choose_track() {
        const auto audio =
            std::find_if(tracks_.begin(), tracks_.end(), [](const TrackEntry& track) { return track.type == 2; });
        if (audio == tracks_.end()) unsupported("it has no audio track");
        if (std::string_view(audio->codec.c_str()) != "A_OPUS") unsupported("its audio is not Opus");
        if (audio->encoded) unsupported("the audio is compressed twice or encrypted");
        Cursor head(audio->config);
        const ByteView magic = head.take(8);
        if (!std::equal(magic.begin(), magic.end(), "OpusHead")) damaged("Opus header");
        head.skip(1);
        source_.channels = head.u8();
        pre_skip_ = head.u8();
        pre_skip_ |= static_cast<std::uint32_t>(head.u8()) << 8;
        if (source_.channels == 0) damaged("Opus header");
        source_.codec = SourceCodec::Opus;
        source_.sample_rate = 48000;
        source_.timescale = 48000;
        source_.config = audio->config;
        source_.codec_delay_ns = audio->codec_delay_ns;
        source_.seek_preroll_ns = audio->seek_preroll_ns;
        track_number_ = audio->number;
        chosen_ = true;
    }

    void block(std::uint64_t at, std::uint64_t size) {
        const std::uint64_t end = at + size;
        const std::uint64_t track = number(at, false);
        std::uint8_t head[3];
        file().read(at, head, 3);
        at += 3;
        if (at > end) damaged("block");
        last_block_ours_ = chosen_ && track == track_number_;
        if (!last_block_ours_) return;
        if (head[2] & 0x06) unsupported("laced blocks");
        if (at == end) return;  // an empty block carries no audio
        if (end - at > UINT32_MAX) damaged("block");
        if (source_.packets.size() >= kMaxPackets) damaged("too many packets");
        const Bytes toc = file().read(at, static_cast<std::size_t>(std::min<std::uint64_t>(2, end - at)));
        const std::uint32_t duration = opus_packet_duration(toc);
        source_.packets.push_back({at, static_cast<std::uint32_t>(end - at), duration});
        source_.total += duration;
        discard_ns_ = 0;  // only the padding of the last block counts
    }

    void finish() {
        if (source_.packets.empty()) damaged("it holds no audio");
        check_claimed_length(source_);
        source_.start_skip = pre_skip_;
        std::int64_t discard = 0;
        if (discard_ns_ > 0 && discard_ns_ < 1'000'000'000) discard = rescale(discard_ns_, 48000, 1'000'000'000);
        source_.length = source_.total - source_.start_skip - discard;
        if (source_.length <= 0) damaged("it holds no audio");
    }

    AudioSource source_;
    std::vector<TrackEntry> tracks_;
    bool chosen_ = false;
    std::uint64_t track_number_ = 0;
    std::uint32_t pre_skip_ = 0;
    bool last_block_ours_ = false;
    std::int64_t discard_ns_ = 0;
};

}  // namespace

AudioSource read_webm(std::unique_ptr<InputFile> file) { return WebM(std::move(file)).read(); }

}  // namespace audioconv
