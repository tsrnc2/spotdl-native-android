#include "resampler.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>

namespace audioconv {
namespace {

// 64 weights and this window put errors about 90 dB below the signal and keep everything up to
// 19.6 kHz of a 44.1 kHz track. Opus itself ends at 20 kHz.
constexpr int kTaps = 64;
constexpr double kBeta = 9.0;
constexpr double kCutoff = 0.98;  // of the lower of the two Nyquist frequencies

double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; term > sum * 1e-17; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

}  // namespace

Resampler::Resampler(std::uint32_t from, std::uint32_t to, std::uint32_t channels)
    : step_(from / std::gcd(from, to)), phases_(to / std::gcd(from, to)), channels_(channels) {
    // Going down, the filter gets longer in the same measure as its band gets narrower.
    const double narrower = std::max(1.0, static_cast<double>(from) / to);
    taps_ = 2 * static_cast<std::int64_t>(std::ceil(kTaps / 2 * narrower));
    const double half = static_cast<double>(taps_) / 2, cutoff = kCutoff / narrower;
    weights_.resize(static_cast<std::size_t>(phases_ * taps_));
    std::vector<double> row(static_cast<std::size_t>(taps_));
    for (std::int64_t phase = 0; phase < phases_; ++phase) {
        const double fraction = static_cast<double>(phase) / static_cast<double>(phases_);
        for (std::int64_t i = 0; i < taps_; ++i) {
            const double x = static_cast<double>(i) - (half - 1) - fraction;  // distance in input samples
            const double angle = std::numbers::pi * cutoff * x, edge = x / half;
            const double window = bessel_i0(kBeta * std::sqrt(std::max(0.0, 1 - edge * edge)));
            row[static_cast<std::size_t>(i)] = (x == 0 ? 1.0 : std::sin(angle) / angle) * window;
        }
        // Every phase passes a constant unchanged.
        const double sum = std::accumulate(row.begin(), row.end(), 0.0);
        std::transform(row.begin(), row.end(), weights_.begin() + phase * taps_,
                       [sum](double weight) { return static_cast<float>(weight / sum); });
    }
    // Silence in front of the track, for the first outputs.
    first_ = -(taps_ / 2 - 1);
    input_.assign(static_cast<std::size_t>(-first_) * channels_, 0.0f);
}

void Resampler::process(std::span<const float> in, std::vector<float>& out) {
    input_.insert(input_.end(), in.begin(), in.end());
    received_ += static_cast<std::int64_t>(in.size() / channels_);
    produce(out, std::numeric_limits<std::int64_t>::max());
}

void Resampler::finish(std::vector<float>& out) {
    const std::int64_t end = (received_ * phases_ + step_ / 2) / step_;
    // Silence behind the track. The last output can lie half a step past the last input.
    input_.resize(input_.size() + static_cast<std::size_t>(taps_ + step_ / phases_ + 1) * channels_, 0.0f);
    produce(out, end);
}

void Resampler::produce(std::vector<float>& out, std::int64_t end) {
    const std::int64_t available = first_ + static_cast<std::int64_t>(input_.size() / channels_);
    std::int64_t start = first_;
    for (; produced_ < end; ++produced_) {
        const std::int64_t at = produced_ * step_;
        start = at / phases_ - (taps_ / 2 - 1);
        if (start + taps_ > available) break;
        const float* weights = weights_.data() + at % phases_ * taps_;
        const float* frames = input_.data() + (start - first_) * channels_;
        if (channels_ == 2) {
            float left = 0, right = 0;
            for (std::int64_t i = 0; i < taps_; ++i) {
                left += weights[i] * frames[2 * i];
                right += weights[i] * frames[2 * i + 1];
            }
            out.push_back(left);
            out.push_back(right);
        } else {
            for (std::uint32_t channel = 0; channel < channels_; ++channel) {
                float sum = 0;
                for (std::int64_t i = 0; i < taps_; ++i) sum += weights[i] * frames[i * channels_ + channel];
                out.push_back(sum);
            }
        }
    }
    // Frames that no later output needs.
    const std::int64_t used = std::clamp<std::int64_t>(start - first_, 0, available - first_);
    input_.erase(input_.begin(), input_.begin() + used * channels_);
    first_ += used;
}

}  // namespace audioconv
