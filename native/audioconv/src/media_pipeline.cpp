#include "media_pipeline.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>
#include <new>

#include "codec_client.hpp"
#include "source.hpp"

namespace audioconv {
namespace {

static_assert(std::endian::native == std::endian::little, "PCM is exchanged and written little-endian");

constexpr std::size_t kInputWindow = 64 * 1024;  // compressed bytes queued ahead for the decoder
constexpr std::uint32_t kAacFrame = 1024;
constexpr std::uint32_t kFlushFrames = 4 * kAacFrame;
constexpr std::uint32_t kDefaultAacBitrate = 128'000;  // FFmpeg's default

// m4a from PCM, through Android's AAC encoder.
class AacSink final : public PcmSink {
public:
    AacSink(OutputFile& out, std::string socket, std::uint32_t bitrate_bps, const AudioSource& source)
        : out_(out),
          socket_(std::move(socket)),
          bitrate_bps_(bitrate_bps),
          length_us_(source.length_us()),
          most_frames_(source.most_frames()) {}

    void begin(std::uint32_t sample_rate, std::uint32_t channels) override {
        sample_rate_ = sample_rate;
        channels_ = channels;
        // The most bits an AAC frame can hold.
        bitrate_bps_ = std::min(bitrate_bps_, 6 * sample_rate * channels);
        encoder_.emplace(CodecSession::aac_encoder(socket_, sample_rate, channels, bitrate_bps_));
        // The length is only what the file claims; its packets limit what can really come.
        const std::int64_t frames = std::min(rescale(length_us_, sample_rate, 1'000'000), most_frames_);
        // 64 packets of slack for the encoder's start samples and padding.
        writer_.emplace(out_, 256, static_cast<std::size_t>(frames / kAacFrame + 64), 1);
    }

    void write(Samples samples) override {
        frames_ += static_cast<std::int64_t>(samples.size() / channels_);
        encoder_->queue(ByteView(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size_bytes()));
        encoder_->pump();
        store();
    }

    void finish() override {
        // Silence pushes the last real samples out of the encoder: some Android
        // versions do not empty it at the end. The edit list hides the silence.
        const std::vector<std::int16_t> silence(std::size_t{kFlushFrames} * channels_);
        encoder_->queue(ByteView(reinterpret_cast<const std::uint8_t*>(silence.data()), silence.size() * 2));
        encoder_->queue_end();
        store();
        const auto& format = encoder_->format();
        if (!format) throw ConvertError("the app's AAC encoder produced nothing");
        if (format->sample_rate != sample_rate_ || format->channels != channels_) {
            throw ConvertError("the app's AAC encoder changed the sample rate or channels");
        }
        const std::int64_t needed = format->encoder_delay + frames_;
        if (writer_->total() < needed) {
            throw ConvertError("the app's AAC encoder left out the end of the track (" +
                               std::to_string(writer_->total()) + " of " + std::to_string(needed) + " samples)");
        }
        const M4aWriter::Track track{aac_sample_entry(format->config, sample_rate_, channels_, bitrate_bps_),
                                     sample_rate_, format->encoder_delay};
        writer_->finish(track, frames_);
    }

private:
    void store() {
        bool needs_input = false;
        while (auto packet = encoder_->receive(needs_input)) {
            // Packets that hold nothing but the silence of finish() are left out.
            if (writer_->total() >= encoder_->format()->encoder_delay + frames_) continue;
            writer_->add(*packet, kAacFrame);
        }
    }

