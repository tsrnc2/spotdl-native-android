// The Ogg pages, the FLAC encoder, MD5 and the resampler, each checked by code that shares nothing
// with them. Comparisons with FFmpeg are in convert_test.py.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numbers>
#include <string>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "md5.hpp"
#include "ogg.hpp"
#include "ogg_pages.hpp"
#include "resampler.hpp"
#include "writers.hpp"

using namespace audioconv;

namespace {

// What `write` puts into a file.
template <typename Function>
Bytes written(Function write) {
    const char* dir = std::getenv("TMPDIR");
    std::string path = std::string(dir && *dir ? dir : "/tmp") + "/audioconv-writers-XXXXXX";
    const int fd = ::mkstemp(path.data());
    if (fd >= 0) ::close(fd);
    {
        OutputFile out(path);
        write(out);
        out.commit();
    }
    std::ifstream in(path, std::ios::binary);
    const Bytes data(std::istreambuf_iterator<char>(in), {});
    std::remove(path.c_str());
    return data;
}

std::string hex(ByteView data) {
    std::string out;
    for (const std::uint8_t byte : data) {
        char text[3];
        std::snprintf(text, sizeof text, "%02x", byte);
        out += text;
    }
    return out;
}

std::uint32_t next_random() {
    static std::uint32_t state = 1;
    state = state * 1664525u + 1013904223u;
    return state >> 8;
}

// A plain FLAC decoder after RFC 9639, for what FlacWriter can write.
class FlacReader {
public:
    explicit FlacReader(const Bytes& data) : data_(data) {}

    std::uint32_t rate = 0, channels = 0;
    std::uint64_t total = 0;
    std::string md5;
    std::vector<std::int16_t> samples;
    int kinds[4] = {};        // constant, verbatim, fixed, linear
    int assignments[11] = {};

    bool read() {
        if (bits(32) != 0x664C6143) return false;
        for (bool last = false; !last;) {
            last = bits(1);
            const auto type = bits(7), size = bits(24);
            const std::size_t end = at_ / 8 + size;
            if (type == 0) {
                if (bits(16) != 4096 || bits(16) != 4096) return false;
                smallest_ = bits(24);
                largest_ = bits(24);
                rate = static_cast<std::uint32_t>(bits(20));
                channels = static_cast<std::uint32_t>(bits(3)) + 1;
                if (bits(5) != 15) return false;
                total = bits(36);
                md5 = hex(ByteView(data_).subspan(at_ / 8, 16));
            }
            at_ = end * 8;
        }
        std::uint64_t smallest = UINT32_MAX, largest = 0;
        for (std::uint64_t number = 0; at_ / 8 < data_.size(); ++number) {
            const std::size_t start = at_ / 8;
            if (!frame(number, start)) return false;
            smallest = std::min<std::uint64_t>(smallest, at_ / 8 - start);
            largest = std::max<std::uint64_t>(largest, at_ / 8 - start);
        }
        return samples.size() == total * channels && (samples.empty() || (smallest == smallest_ && largest == largest_));
    }

private:
    std::uint64_t bits(unsigned count) {
        std::uint64_t value = 0;
        for (; count > 0; --count, ++at_) {
            if (at_ / 8 >= data_.size()) throw ConvertError("FLAC data ends too early");
            value = value << 1 | (data_[at_ / 8] >> (7 - at_ % 8) & 1u);
        }
        return value;
    }
    std::int64_t signed_bits(unsigned count) {
        const auto value = static_cast<std::int64_t>(bits(count));
        return value >> (count - 1) & 1 ? value - (std::int64_t{1} << count) : value;
    }
    unsigned crc(std::size_t start, unsigned width, unsigned polynomial) const {
        unsigned value = 0;
        for (std::size_t i = start * 8; i < at_; ++i) {
            const unsigned bit = data_[i / 8] >> (7 - i % 8) & 1u, top = value >> (width - 1) & 1u;
            value = (value << 1 & ((1u << width) - 1)) ^ (bit != top ? polynomial : 0u);
        }
        return value;
    }

