// A FLAC encoder for 16-bit mono and stereo (RFC 9639, within its "streamable subset").
//
// Per block of 4,096 samples and channel it tries a constant, the five fixed predictors and one
// linear predictor of up to 8 weights, and codes what the predictor misses with Rice codes. The
// choices only affect the size: every kind of block decodes to exactly the samples given.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>

#include "writers.hpp"

namespace audioconv {
namespace {

constexpr std::size_t kBlock = 4096;
constexpr int kMaxOrder = 8;
constexpr int kPrecision = 14;  // bits per weight, with sign
constexpr int kMaxShift = 15;
constexpr int kMaxPartitionOrder = 6;
constexpr std::uint32_t kMaxRice = 14;  // 15 means "not coded" and is not used
constexpr std::int64_t kResidualLimit = std::int64_t{1} << 30;
constexpr std::size_t kStreamInfo = 34;
constexpr std::size_t kSubframeHeader = 8;

using Signal = std::vector<std::int32_t>;

class BitWriter {
public:
    void put(std::uint64_t value, unsigned count) {  // count <= 32
        pending_ = pending_ << count | (value & ((std::uint64_t{1} << count) - 1));
        pending_bits_ += count;
        for (; pending_bits_ >= 8; pending_bits_ -= 8) {
            bytes_.push_back(static_cast<std::uint8_t>(pending_ >> (pending_bits_ - 8)));
        }
    }
    void put_signed(std::int64_t value, unsigned count) { put(static_cast<std::uint64_t>(value), count); }
    void rice(std::int32_t value, unsigned parameter) {
        const std::uint32_t folded = static_cast<std::uint32_t>(value) << 1 ^ static_cast<std::uint32_t>(value >> 31);
        std::uint32_t zeros = folded >> parameter;
        for (; zeros >= 32; zeros -= 32) put(0, 32);
        put(1, zeros + 1);
        put(folded, parameter);
    }
    void align() {
        if (pending_bits_ > 0) put(0, 8 - pending_bits_);
    }
    Bytes& bytes() { return bytes_; }  // whole ones only

private:
    Bytes bytes_;
    std::uint64_t pending_ = 0;
    unsigned pending_bits_ = 0;
};

template <typename Word, Word Polynomial>
Word crc(ByteView data) {
    constexpr int kTop = sizeof(Word) * 8 - 1;
    static constexpr auto kTable = [] {
        std::array<Word, 256> table{};
        for (unsigned i = 0; i < 256; ++i) {
            unsigned value = i << (kTop - 7);
            for (int bit = 0; bit < 8; ++bit) value = value << 1 ^ (value >> kTop & 1u ? unsigned{Polynomial} : 0u);
            table[i] = static_cast<Word>(value);
        }
        return table;
    }();
    Word value = 0;
    for (const std::uint8_t byte : data) {
        value = static_cast<Word>(unsigned{value} << 8 ^ kTable[(unsigned{value} >> (kTop - 7) ^ byte) & 0xFF]);
    }
    return value;
}

// How the samples of one channel are written.
struct Subframe {
    enum Kind { Constant, Verbatim, Fixed, Linear } kind = Verbatim;
    const Signal* signal = nullptr;
    unsigned sample_bits = 16;
    int order = 0;
    int shift = 0;
    std::array<std::int32_t, kMaxOrder> weights{};
    Signal residual;  // from sample `order` on
    int partition_order = 0;
    std::vector<std::uint32_t> parameters;
    std::uint64_t bits = 0;

