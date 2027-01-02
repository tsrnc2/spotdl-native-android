#include <dlfcn.h>

#include <algorithm>
#include <iterator>

#include "writers.hpp"

namespace audioconv {

// The part of LAME 3.100's public interface used here (lame.h). The library is
// the app's own libmp3lame.so (LGPL) and stays a separate, replaceable file.
struct LameApi {
    using Handle = void*;
    Handle (*init)();
    int (*close)(Handle);
    int (*set_in_samplerate)(Handle, int);
    int (*set_out_samplerate)(Handle, int);
    int (*set_num_channels)(Handle, int);
    int (*set_mode)(Handle, int);
    int (*set_brate)(Handle, int);
    int (*set_vbr)(Handle, int);
    int (*set_vbr_quality)(Handle, float);
    int (*set_write_vbr_tag)(Handle, int);
    int (*init_params)(Handle);
    int (*encode_interleaved)(Handle, std::int16_t*, int, unsigned char*, int);
    int (*encode)(Handle, const std::int16_t*, const std::int16_t*, int, unsigned char*, int);
    int (*flush)(Handle, unsigned char*, int);
    std::size_t (*lametag_frame)(Handle, unsigned char*, std::size_t);

    LameApi() {
#ifdef __ANDROID__
        const char* name = "libmp3lame.so";
#else
        const char* name = "libmp3lame.so.0";
#endif
        void* library = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (!library) {
            const char* why = ::dlerror();
            throw ConvertError(std::string("cannot load the MP3 encoder: ") + (why ? why : name),
                               ExitCode::NotAvailable);
        }
        load(library, init, "lame_init");
        load(library, close, "lame_close");
        load(library, set_in_samplerate, "lame_set_in_samplerate");
        load(library, set_out_samplerate, "lame_set_out_samplerate");
        load(library, set_num_channels, "lame_set_num_channels");
        load(library, set_mode, "lame_set_mode");
        load(library, set_brate, "lame_set_brate");
        load(library, set_vbr, "lame_set_VBR");
        load(library, set_vbr_quality, "lame_set_VBR_quality");
        load(library, set_write_vbr_tag, "lame_set_bWriteVbrTag");
        load(library, init_params, "lame_init_params");
        load(library, encode_interleaved, "lame_encode_buffer_interleaved");
        load(library, encode, "lame_encode_buffer");
        load(library, flush, "lame_encode_flush");
        load(library, lametag_frame, "lame_get_lametag_frame");
    }

private:
    template <typename Function>
    static void load(void* library, Function& function, const char* name) {
        function = reinterpret_cast<Function>(::dlsym(library, name));
        if (!function) throw ConvertError(std::string("the MP3 encoder has no ") + name, ExitCode::NotAvailable);
    }
};

namespace {

constexpr int kJointStereo = 1, kMono = 3;  // MPEG_mode
constexpr int kVbrDefault = 4;              // vbr_mtrh
constexpr std::size_t kFramesPerCall = 8192;

int checked(int result, const char* what) {
    if (result < 0) throw ConvertError(std::string("the MP3 encoder failed: ") + what);
    return result;
}

}  // namespace

Mp3Writer::Mp3Writer(OutputFile& out, std::optional<std::uint32_t> bitrate_bps, std::optional<int> quality)
    : out_(out), bitrate_bps_(bitrate_bps), quality_(quality), api_(std::make_unique<LameApi>()) {}

Mp3Writer::~Mp3Writer() {
    if (lame_) api_->close(lame_);
}

void Mp3Writer::begin(std::uint32_t sample_rate, std::uint32_t channels) {
    channels_ = channels;
    lame_ = api_->init();
    if (!lame_) throw ConvertError("the MP3 encoder failed: init");
    const int rate = static_cast<int>(sample_rate);
    static constexpr int kMp3Rates[] = {48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};
    checked(api_->set_in_samplerate(lame_, rate), "sample rate");
    // Keep the source's rate, as FFmpeg does. LAME resamples from rates MP3 does not have.
    const bool same = std::find(std::begin(kMp3Rates), std::end(kMp3Rates), rate) != std::end(kMp3Rates);
    checked(api_->set_out_samplerate(lame_, same ? rate : rate == 88200 ? 44100 : rate < 8000 ? 8000 : 48000),
            "sample rate");
    checked(api_->set_num_channels(lame_, static_cast<int>(channels)), "channels");
    checked(api_->set_mode(lame_, channels == 1 ? kMono : kJointStereo), "channel mode");
    if (quality_) {
        checked(api_->set_vbr(lame_, kVbrDefault), "variable bitrate");
        checked(api_->set_vbr_quality(lame_, static_cast<float>(*quality_)), "variable bitrate quality");
    } else {
        checked(api_->set_brate(lame_, static_cast<int>(std::max(bitrate_bps_.value_or(128'000), 8'000u) / 1000)), "bitrate");
    }
    checked(api_->set_write_vbr_tag(lame_, 1), "info frame");
    checked(api_->init_params(lame_), "settings");
    buffer_.resize(kFramesPerCall * 5 / 4 + 7200);
}

void Mp3Writer::write(Samples samples) {
    while (!samples.empty()) {
        const std::size_t frames = std::min(samples.size() / channels_, kFramesPerCall);
        const int count = static_cast<int>(frames), room = static_cast<int>(buffer_.size());
        // LAME's interleaved call takes a non-const pointer but only reads it.
        auto* pcm = const_cast<std::int16_t*>(samples.data());
        const int size = channels_ == 1 ? api_->encode(lame_, pcm, pcm, count, buffer_.data(), room)
                                        : api_->encode_interleaved(lame_, pcm, count, buffer_.data(), room);
        out_.write(ByteView(buffer_).first(static_cast<std::size_t>(checked(size, "encoding"))));
        samples = samples.subspan(frames * channels_);
    }
}

void Mp3Writer::finish() {
    const int size = checked(api_->flush(lame_, buffer_.data(), static_cast<int>(buffer_.size())), "last frames");
    out_.write(ByteView(buffer_).first(static_cast<std::size_t>(size)));
    // Replace the placeholder info frame at the start with the final one.
    const std::size_t tag = api_->lametag_frame(lame_, buffer_.data(), buffer_.size());
    if (tag == 0 || tag > buffer_.size()) throw ConvertError("the MP3 encoder failed: info frame");
    out_.write_at(0, ByteView(buffer_).first(tag));
}

}  // namespace audioconv
