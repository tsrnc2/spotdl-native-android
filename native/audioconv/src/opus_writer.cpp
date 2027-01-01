#include <algorithm>

#include "library.hpp"
#include "writers.hpp"

namespace audioconv {

// The part of libopus's public interface used here (opus.h, opus_defines.h). The library is the
// app's own libopus.so (BSD).
struct OpusApi {
    using Handle = void*;
    Handle (*create)(std::int32_t, int, int, int*);
    void (*destroy)(Handle);
    int (*ctl)(Handle, int, ...);
    std::int32_t (*encode)(Handle, const float*, int, unsigned char*, std::int32_t);

    OpusApi() {
        const Library library("the Opus encoder", "libopus.so", "libopus.so.0");
        library.load(create, "opus_encoder_create");
        library.load(destroy, "opus_encoder_destroy");
        library.load(ctl, "opus_encoder_ctl");
        library.load(encode, "opus_encode_float");
    }
};

namespace {

constexpr int kApplicationAudio = 2049;
constexpr int kSetBitrate = 4002, kSetVbr = 4006, kSetComplexity = 4010, kSetVbrConstraint = 4020, kGetLookahead = 4027;

constexpr std::uint32_t kRate = 48000;
constexpr std::int64_t kFrame = 960;  // 20 ms
constexpr std::uint32_t kMaxBitrate = 510'000;
constexpr std::size_t kMaxPacket = 4000;  // what libopus recommends as room for one packet

void checked(int result, const char* what) {
    if (result < 0) throw ConvertError(std::string("the Opus encoder failed: ") + what);
}

}  // namespace

OpusWriter::OpusWriter(OutputFile& out, std::uint32_t serial, std::optional<std::uint32_t> bitrate_bps)
    : ogg_(out, serial, kRate), bitrate_bps_(bitrate_bps), api_(std::make_unique<OpusApi>()) {}

OpusWriter::~OpusWriter() {
    if (encoder_) api_->destroy(encoder_);
}

void OpusWriter::begin(std::uint32_t sample_rate, std::uint32_t channels) {
    channels_ = channels;
    if (sample_rate != kRate) resampler_.emplace(sample_rate, kRate, channels);
    int error = 0;
    encoder_ = api_->create(static_cast<std::int32_t>(kRate), static_cast<int>(channels), kApplicationAudio, &error);
    if (!encoder_) throw ConvertError("the Opus encoder failed: start");
    // FFmpeg's settings: 96k for stereo and 64k for mono if no bitrate is given, free variable bitrate.
    const std::uint32_t bitrate = std::min(bitrate_bps_.value_or(channels == 1 ? 64'000 : 96'000), kMaxBitrate);
    checked(api_->ctl(encoder_, kSetBitrate, static_cast<std::int32_t>(bitrate)), "bitrate");
    checked(api_->ctl(encoder_, kSetVbr, std::int32_t{1}), "variable bitrate");
    checked(api_->ctl(encoder_, kSetVbrConstraint, std::int32_t{0}), "variable bitrate");
    checked(api_->ctl(encoder_, kSetComplexity, std::int32_t{10}), "complexity");
    std::int32_t lookahead = 0;
    checked(api_->ctl(encoder_, kGetLookahead, &lookahead), "start samples");
    pre_skip_ = lookahead;
    ogg_.add(opus_head(channels, static_cast<std::uint32_t>(lookahead), sample_rate), 0);
    ogg_.end_page();
    ogg_.add(opus_tags(), 0);
    ogg_.end_page();
}

void OpusWriter::write(Samples samples) {
    scratch_.resize(samples.size());
    std::transform(samples.begin(), samples.end(), scratch_.begin(),
                   [](std::int16_t sample) { return static_cast<float>(sample) / 32768.0f; });
    if (resampler_) {
        resampler_->process(scratch_, pending_);
    } else {
        pending_.insert(pending_.end(), scratch_.begin(), scratch_.end());
    }
    encode_frames();
}

void OpusWriter::encode_frames() {
    const std::size_t frame = static_cast<std::size_t>(kFrame) * channels_;
    std::size_t at = 0;
    for (; pending_.size() - at >= frame; at += frame) encode(pending_.data() + at, encoded_ + kFrame);
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(at));
}

void OpusWriter::encode(const float* frame, std::int64_t granule) {
    packet_.resize(kMaxPacket);
    const std::int32_t size =
        api_->encode(encoder_, frame, static_cast<int>(kFrame), packet_.data(), static_cast<std::int32_t>(kMaxPacket));
    checked(size, "encoding");
    encoded_ += kFrame;
    ogg_.add(ByteView(packet_).first(static_cast<std::size_t>(size)), granule);
}

void OpusWriter::finish() {
    if (resampler_) resampler_->finish(pending_);
    encode_frames();
    // Silence pushes the last samples out of the encoder. The position of the last page says where
    // the track really ends, and players cut the rest.
    const std::int64_t end = pre_skip_ + encoded_ + static_cast<std::int64_t>(pending_.size() / channels_);
    while (encoded_ < end) {
        pending_.resize(static_cast<std::size_t>(kFrame) * channels_, 0.0f);
        encode(pending_.data(), std::min(encoded_ + kFrame, end));
        pending_.clear();
    }
    ogg_.finish();
}

}  // namespace audioconv