    Subframe() = default;
    Subframe(Kind kind_, const Signal& signal_, unsigned sample_bits_)
        : kind(kind_), signal(&signal_), sample_bits(sample_bits_), bits(kSubframeHeader + sample_bits_) {}
};

// Splits the residual into 2^n parts with a Rice parameter each, and counts the exact size.
std::uint64_t plan_rice(Subframe& frame, std::size_t length) {
    const auto order = static_cast<std::size_t>(frame.order);
    int finest = 0;
    while (finest < kMaxPartitionOrder && length % (std::size_t{2} << finest) == 0 &&
           length >> (finest + 1) > order) {
        ++finest;
    }
    const auto folded = [](std::int32_t value) {
        return static_cast<std::uint32_t>(value) << 1 ^ static_cast<std::uint32_t>(value >> 31);
    };
    // sums[k][part] is what the values of a part add up to after losing their last k bits. Only the
    // parameters near the average size of a value can be the best for any part, at any level.
    std::array<std::vector<std::uint64_t>, kMaxRice + 1> sums;
    const auto add_up = [&](std::uint32_t k) {
        sums[k].resize(std::size_t{1} << finest);
        const std::size_t size = length >> finest;
        for (std::size_t part = 0, at = 0; part < sums[k].size(); ++part) {
            std::uint64_t sum = 0;
            for (const std::size_t end = (part + 1) * size - order; at < end; ++at) sum += folded(frame.residual[at]) >> k;
            sums[k][part] = sum;
        }
    };
    add_up(0);
    const auto [smallest, largest] = std::minmax_element(sums[0].begin(), sums[0].end());
    const auto near = [&](std::uint64_t sum) { return std::bit_width(sum / (length >> finest)); };
    const auto from = static_cast<std::uint32_t>(std::clamp<int>(near(*smallest) - 2, 0, kMaxRice));
    const auto to = static_cast<std::uint32_t>(std::clamp<int>(near(*largest) + 1, 0, kMaxRice));
    for (std::uint32_t k = std::max(from, 1u); k <= to; ++k) add_up(k);

    std::uint64_t best = UINT64_MAX;
    for (int level = finest; level >= 0; --level) {
        const std::size_t parts = std::size_t{1} << level;
        std::vector<std::uint32_t> parameters(parts);
        std::uint64_t total = 2 + 4;
        for (std::size_t part = 0; part < parts; ++part) {
            const std::uint64_t count = (length >> level) - (part == 0 ? order : 0);
            std::uint64_t cheapest = UINT64_MAX;
            for (std::uint32_t k = from; k <= to; ++k) {
                const std::uint64_t cost = count * (k + 1) + sums[k][part];
                if (cost < cheapest) {
                    cheapest = cost;
                    parameters[part] = k;
                }
            }
            total += 4 + cheapest;
        }
        if (total < best) {
            best = total;
            frame.partition_order = level;
            frame.parameters = std::move(parameters);
        }
        for (std::uint32_t k = from; k <= to; ++k) {
            for (std::size_t part = 0; part + 1 < parts; part += 2) sums[k][part / 2] = sums[k][part] + sums[k][part + 1];
        }
    }
    return best;
}

// The fixed predictor whose misses are smallest: differences taken `order` times.
Subframe fixed_subframe(const Signal& signal, unsigned sample_bits) {
    Subframe frame(Subframe::Fixed, signal, sample_bits);
    Signal differences = signal;
    std::uint64_t smallest = UINT64_MAX;
    const int orders = static_cast<int>(std::min<std::size_t>(4, signal.size() - 1));
    for (int order = 0; order <= orders; ++order) {
        if (order > 0) {
            for (std::size_t i = signal.size() - 1; i >= static_cast<std::size_t>(order); --i) differences[i] -= differences[i - 1];
        }
        std::uint64_t sum = 0;
        for (std::size_t i = static_cast<std::size_t>(orders); i < signal.size(); ++i) {
            sum += static_cast<std::uint64_t>(std::abs(differences[i]));
        }
        if (sum < smallest) {
            smallest = sum;
            frame.order = order;
            frame.residual.assign(differences.begin() + order, differences.end());
        }
    }
    frame.bits = kSubframeHeader + static_cast<std::uint64_t>(frame.order) * sample_bits + plan_rice(frame, signal.size());
    return frame;
}

// Levinson-Durbin on the windowed signal. False when that gives nothing usable.
bool linear_subframe(const Signal& signal, unsigned sample_bits, const std::vector<double>& window, Subframe& frame) {
    const std::size_t length = signal.size();
    if (length < 64) return false;
    frame = Subframe(Subframe::Linear, signal, sample_bits);
    std::vector<double> shaped(length);
    for (std::size_t i = 0; i < length; ++i) shaped[i] = window[i] * signal[i];
    std::array<double, kMaxOrder + 1> correlation{};
    for (std::size_t lag = 0; lag < correlation.size(); ++lag) {
        for (std::size_t i = lag; i < length; ++i) correlation[lag] += shaped[i] * shaped[i - lag];
    }
    double error = correlation[0];
    if (error <= 0) return false;
    std::array<double, kMaxOrder> weights{}, chosen{};
    double fewest = HUGE_VAL;
    for (int order = 1; order <= kMaxOrder; ++order) {
        double reflection = correlation[static_cast<std::size_t>(order)];
        for (int i = 0; i < order - 1; ++i) reflection -= weights[i] * correlation[static_cast<std::size_t>(order - 1 - i)];
        reflection /= error;
        const auto before = weights;
        weights[order - 1] = reflection;
        for (int i = 0; i < order - 1; ++i) weights[i] = before[i] - reflection * before[order - 2 - i];
        error *= 1 - reflection * reflection;
        if (!(error > 0)) break;  // perfectly predictable: the fixed predictors do as well
        // However good the prediction is, rounding it to whole samples leaves an error of 1/12.
        const double per_sample = 0.5 * std::log2(1 + 12 * error / static_cast<double>(length));
        const double bits = per_sample * static_cast<double>(length) + order * static_cast<double>(sample_bits + kPrecision);
        if (bits < fewest) {
            fewest = bits;
            frame.order = order;
            chosen = weights;
        }
    }
    if (frame.order == 0) return false;

    double largest = 0;
    for (int i = 0; i < frame.order; ++i) largest = std::max(largest, std::fabs(chosen[i]));
    int exponent = 0;
    std::frexp(largest, &exponent);
    frame.shift = std::min(kPrecision - 1 - exponent, kMaxShift);
    if (!(largest > 0) || frame.shift < 0) return false;
    constexpr long kLimit = 1L << (kPrecision - 1);
    double rest = 0;  // rounding errors are carried on to the next weight
    for (int i = 0; i < frame.order; ++i) {
        rest += std::ldexp(chosen[i], frame.shift);
        const long rounded = std::clamp(std::lround(rest), -kLimit, kLimit - 1);
        rest -= static_cast<double>(rounded);
        frame.weights[i] = static_cast<std::int32_t>(rounded);
    }

    const auto order = static_cast<std::size_t>(frame.order);
    frame.residual.resize(length - order);
    for (std::size_t i = order; i < length; ++i) {
        std::int64_t sum = 0;
        for (std::size_t j = 0; j < order; ++j) sum += std::int64_t{frame.weights[j]} * signal[i - 1 - j];
        const std::int64_t missed = signal[i] - (sum >> frame.shift);
        if (missed >= kResidualLimit || missed <= -kResidualLimit) return false;
        frame.residual[i - order] = static_cast<std::int32_t>(missed);
    }
    frame.bits = kSubframeHeader + order * (sample_bits + kPrecision) + 4 + 5 + plan_rice(frame, length);
    return true;
}

Subframe best_subframe(const Signal& signal, unsigned sample_bits, const std::vector<double>& window) {
    if (std::all_of(signal.begin(), signal.end(), [&](std::int32_t sample) { return sample == signal[0]; })) {
        return {Subframe::Constant, signal, sample_bits};
    }
    Subframe best = fixed_subframe(signal, sample_bits), linear;
    if (linear_subframe(signal, sample_bits, window, linear) && linear.bits < best.bits) best = std::move(linear);
    Subframe verbatim(Subframe::Verbatim, signal, sample_bits);
    verbatim.bits = kSubframeHeader + signal.size() * sample_bits;
    return best.bits < verbatim.bits ? best : verbatim;
}

void write_subframe(BitWriter& out, const Subframe& frame) {
    const Signal& signal = *frame.signal;
    const auto order = static_cast<std::size_t>(frame.order);
    switch (frame.kind) {
        case Subframe::Constant:
            out.put(0b00000000, 8);
            out.put_signed(signal[0], frame.sample_bits);
            return;
        case Subframe::Verbatim:
            out.put(0b00000010, 8);
            for (const std::int32_t sample : signal) out.put_signed(sample, frame.sample_bits);
            return;
        case Subframe::Fixed: out.put(0b00010000 | order << 1, 8); break;
        case Subframe::Linear: out.put(0b01000000 | (order - 1) << 1, 8); break;
    }
    for (std::size_t i = 0; i < order; ++i) out.put_signed(signal[i], frame.sample_bits);
    if (frame.kind == Subframe::Linear) {
        out.put(kPrecision - 1, 4);
        out.put_signed(frame.shift, 5);
        for (std::size_t i = 0; i < order; ++i) out.put_signed(frame.weights[i], kPrecision);
    }
    out.put(0, 2);  // 4-bit Rice parameters
    out.put(static_cast<unsigned>(frame.partition_order), 4);
    std::size_t at = 0;
    for (std::size_t part = 0; part < frame.parameters.size(); ++part) {
        out.put(frame.parameters[part], 4);
        const std::size_t end = (part + 1) * (signal.size() >> frame.partition_order) - order;
        for (; at < end; ++at) out.rice(frame.residual[at], frame.parameters[part]);
    }
}

// Flat in the middle half, falling to zero like a cosine at both ends (Tukey).
std::vector<double> make_window(std::size_t length) {
    std::vector<double> window(length, 1.0);
    const std::size_t edge = length / 4;
    for (std::size_t i = 0; i < edge; ++i) {
        window[i] = window[length - 1 - i] = 0.5 - 0.5 * std::cos(std::numbers::pi * (static_cast<double>(i) + 0.5) / static_cast<double>(edge));
    }
    return window;
}

// The frame header's code for a sample rate, and up to 16 bits that follow it at the end of the header.
struct RateCode {
    unsigned code = 0;
    unsigned extra_bits = 0;
};
RateCode rate_code(std::uint32_t rate) {
    static constexpr std::uint32_t kRates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    for (unsigned code = 1; code < std::size(kRates); ++code) {
        if (kRates[code] == rate) return {code, 0};
    }
    return rate <= 0xFFFF ? RateCode{13, 16} : RateCode{0, 0};  // 0: see the start of the file
}

// UTF-8's scheme, which FLAC extends to larger numbers.
void put_frame_number(Bytes& out, std::uint64_t number) {
    if (number < 0x80) return put_u8(out, number);
    int more = 1;
    while (number >> (6 * more + 6 - more) != 0) ++more;
    put_u8(out, (0xFF00u >> (more + 1) & 0xFF) | number >> (6 * more));
    while (more-- > 0) put_u8(out, 0x80 | (number >> (6 * more) & 0x3F));
}

}  // namespace

void FlacWriter::begin(std::uint32_t sample_rate, std::uint32_t channels) {
    if (sample_rate >= 1u << 20) throw ConvertError("this sample rate does not fit a FLAC file", ExitCode::NotAvailable);
    sample_rate_ = sample_rate;
    channels_ = channels;
    window_ = make_window(kBlock);
    Bytes head;
    put_text(head, "fLaC");
    put_u8(head, 0);
    put_uint(head, kStreamInfo, 3);
    head.resize(head.size() + kStreamInfo);  // filled in by finish()
    const Bytes comment = empty_comment();
    put_u8(head, 0x80 | 4);  // the last block before the audio
    put_uint(head, comment.size(), 3);
    put_bytes(head, comment);
    out_.write(head);
}

void FlacWriter::write(Samples samples) {
    // FLAC's MD5 is that of little-endian samples, which is how they lie in memory (media_pipeline.cpp).
    md5_.update({reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size_bytes()});
    pending_.insert(pending_.end(), samples.begin(), samples.end());
    const std::size_t block = kBlock * channels_;
    std::size_t at = 0;
    for (; pending_.size() - at >= block; at += block) encode(Samples(pending_).subspan(at, block));
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(at));
}

