// audioconv: the output formats. Each writes to an OutputFile; the caller commits it.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "file.hpp"
#include "md5.hpp"
#include "ogg.hpp"
#include "resampler.hpp"

namespace audioconv {

using Samples = std::span<const std::int16_t>;  // interleaved

// Takes decoded audio. Format calls come once, before the first write.
class PcmSink {
public:
    virtual ~PcmSink() = default;
    virtual void begin(std::uint32_t sample_rate, std::uint32_t channels) = 0;
    virtual void write(Samples samples) = 0;
    virtual void finish() = 0;
};

// RIFF/WAVE, signed 16-bit little-endian.
class WavWriter final : public PcmSink {
public:
    explicit WavWriter(OutputFile& out) : out_(out) {}
    void begin(std::uint32_t sample_rate, std::uint32_t channels) override;
    void write(Samples samples) override;
    void finish() override;

private:
    OutputFile& out_;
    Bytes scratch_;
};

struct LameApi;

// MP3 through the bundled LAME library, loaded at run time. The first frame is
// LAME's info frame, which tells players how much of the start and end to skip.
class Mp3Writer final : public PcmSink {
public:
    Mp3Writer(OutputFile& out, std::optional<std::uint32_t> bitrate_bps, std::optional<int> quality);
    ~Mp3Writer() override;
    void begin(std::uint32_t sample_rate, std::uint32_t channels) override;
    void write(Samples samples) override;
    void finish() override;

private:
    OutputFile& out_;
    std::optional<std::uint32_t> bitrate_bps_;
    std::optional<int> quality_;
    std::unique_ptr<LameApi> api_;
    void* lame_ = nullptr;
    std::uint32_t channels_ = 0;
    Bytes buffer_;
};

struct OpusApi;

// Ogg Opus through the bundled libopus. Opus has no 44.1 kHz, so that is converted to 48 kHz first.
class OpusWriter final : public PcmSink {
public:
    OpusWriter(OutputFile& out, std::uint32_t serial, std::optional<std::uint32_t> bitrate_bps);
    ~OpusWriter() override;
    void begin(std::uint32_t sample_rate, std::uint32_t channels) override;
    void write(Samples samples) override;
    void finish() override;

private:
    void encode_frames();
    void encode(const float* frame, std::int64_t granule);

    OggWriter ogg_;
    std::optional<std::uint32_t> bitrate_bps_;
    std::unique_ptr<OpusApi> api_;
    void* encoder_ = nullptr;
    std::uint32_t channels_ = 0;
    std::int64_t pre_skip_ = 0;
    std::int64_t encoded_ = 0;  // samples per channel given to the encoder
    std::optional<Resampler> resampler_;
    std::vector<float> scratch_, pending_;
    Bytes packet_;
};

struct VorbisApi;

// Ogg Vorbis through the bundled libvorbis.
class VorbisWriter final : public PcmSink {
public:
    VorbisWriter(OutputFile& out, std::uint32_t serial, std::optional<std::uint32_t> bitrate_bps,
                 std::optional<int> quality);
    ~VorbisWriter() override;
    void begin(std::uint32_t sample_rate, std::uint32_t channels) override;
    void write(Samples samples) override;
    void finish() override;

private:
    void store();

    OutputFile& out_;
    std::uint32_t serial_;
    std::optional<std::uint32_t> bitrate_bps_;
    std::optional<int> quality_;
    std::unique_ptr<VorbisApi> api_;
    std::optional<OggWriter> ogg_;
    std::uint32_t channels_ = 0;
    std::int64_t frames_ = 0;
    std::int64_t granule_ = 0;
};

// FLAC, 16-bit, with an encoder of our own.
class FlacWriter final : public PcmSink {
public:
    explicit FlacWriter(OutputFile& out) : out_(out) {}
    void begin(std::uint32_t sample_rate, std::uint32_t channels) override;
    void write(Samples samples) override;
    void finish() override;

private:
    void encode(Samples samples);

    OutputFile& out_;
    std::uint32_t sample_rate_ = 0, channels_ = 0;
    std::vector<std::int16_t> pending_;
    std::vector<double> window_;
    Md5 md5_;
    std::uint64_t frame_ = 0;
    std::int64_t frames_ = 0;
    std::uint32_t smallest_ = 0, largest_ = 0;
};

// MP4 with one AAC track and the index in front of the audio (faststart).
class M4aWriter {
public:
    struct Track {
        Bytes sample_entry;  // a complete `mp4a` box
        std::uint32_t timescale = 0;
        std::int64_t start_skip = 0;  // encoder start samples hidden by the edit list
    };

    // Reserves room for the index of up to `max_packets` packets and `max_duration_runs`
    // runs of equal packet durations. More than that is an error in finish().
    M4aWriter(OutputFile& out, std::size_t entry_size, std::size_t max_packets, std::size_t max_duration_runs);
    void add(ByteView packet, std::uint32_t duration);
    // `length` is the audible length in timescale units.
    void finish(const Track& track, std::int64_t length);

    std::int64_t total() const { return total_; }

private:
    OutputFile& out_;
    std::uint64_t reserved_;
    std::uint64_t mdat_start_;
    std::vector<std::uint32_t> sizes_;
    std::vector<std::uint64_t> chunks_;
    struct Run {
        std::uint32_t count, duration;
    };
    std::vector<Run> runs_;
    std::int64_t total_ = 0;
};

// The `mp4a` box for AAC described by an AudioSpecificConfig.
Bytes aac_sample_entry(ByteView config, std::uint32_t sample_rate, std::uint32_t channels, std::uint32_t bitrate_bps);

}  // namespace audioconv