    bool frame(std::uint64_t number, std::size_t start) {
        if (bits(16) != 0xFFF8) return false;
        const auto size_code = bits(4), rate_code = bits(4), assignment = bits(4);
        if (bits(4) != 8 || assignment > 10) return false;
        std::uint64_t coded = bits(8);
        if (coded >= 0xC0) {
            int more = 1;
            while (coded >> (6 - more) & 1) ++more;
            coded &= (1u << (6 - more)) - 1;
            for (; more > 0; --more) {
                if (bits(2) != 2) return false;
                coded = coded << 6 | bits(6);
            }
        }
        if (coded != number) return false;
        const std::size_t length = size_code == 12 ? 4096 : size_code == 7 ? bits(16) + 1 : 0;
        static constexpr std::uint32_t kRates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
        const std::uint64_t frame_rate = rate_code == 0 ? rate : rate_code == 13 ? bits(16) : rate_code < 12 ? kRates[rate_code] : 0;
        if (length == 0 || frame_rate != rate) return false;
        const unsigned head_crc = crc(start, 8, 0x07);
        if (bits(8) != head_crc) return false;
        ++assignments[assignment];
        if (channels != (assignment == 0 ? 1u : 2u)) return false;
        std::vector<std::int64_t> one, two;
        one = subframe(length, assignment == 9 ? 17 : 16);
        if (channels == 2) two = subframe(length, assignment == 8 || assignment == 10 ? 17 : 16);
        for (std::size_t i = 0; i < length; ++i) {
            std::int64_t left = one[i], right = channels == 2 ? two[i] : 0;
            if (assignment == 8) right = left - right;
            if (assignment == 9) left += right;
            if (assignment == 10) {
                const std::int64_t sum = left * 2 + (right & 1);
                left = (sum + right) / 2;
                right = left - right;
            }
            if (left != static_cast<std::int16_t>(left) || right != static_cast<std::int16_t>(right)) return false;
            samples.push_back(static_cast<std::int16_t>(left));
            if (channels == 2) samples.push_back(static_cast<std::int16_t>(right));
        }
        while (at_ % 8) {
            if (bits(1)) return false;
        }
        const unsigned body_crc = crc(start, 16, 0x8005);
        return bits(16) == body_crc;
    }

    std::vector<std::int64_t> subframe(std::size_t length, unsigned width) {
        if (bits(1)) throw ConvertError("FLAC padding bit");
        const auto type = bits(6);
        if (bits(1)) throw ConvertError("FLAC wasted bits");
        std::vector<std::int64_t> out;
        if (type == 0) {
            ++kinds[0];
            return std::vector<std::int64_t>(length, signed_bits(width));
        }
        if (type == 1) {
            ++kinds[1];
            while (out.size() < length) out.push_back(signed_bits(width));
            return out;
        }
        const bool linear = type >= 32;
        ++kinds[linear ? 3 : 2];
        const std::size_t order = linear ? type - 31 : type - 8;
        if (!linear && order > 4) throw ConvertError("FLAC subframe type");
        while (out.size() < order) out.push_back(signed_bits(width));
        std::vector<std::int64_t> weights;
        int shift = 0;
        if (linear) {
            const auto precision = static_cast<unsigned>(bits(4)) + 1;
            shift = static_cast<int>(signed_bits(5));
            if (precision == 16 || shift < 0) throw ConvertError("FLAC weights");
            while (weights.size() < order) weights.push_back(signed_bits(precision));
        } else {
            static const std::vector<std::int64_t> kFixed[] = {{}, {1}, {2, -1}, {3, -3, 1}, {4, -6, 4, -1}};
            weights = kFixed[order];
        }
        if (bits(2) != 0) throw ConvertError("FLAC residual coding");
        const std::size_t parts = std::size_t{1} << bits(4);
        if (length % parts != 0) throw ConvertError("FLAC partitions");
        for (std::size_t part = 0; part < parts; ++part) {
            const auto parameter = static_cast<unsigned>(bits(4));
            if (parameter == 15) throw ConvertError("FLAC escape code");
            while (out.size() < (part + 1) * (length / parts)) {
                std::uint64_t value = 0;
                while (!bits(1)) ++value;
                value = value << parameter | bits(parameter);
                std::int64_t sum = 0;
                for (std::size_t j = 0; j < order; ++j) sum += weights[j] * out[out.size() - 1 - j];
                out.push_back((sum >> shift) + (value & 1 ? -static_cast<std::int64_t>(value / 2) - 1 : static_cast<std::int64_t>(value / 2)));
            }
        }
        return out;
    }

