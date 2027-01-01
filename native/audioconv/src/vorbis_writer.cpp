#include <algorithm>

#include "library.hpp"
#include "writers.hpp"

namespace audioconv {

namespace {

// ogg_packet of ogg.h, the one structure that is read here.
struct OggPacket {
    unsigned char* data;
    long size;
    long first, last;
    std::int64_t granule;
    std::int64_t number;
};

// libvorbis wants its caller to provide memory for four structures. Nothing here looks into them,
// so this is only room: the largest, vorbis_block, takes 192 bytes on 64-bit systems.
struct alignas(16) Room {
    unsigned char bytes[1024] = {};
};

int checked(int result, const char* what) {
    if (result < 0) throw ConvertError(std::string("the Vorbis encoder failed: ") + what);
    return result;
}

constexpr int kDisableRateManagement = 0x15;  // OV_ECTL_RATEMANAGE2_SET
constexpr std::size_t kFramesPerCall = 1024;
constexpr long kLowestBitrate = 8'000;
constexpr long kHighestBitrate = 1'000'000;

}  // namespace

// The part of libvorbis's and libvorbisenc's public interface used here (codec.h, vorbisenc.h). The
// libraries are the app's own (BSD).
struct VorbisApi {
    void (*info_init)(Room*);
    void (*info_clear)(Room*);
    int (*setup_vbr)(Room*, long, long, float);
    int (*setup_managed)(Room*, long, long, long, long, long);
    int (*encode_ctl)(Room*, int, void*);
    int (*setup_init)(Room*);
    void (*comment_init)(Room*);
    void (*comment_clear)(Room*);
    int (*analysis_init)(Room*, Room*);
    int (*headers)(Room*, Room*, OggPacket*, OggPacket*, OggPacket*);
    int (*block_init)(Room*, Room*);
    int (*block_clear)(Room*);
    void (*dsp_clear)(Room*);
    float** (*buffer)(Room*, int);
    int (*wrote)(Room*, int);
    int (*next_block)(Room*, Room*);
    int (*analysis)(Room*, OggPacket*);
    int (*add_block)(Room*);
    int (*next_packet)(Room*, OggPacket*);

    Room info, comment, dsp, block;
    bool started = false;