void FlacWriter::encode(Samples samples) {
    const std::size_t length = samples.size() / channels_;
    if (window_.size() != length) window_ = make_window(length);
    Signal left(length), right, middle, side;
    for (std::size_t i = 0; i < length; ++i) left[i] = samples[i * channels_];
    std::vector<Subframe> chosen;
    chosen.push_back(best_subframe(left, 16, window_));
    unsigned assignment = 0;  // one channel
    if (channels_ == 2) {
        right.resize(length);
        middle.resize(length);
        side.resize(length);
        for (std::size_t i = 0; i < length; ++i) {
            right[i] = samples[2 * i + 1];
            side[i] = left[i] - right[i];
            middle[i] = (left[i] + right[i]) >> 1;
        }
        Subframe l = std::move(chosen[0]), r = best_subframe(right, 16, window_), m = best_subframe(middle, 16, window_),
                 s = best_subframe(side, 17, window_);
        const std::uint64_t sizes[] = {l.bits + r.bits, l.bits + s.bits, s.bits + r.bits, m.bits + s.bits};
        const auto best = std::min_element(std::begin(sizes), std::end(sizes)) - std::begin(sizes);
        static constexpr unsigned kAssignments[] = {1, 8, 9, 10};
        assignment = kAssignments[best];
        chosen.clear();
        chosen.push_back(std::move(best == 2 ? s : best == 3 ? m : l));
        chosen.push_back(std::move(best == 0 || best == 2 ? r : s));
    }

    const RateCode rate = rate_code(sample_rate_);
    BitWriter out;
    put_u16(out.bytes(), 0xFFF8);  // every block but the last has the same size
    put_u8(out.bytes(), (length == kBlock ? 12u : 7u) << 4 | rate.code);
    put_u8(out.bytes(), assignment << 4 | 4u << 1);  // 16 bits
    put_frame_number(out.bytes(), frame_++);
    if (length != kBlock) put_u16(out.bytes(), length - 1);
    if (rate.extra_bits) put_u16(out.bytes(), sample_rate_);
    put_u8(out.bytes(), crc<std::uint8_t, 0x07>(out.bytes()));
    for (const Subframe& subframe : chosen) write_subframe(out, subframe);
    out.align();
    put_u16(out.bytes(), crc<std::uint16_t, 0x8005>(out.bytes()));
    out_.write(out.bytes());

    const auto size = static_cast<std::uint32_t>(out.bytes().size());
    smallest_ = frame_ == 1 ? size : std::min(smallest_, size);
    largest_ = std::max(largest_, size);
    frames_ += static_cast<std::int64_t>(length);
}

void FlacWriter::finish() {
    if (!pending_.empty()) encode(pending_);
    Bytes info;
    put_u16(info, kBlock);
    put_u16(info, kBlock);
    put_uint(info, smallest_, 3);
    put_uint(info, largest_, 3);
    put_u64(info, std::uint64_t{sample_rate_} << 44 | std::uint64_t{channels_ - 1} << 41 | std::uint64_t{15} << 36 |
                      static_cast<std::uint64_t>(frames_));
    put_bytes(info, md5_.finish());
    out_.write_at(8, info);
}

}  // namespace audioconv