    const Bytes& data_;
    std::size_t at_ = 0;  // in bits
    std::uint64_t smallest_ = 0, largest_ = 0;
};

FlacReader check_flac(const std::vector<std::int16_t>& samples, std::uint32_t rate, std::uint32_t channels,
                      std::size_t per_call = 5000) {
    const Bytes file = written([&](OutputFile& out) {
        FlacWriter writer(out);
        writer.begin(rate, channels);
        for (Samples left(samples); !left.empty(); left = left.subspan(std::min(left.size(), per_call * channels))) {
            writer.write(left.first(std::min(left.size(), per_call * channels)));
        }
        writer.finish();
    });
    FlacReader reader(file);
    bool good = false;
    try {
        good = reader.read();
    } catch (const ConvertError& error) {
        std::cerr << error.what() << '\n';
    }
    CHECK(good);
    CHECK_EQ(reader.rate, rate);
    CHECK_EQ(reader.channels, channels);
    CHECK(reader.samples == samples);
    Md5 md5;
    md5.update({reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * 2});
    CHECK_EQ(reader.md5, hex(md5.finish()));
    return reader;
}

std::vector<float> tone(double frequency, double rate, std::size_t frames) {
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        out[i] = static_cast<float>(0.5 * std::sin(2 * std::numbers::pi * frequency * static_cast<double>(i) / rate));
    }
    return out;
}

std::vector<float> resample(const std::vector<float>& in, std::uint32_t from, std::uint32_t to, std::uint32_t channels, std::size_t per_call) {
    Resampler resampler(from, to, channels);
    std::vector<float> out;
    for (std::size_t at = 0; at < in.size(); at += per_call * channels) {
        resampler.process(std::span(in).subspan(at, std::min(per_call * channels, in.size() - at)), out);
    }
    resampler.finish(out);
    return out;
}

// Level of `out` minus a perfect tone, relative to that tone, in dB. The edges are left out.
double error_level(const std::vector<float>& out, double frequency, double rate) {
    const std::vector<float> perfect = tone(frequency, rate, out.size());
    double error = 0, power = 0;
    for (std::size_t i = 200; i + 200 < out.size(); ++i) {
        error += std::pow(out[i] - perfect[i], 2);
        power += std::pow(perfect[i], 2);
    }
    return 10 * std::log10(error / power);
}

}  // namespace

TEST(md5_of_rfc_1321) {
    const std::pair<const char*, const char*> kCases[] = {
        {"", "d41d8cd98f00b204e9800998ecf8427e"},
        {"abc", "900150983cd24fb0d6963f7d28e17f72"},
        {"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", "d174ab98d277d9f5a5611c2c9f419d9f"},
        {"12345678901234567890123456789012345678901234567890123456789012345678901234567890",
         "57edf4a22be3c955ac49da2e2107b67a"}};
    for (const auto& [text, digest] : kCases) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(text);
        for (const std::size_t step : {std::size_t{1}, std::size_t{63}, std::size_t{100}}) {
            Md5 md5;
            for (std::size_t at = 0, size = std::strlen(text); at < size; at += step) md5.update({bytes + at, std::min(step, size - at)});
            CHECK_EQ(hex(md5.finish()), digest);
        }
    }
}

TEST(ogg_checksum) {
    CHECK_EQ(ogg_crc(Bytes{}), 0u);
    const Bytes digits = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK_EQ(ogg_crc(digits), 0x89A1897Fu);  // the published check value of this CRC
}