    VorbisApi() {
        const Library vorbis("the Vorbis encoder", "libvorbis.so", "libvorbis.so.0");
        vorbis.load(info_init, "vorbis_info_init");
        vorbis.load(info_clear, "vorbis_info_clear");
        vorbis.load(comment_init, "vorbis_comment_init");
        vorbis.load(comment_clear, "vorbis_comment_clear");
        vorbis.load(analysis_init, "vorbis_analysis_init");
        vorbis.load(headers, "vorbis_analysis_headerout");
        vorbis.load(block_init, "vorbis_block_init");
        vorbis.load(block_clear, "vorbis_block_clear");
        vorbis.load(dsp_clear, "vorbis_dsp_clear");
        vorbis.load(buffer, "vorbis_analysis_buffer");
        vorbis.load(wrote, "vorbis_analysis_wrote");
        vorbis.load(next_block, "vorbis_analysis_blockout");
        vorbis.load(analysis, "vorbis_analysis");
        vorbis.load(add_block, "vorbis_bitrate_addblock");
        vorbis.load(next_packet, "vorbis_bitrate_flushpacket");
        const Library settings("the Vorbis encoder's settings", "libvorbisenc.so", "libvorbisenc.so.2");
        settings.load(setup_vbr, "vorbis_encode_setup_vbr");
        settings.load(setup_managed, "vorbis_encode_setup_managed");
        settings.load(encode_ctl, "vorbis_encode_ctl");
        settings.load(setup_init, "vorbis_encode_setup_init");
        info_init(&info);
        comment_init(&comment);
    }
    ~VorbisApi() {
        if (started) {
            block_clear(&block);
            dsp_clear(&dsp);
        }
        comment_clear(&comment);
        info_clear(&info);
    }
    VorbisApi(const VorbisApi&) = delete;
    VorbisApi& operator=(const VorbisApi&) = delete;
};

VorbisWriter::VorbisWriter(OutputFile& out, std::uint32_t serial, std::optional<std::uint32_t> bitrate_bps,
                           std::optional<int> quality)
    : out_(out), serial_(serial), bitrate_bps_(bitrate_bps), quality_(quality), api_(std::make_unique<VorbisApi>()) {}

VorbisWriter::~VorbisWriter() = default;

void VorbisWriter::begin(std::uint32_t sample_rate, std::uint32_t channels) {
    channels_ = channels;
    const long rate = static_cast<long>(sample_rate), count = static_cast<long>(channels);
    bool done = false;
    if (bitrate_bps_) {
        // FFmpeg's way: an average bitrate that only picks the quality. libvorbis refuses bitrates
        // that are too high or too low for the track, such as 128k for 22,050 Hz mono. There
        // FFmpeg fails; here the nearest one that works is taken, as the MP3 encoder does.
        const long wanted = std::clamp<long>(*bitrate_bps_, kLowestBitrate, kHighestBitrate);
        const auto set = [&](long bitrate) {
            api_->info_clear(&api_->info);
            api_->info_init(&api_->info);
            return api_->setup_managed(&api_->info, count, rate, -1, bitrate, -1) == 0;
        };
        done = set(wanted);
        for (long bitrate = wanted; !done && bitrate > kLowestBitrate;) done = set(bitrate -= bitrate / 20);
        for (long bitrate = wanted; !done && bitrate < kHighestBitrate;) done = set(bitrate += bitrate / 20);
        if (done) checked(api_->encode_ctl(&api_->info, kDisableRateManagement, nullptr), "bitrate");
    }
    if (!done) {  // no bitrate given, or a rate such as 96 kHz, for which libvorbis knows no bitrates at all
        api_->info_clear(&api_->info);
        api_->info_init(&api_->info);
        checked(api_->setup_vbr(&api_->info, count, rate, static_cast<float>(quality_.value_or(3)) / 10.0f), "quality");
    }
    checked(api_->setup_init(&api_->info), "settings");
    checked(api_->analysis_init(&api_->dsp, &api_->info), "start");
    checked(api_->block_init(&api_->dsp, &api_->block), "start");
    api_->started = true;

    OggPacket id, comment, setup;
    checked(api_->headers(&api_->dsp, &api_->comment, &id, &comment, &setup), "headers");
    ogg_.emplace(out_, serial_, std::int64_t{sample_rate});
    const auto view = [](const OggPacket& packet) { return ByteView(packet.data, static_cast<std::size_t>(packet.size)); };
    ogg_->add(view(id), 0);
    ogg_->end_page();
    ogg_->add(view(comment), 0);
    ogg_->add(view(setup), 0);
    ogg_->end_page();
}

void VorbisWriter::write(Samples samples) {
    while (!samples.empty()) {
        const std::size_t frames = std::min(samples.size() / channels_, kFramesPerCall);
        float** planes = api_->buffer(&api_->dsp, static_cast<int>(frames));
        for (std::size_t i = 0; i < frames; ++i) {
            for (std::size_t channel = 0; channel < channels_; ++channel) {
                planes[channel][i] = static_cast<float>(samples[i * channels_ + channel]) / 32768.0f;
            }
        }
        checked(api_->wrote(&api_->dsp, static_cast<int>(frames)), "encoding");
        frames_ += static_cast<std::int64_t>(frames);
        samples = samples.subspan(frames * channels_);
        store();
    }
}

void VorbisWriter::store() {
    while (checked(api_->next_block(&api_->dsp, &api_->block), "encoding") == 1) {
        checked(api_->analysis(&api_->block, nullptr), "encoding");
        checked(api_->add_block(&api_->block), "encoding");
        OggPacket packet;
        while (checked(api_->next_packet(&api_->dsp, &packet), "encoding") == 1) {
            granule_ = packet.granule;
            ogg_->add(ByteView(packet.data, static_cast<std::size_t>(packet.size)), granule_);
        }
    }
}

void VorbisWriter::finish() {
    checked(api_->wrote(&api_->dsp, 0), "the end");  // no more samples
    store();
    if (granule_ != frames_) {
        throw ConvertError("the Vorbis encoder left out the end of the track (" + std::to_string(granule_) + " of " +
                           std::to_string(frames_) + " samples)");
    }
    ogg_->finish();
}

}  // namespace audioconv
