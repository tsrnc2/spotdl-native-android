// audioconv: the conversions of step 03 (mp3, m4a, wav).
#pragma once

#include <cstdint>
#include <string>

#include "pipeline.hpp"
#include "writers.hpp"

namespace audioconv {

class MediaPipeline final : public Pipeline {
public:
    // `codec_socket` is the app's codec server; empty when there is none.
    explicit MediaPipeline(std::string codec_socket) : codec_socket_(std::move(codec_socket)) {}
    PipelineResult convert(const ConvertRequest& request, ProgressSink& progress) override;
    std::string codecs() const override;

private:
    std::string codec_socket_;
};

// Passes on the frames [skip, skip + length) of what it is given.
class Trimmer {
public:
    Trimmer(std::int64_t skip, std::int64_t length, std::uint32_t channels)
        : skip_(skip), left_(length), channels_(channels) {}
    Samples cut(Samples samples);
    std::int64_t missing() const { return left_; }

private:
    std::int64_t skip_;
    std::int64_t left_;
    std::uint32_t channels_;
};

}  // namespace audioconv