TEST(ogg_pages_hold_every_packet) {
    // Sizes around the limits: empty, a full segment, a full page, several pages.
    const std::size_t kSizes[] = {1, 0, 254, 255, 256, 510, 65024, 65025, 65026, 200'000, 3, 65024, 65024, 1};
    std::vector<Bytes> packets;
    for (const std::size_t size : kSizes) packets.emplace_back(size, static_cast<std::uint8_t>(packets.size() + 1));
    for (int i = 0; i < 2000; ++i) packets.emplace_back(next_random() % 700, static_cast<std::uint8_t>(i));
    const Bytes file = written([&](OutputFile& out) {
        OggWriter writer(out, 0x12345678, 48000);
        for (std::size_t i = 0; i < packets.size(); ++i) {
            writer.add(packets[i], static_cast<std::int64_t>(i) * 960);
            if (i == 0) writer.end_page();
        }
        writer.finish();
    });
    const OggPages pages = read_ogg(file);
    CHECK_EQ(pages.problem, "");
    CHECK_EQ(pages.serial, 0x12345678u);
    CHECK(pages.packets == packets);
    CHECK_EQ(pages.pages.front().packets_ended, 1u);
    for (const auto& page : pages.pages) {
        if (page.granule != -1) CHECK_EQ(page.granule, static_cast<std::int64_t>(page.packets_ended - 1) * 960);
    }
    // About a second per page, where the packets are small enough.
    CHECK(pages.pages.back().granule - pages.pages[pages.pages.size() - 2].granule <= 48000);
}

TEST(ogg_ends_on_a_page_with_a_packet) {
    // The page was complete when the track ended, so the end mark has to go on it.
    const Bytes file = written([](OutputFile& out) {
        OggWriter writer(out, 1, 960);
        for (int i = 1; i <= 3; ++i) writer.add(Bytes(10, 1), i * 960);
        writer.finish();
    });
    const OggPages pages = read_ogg(file);
    CHECK_EQ(pages.problem, "");
    CHECK_EQ(pages.pages.size(), 3u);
}

TEST(opus_headers) {
    const Bytes head = opus_head(2, 312, 44100);
    CHECK_EQ(hex(head), "4f707573486561640102380144ac0000000000");
    CHECK(opus_head(head) == head);
    Bytes longer = head;
    longer.push_back(7);
    CHECK(opus_head(longer) == head);  // what follows the header does not belong to it
    Bytes surround = head;
    surround[9] = 6;
    surround[18] = 1;
    surround.insert(surround.end(), {4, 2, 0, 4, 1, 2, 3, 5});
    CHECK(opus_head(surround) == surround);
    const auto refused = [](Bytes bytes, std::size_t at, std::uint8_t value) {
        if (at < bytes.size()) bytes[at] = value;
        try {
            opus_head(bytes);
        } catch (const ConvertError&) {
            return true;
        }
        return false;
    };
    CHECK(refused(head, 0, 'o'));
    CHECK(refused(head, 8, 0x10));  // a version that is not compatible
    CHECK(refused(head, 9, 0));
    CHECK(refused(head, 9, 3));
    CHECK(refused(surround, 18, 3));  // ambisonics, with a matrix in place of the table
    CHECK(refused(head, 18, 1));    // claims a table that is not there
    CHECK(refused(Bytes(head.begin(), head.end() - 1), 99, 0));
    CHECK(refused(Bytes(surround.begin(), surround.end() - 1), 99, 0));
}

TEST(flac_gives_back_every_sample) {
    const auto make = [](std::size_t frames, auto sample) {
        std::vector<std::int16_t> out;
        for (std::size_t i = 0; i < frames; ++i) {
            for (int channel = 0; channel < 2; ++channel) out.push_back(static_cast<std::int16_t>(sample(static_cast<double>(i), channel)));
        }
        return out;
    };
    const auto noise = [](double, int) { return static_cast<double>(static_cast<std::int16_t>(next_random())); };
    const auto sine = [](double i, int channel) { return std::lround(20000 * std::sin(i * 0.05 + channel)); };
    const auto soft_noise = [](double i, int) { return 3000 * std::sin(i * 0.01) + next_random() % 64; };
    // Full scale and out of phase: the difference of the channels needs 17 bits.
    const auto square = [](double i, int channel) { return (static_cast<int>(i) / 50 + channel) % 2 ? 32767 : -32768; };
    const auto ramp = [](double i, int channel) { return std::fmod(i * (3 + channel), 60000) - 30000; };
    const auto silence = [](double, int) { return 0; };
    const auto clicks = [](double i, int) { return std::fmod(i, 1000) == 999 ? 32767 : 0; };
    const auto wide = [](double i, int channel) { return std::lround((channel ? -1 : 1) * 32767 * std::sin(i * 0.3)); };

    CHECK(check_flac(make(20'000, noise), 44100, 2).kinds[1] > 0);
    CHECK(check_flac(make(20'000, sine), 48000, 2).kinds[3] > 0);
    const FlacReader soft = check_flac(make(20'000, soft_noise), 44100, 2);
    CHECK(soft.kinds[3] + soft.kinds[2] > 0);
    check_flac(make(20'000, square), 44100, 2);
    CHECK(check_flac(make(20'000, ramp), 96000, 2).kinds[2] > 0);
    CHECK_EQ(check_flac(make(20'000, silence), 32000, 2).kinds[0], 10);
    check_flac(make(20'000, clicks), 22050, 2);
    check_flac(make(20'000, wide), 44100, 2);

    // All ways to pair the channels.
    auto right_side = make(8192, noise), left_side = right_side;
    for (std::size_t i = 0; i < right_side.size(); i += 2) {
        const auto a = static_cast<std::int16_t>(1000 * std::sin(static_cast<double>(i) * 0.01));
        const auto b = static_cast<std::int16_t>(a + static_cast<int>(next_random() % 1000));
        left_side[i] = right_side[i + 1] = a;
        left_side[i + 1] = right_side[i] = b;
    }
    CHECK(check_flac(left_side, 44100, 2).assignments[8] + check_flac(right_side, 44100, 2).assignments[9] >= 2);
    auto nearly_mono = make(8192, [](double i, int) { return 9000 * std::sin(i * 0.02); });
    for (auto& sample : nearly_mono) sample = static_cast<std::int16_t>(sample + static_cast<int>(next_random() % 9));
    check_flac(nearly_mono, 44100, 2);

    // Lengths around the block size, and frame numbers of one to three bytes.
    for (const std::size_t frames : {1u, 2u, 3u, 15u, 16u, 63u, 64u, 65u, 255u, 4095u, 4096u, 4097u, 8192u}) {
        for (const std::uint32_t channels : {1u, 2u}) {
            auto samples = make(frames, soft_noise);
            samples.resize(frames * channels);
            check_flac(samples, 44100, channels, 1000);
        }
    }
    check_flac(std::vector<std::int16_t>(4096 * 2100 + 1, 5), 44100, 1, 1 << 20);
    for (const std::uint32_t rate : {7350u, 8000u, 11025u, 12000u, 16000u, 24000u, 64000u, 88200u, 1048575u}) {
        check_flac(make(5000, sine), rate, 2);
    }
}

TEST(flac_of_random_signals) {
    for (int round = 0; round < 300; ++round) {
        const std::uint32_t channels = 1 + next_random() % 2;
        std::vector<std::int16_t> samples((1 + next_random() % 9000) * channels);
        const int shift = static_cast<int>(next_random() % 16);
        const double speed = next_random() % 1000 / 300.0, level = next_random() % 40000;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const double value = level * std::sin(static_cast<double>(i) * speed) + (static_cast<std::int16_t>(next_random()) >> shift);
            samples[i] = static_cast<std::int16_t>(std::clamp(value, -32768.0, 32767.0));
        }
        check_flac(samples, 44100, channels, 1 + next_random() % 6000);
    }
}

TEST(resampler_keeps_tones) {
    for (const std::uint32_t from : {44100u, 22050u, 32000u, 24000u, 11025u, 8000u, 7350u}) {
        for (const double share : {0.001, 0.1, 0.45, 0.8}) {
            const double frequency = share * from / 2;
            const double level = error_level(resample(tone(frequency, from, from), from, 48000, 1, 1111), frequency, 48000);
            CHECK(level < -85);
        }
    }
    CHECK(error_level(resample(tone(19000, 44100, 44100), 44100, 48000, 1, 999), 19000, 48000) < -80);
    for (const std::uint32_t from : {96000u, 88200u, 64000u}) {
        CHECK(error_level(resample(tone(15000, from, from), from, 48000, 1, 999), 15000, 48000) < -80);
        // What 48 kHz cannot hold must vanish and not come back as another tone.
        const std::vector<float> gone = resample(tone(28000, from, from), from, 48000, 1, 999);
        double loudest = 0;
        for (std::size_t i = 200; i + 200 < gone.size(); ++i) loudest = std::max(loudest, std::fabs(double{gone[i]}));
        CHECK(loudest < 0.5e-4);
    }
}

TEST(resampler_length_and_chunks) {
    for (const std::uint32_t from : {44100u, 22050u, 96000u, 12345u}) {
        for (const std::size_t frames : {1u, 2u, 3u, 100u, 146u, 147u, 148u, 10'000u}) {
            const std::vector<float> in = tone(300, from, frames);
            const std::vector<float> whole = resample(in, from, 48000, 1, frames);
            CHECK_EQ(whole.size(), (frames * 48000ull + from / 2) / from);
            for (const std::size_t per_call : {1u, 7u, 64u, 5000u}) CHECK(resample(in, from, 48000, 1, per_call) == whole);
        }
    }
    // Two channels do not mix, and a constant stays what it is.
    std::vector<float> both;
    for (int i = 0; i < 5000; ++i) both.insert(both.end(), {0.25f, -0.5f});
    const std::vector<float> out = resample(both, 44100, 48000, 2, 313);
    for (std::size_t i = 200; i + 200 < out.size(); i += 2) {
        CHECK(std::fabs(out[i] - 0.25f) < 1e-6f);
        CHECK(std::fabs(out[i + 1] + 0.5f) < 1e-6f);
    }
}
