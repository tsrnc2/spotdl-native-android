// audioconv: sample rate conversion for Opus, which knows 48 kHz but not 44.1 kHz.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace audioconv {

// A windowed-sinc filter with its own set of weights for every position an output sample can have
// between two input samples. Output sample m lies exactly at input position m * from / to, so the
// sound is neither shifted nor does it drift. Frames are interleaved.
class Resampler {
public:
    Resampler(std::uint32_t from, std::uint32_t to, std::uint32_t channels);

    // Appends to `out` what can be calculated from the input so far.
    void process(std::span<const float> in, std::vector<float>& out);
    // Appends the rest. In total n input frames give n * to / from frames, rounded to nearest.
    void finish(std::vector<float>& out);

private:
    void produce(std::vector<float>& out, std::int64_t end);

    std::int64_t step_, phases_;  // from / to in lowest terms
    std::uint32_t channels_;
    std::int64_t taps_;           // weights per phase, even
    std::vector<float> weights_;  // phases_ rows of taps_
    std::vector<float> input_;    // frames from first_ on
    std::int64_t first_;          // input frame number of input_[0]; starts below zero
    std::int64_t received_ = 0;
    std::int64_t produced_ = 0;
};

}  // namespace audioconv