    OutputFile& out_;
    std::string socket_;
    std::uint32_t bitrate_bps_;
    std::int64_t length_us_;
    std::int64_t most_frames_;
    std::uint32_t sample_rate_ = 0, channels_ = 0;
    std::int64_t frames_ = 0;
    std::optional<CodecSession> encoder_;
    std::optional<M4aWriter> writer_;
};

void copy_m4a(const AudioSource& source, OutputFile& out, ProgressSink& progress) {
    if (source.codec != SourceCodec::Aac) {
        throw ConvertError("only AAC can be copied into an m4a file, and the input is Opus", ExitCode::NotAvailable);
    }
    std::size_t runs = 0;
    for (std::size_t i = 0; i < source.packets.size(); ++i) {
        runs += i == 0 || source.packets[i].duration != source.packets[i - 1].duration;
    }
    M4aWriter writer(out, source.mp4_sample_entry.size(), source.packets.size(), runs);
    for (std::size_t i = 0; i < source.packets.size(); ++i) {
        writer.add(source.read_packet(i), source.packets[i].duration);
        progress.advance(rescale(writer.total(), 1'000'000, source.timescale));
    }
    writer.finish({source.mp4_sample_entry, source.timescale, source.start_skip}, source.length);
}

void decode(const AudioSource& source, const std::string& socket, PcmSink& sink, ProgressSink& progress) {
    CodecSession decoder = CodecSession::decoder(socket, source);
    std::size_t next = 0;
    std::optional<Trimmer> trimmer;
    std::uint32_t rate = 0, channels = 0;
    std::int64_t expected = 0;
    std::vector<std::int16_t> pcm;

    while (true) {
        while (next < source.packets.size() && decoder.queued() < kInputWindow) {
            decoder.queue(source.read_packet(next++));
        }
        if (next == source.packets.size()) decoder.queue_end();

        bool needs_input = false;
        const std::optional<Bytes> data = decoder.receive(needs_input);
        if (!data) {
            if (needs_input) continue;
            break;
        }
        if (!trimmer) {
            rate = decoder.format()->sample_rate;
            channels = decoder.format()->channels;
            if (channels > 2) throw ConvertError("tracks with more than two channels", ExitCode::NotAvailable);
            expected = rescale(source.length, rate, source.timescale);
            // The Opus decoder drops the start samples itself.
            const std::int64_t skip =
                source.codec == SourceCodec::Opus ? 0 : rescale(source.start_skip, rate, source.timescale);
            trimmer.emplace(skip, expected, channels);
            sink.begin(rate, channels);
        }
        if (data->size() % (2 * channels) != 0) throw ConvertError("the app's decoder sent half a sample");
        pcm.resize(data->size() / 2);
        std::memcpy(pcm.data(), data->data(), data->size());
        const Samples kept = trimmer->cut(pcm);
        if (kept.empty()) continue;
        sink.write(kept);
        progress.advance(rescale(expected - trimmer->missing(), 1'000'000, rate));
    }
    if (!trimmer) throw ConvertError("the app's decoder produced no audio");
    // A decoder that gives up halfway must not pass as a finished conversion.
    if (trimmer->missing() > rate / 20) {
        throw ConvertError("the app's decoder stopped after " +
                           std::to_string(rescale(expected - trimmer->missing(), 1000, rate)) + " of " +
                           std::to_string(rescale(expected, 1000, rate)) + " ms");
    }
    sink.finish();
}

void copy_opus(const AudioSource& source, OutputFile& out, std::uint32_t serial, ProgressSink& progress) {
    if (source.codec != SourceCodec::Opus) {
        throw ConvertError("only Opus can be copied into an opus file, and the input is AAC", ExitCode::NotAvailable);
    }
    OggWriter ogg(out, serial, source.timescale);
    ogg.add(opus_head(source.config), 0);
    ogg.end_page();
    ogg.add(opus_tags(), 0);
    ogg.end_page();
    // Positions count from the first packet on, start samples included. Players cut what lies past the last one.
    const std::int64_t end = source.start_skip + source.length;
    std::int64_t at = 0;
    for (std::size_t i = 0; i < source.packets.size() && at < end; ++i) {
        const Packet& packet = source.packets[i];
        // Opus allows 2.5 to 120 ms; anything else would make every later position wrong. 48 frames of
        // 1,275 bytes and their sizes are the most one stream can hold (RFC 7845, section 6).
        if (packet.duration == 0 || packet.duration > 5760 || packet.size > 61'440 * source.channels) throw ConvertError("the input file is damaged: Opus packet");
        at += packet.duration;
        ogg.add(source.read_packet(i), std::min(at, end));
        progress.advance(rescale(std::clamp<std::int64_t>(at - source.start_skip, 0, source.length), 1'000'000, source.timescale));
    }
    ogg.finish();
}

// Ogg streams that may be joined into one file need different numbers. The same input gives the same one.
std::uint32_t ogg_serial(const AudioSource& source) {
    Bytes identity;
    put_u64(identity, source.file->size());
    put_u64(identity, source.packets.size());
    put_u64(identity, static_cast<std::uint64_t>(source.length));
    return ogg_crc(identity);
}

}  // namespace

Samples Trimmer::cut(Samples samples) {
    const auto frames = static_cast<std::int64_t>(samples.size() / channels_);
    const std::int64_t skip = std::min(skip_, frames);
    const std::int64_t keep = std::min(left_, frames - skip);
    skip_ -= skip;
    left_ -= keep;
    return samples.subspan(static_cast<std::size_t>(skip) * channels_, static_cast<std::size_t>(keep) * channels_);
}

PipelineResult MediaPipeline::convert(const ConvertRequest& request, ProgressSink& progress) {
    const auto refuse = [&request](const char* why) {
        return PipelineResult{ExitCode::NotAvailable, std::string(why) + " (requested: " +
                                                          std::string(to_string(request.codec)) + " into ." +
                                                          std::string(to_string(request.container)) + ")"};
    };
    if (request.codec == Codec::Aac && request.quality) return refuse("m4a needs a bitrate, not '-q:a'");
    if (request.codec == Codec::Opus && request.quality) return refuse("opus needs a bitrate, not '-q:a'");
    if (request.input.find("://") != std::string::npos) return refuse("the input must be a local file");

    try {
        const AudioSource source = open_source(request.input);
        OutputFile out(request.output);
        progress.begin(source.length_us());
        std::unique_ptr<PcmSink> sink;
        switch (request.codec) {
            case Codec::Copy: break;
            case Codec::Mp3: sink = std::make_unique<Mp3Writer>(out, request.bitrate_bps, request.quality); break;
            case Codec::PcmS16le: sink = std::make_unique<WavWriter>(out); break;
            case Codec::Flac: sink = std::make_unique<FlacWriter>(out); break;
            case Codec::Opus: sink = std::make_unique<OpusWriter>(out, ogg_serial(source), request.bitrate_bps); break;
            case Codec::Vorbis:
                sink = std::make_unique<VorbisWriter>(out, ogg_serial(source), request.bitrate_bps, request.quality);
                break;
            case Codec::Aac:
                sink = std::make_unique<AacSink>(out, codec_socket_, request.bitrate_bps.value_or(kDefaultAacBitrate),
                                                 source);
                break;
        }
        if (sink) {
            decode(source, codec_socket_, *sink, progress);
        } else if (request.container == Container::Opus) {
            copy_opus(source, out, ogg_serial(source), progress);
        } else {
            copy_m4a(source, out, progress);
        }
        out.commit();
    } catch (const ConvertError& error) {
        return {error.code(), error.what()};
    } catch (const std::bad_alloc&) {
        return {ExitCode::ConversionFailed, "not enough memory"};
    }
    return {};
}

std::string MediaPipeline::codecs() const {
    return "mp3 (LAME), m4a (copy, or Android's AAC encoder), opus (copy, or libopus), ogg (libvorbis), flac, wav";
}

}  // namespace audioconv
