#include "cli.hpp"

#include <charconv>
#include <limits>
#include <system_error>

namespace audioconv {
namespace {

enum Seen : unsigned {
    kNoStdin = 1u << 0,
    kOverwrite = 1u << 1,
    kInput = 1u << 2,
    kMovflags = 1u << 3,
    kLogLevel = 1u << 4,
    kProgress = 1u << 5,
    kNoStats = 1u << 6,
    kNoVideo = 1u << 7,
    kCodec = 1u << 8,
    kSampleFmt = 1u << 9,
    kBitrate = 1u << 10,
    kQuality = 1u << 11,
};

ParseError error(std::string message) { return ParseError{std::move(message)}; }

std::string quoted(std::string_view text) {
    std::string out = "'";
    out += text;
    out += "'";
    return out;
}

std::optional<Codec> codec_from_name(std::string_view name) {
    if (name == "copy") return Codec::Copy;
    if (name == "libmp3lame") return Codec::Mp3;
    if (name == "flac") return Codec::Flac;
    if (name == "libvorbis") return Codec::Vorbis;
    if (name == "libopus") return Codec::Opus;
    if (name == "aac") return Codec::Aac;
    if (name == "pcm_s16le") return Codec::PcmS16le;
    return std::nullopt;
}

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::optional<Container> container_from_path(std::string_view path) {
    const auto slash = path.find_last_of('/');
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0) return std::nullopt;
    std::string ext;
    for (char c : name.substr(dot + 1)) ext += ascii_lower(c);
    if (ext == "mp3") return Container::Mp3;
    if (ext == "flac") return Container::Flac;
    if (ext == "ogg") return Container::Ogg;
    if (ext == "opus") return Container::Opus;
    if (ext == "m4a") return Container::M4a;
    if (ext == "wav") return Container::Wav;
    return std::nullopt;
}

bool codec_fits_container(Codec codec, Container container) {
    switch (codec) {
        case Codec::Copy: return container == Container::Opus || container == Container::M4a;
        case Codec::Mp3: return container == Container::Mp3;
        case Codec::Flac: return container == Container::Flac;
        case Codec::Vorbis: return container == Container::Ogg;
        case Codec::Opus: return container == Container::Opus;
        case Codec::Aac: return container == Container::M4a;
        case Codec::PcmS16le: return container == Container::Wav;
    }
    return false;
}

// FFmpeg bitrate forms spotDL can pass: digits with an optional k or M suffix.
std::optional<std::uint32_t> parse_bitrate(std::string_view text) {
    std::uint64_t scale = 1;
    if (!text.empty()) {
        const char last = text.back();
        if (last == 'k' || last == 'K') scale = 1000;
        if (last == 'm' || last == 'M') scale = 1000 * 1000;
        if (scale != 1) text.remove_suffix(1);
    }
    if (text.empty()) return std::nullopt;
    std::uint64_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    if (value == 0 || value > std::numeric_limits<std::uint32_t>::max() / scale) return std::nullopt;
    return static_cast<std::uint32_t>(value * scale);
}

std::optional<int> parse_quality(std::string_view text) {
    int value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    if (value < 0 || value > 9) return std::nullopt;
    return value;
}

bool is_lossless(Codec codec) { return codec == Codec::Flac || codec == Codec::PcmS16le; }

}  // namespace

std::string_view to_string(Codec codec) {
    switch (codec) {
        case Codec::Copy: return "copy";
        case Codec::Mp3: return "libmp3lame";
        case Codec::Flac: return "flac";
        case Codec::Vorbis: return "libvorbis";
        case Codec::Opus: return "libopus";
        case Codec::Aac: return "aac";
        case Codec::PcmS16le: return "pcm_s16le";
    }
    return "?";
}

std::string_view to_string(Container container) {
    switch (container) {
        case Container::Mp3: return "mp3";
        case Container::Flac: return "flac";
        case Container::Ogg: return "ogg";
        case Container::Opus: return "opus";
        case Container::M4a: return "m4a";
        case Container::Wav: return "wav";
    }
    return "?";
}

std::string_view usage() {
    return "audioconv -version | audioconv [-nostdin] [-y] -i INPUT [-movflags +faststart] [-v debug] "
           "[-progress -] [-nostats] [-vn] (-c:a|-codec:a) "
           "copy|libmp3lame|flac|libvorbis|libopus|aac|pcm_s16le [-sample_fmt s16] "
           "[-b:a RATE | -q:a 0..9] OUTPUT.(mp3|flac|ogg|opus|m4a|wav)";
}

ParseResult parse_args(std::span<const std::string_view> args) {
    if (args.empty()) return error("no arguments given");

    for (std::string_view arg : args) {
        if (arg == "-version") {
            if (args.size() != 1) return error("-version must be the only argument");
            return VersionRequest{};
        }
    }

    ConvertRequest request;
    unsigned seen = 0;
    bool have_output = false;
    std::string_view bitrate_text;
    std::string_view quality_text;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];

        if (arg.empty()) return error("empty argument");

        if (arg.front() != '-' || arg == "-") {
            if (i + 1 != args.size()) {
                return error("unexpected argument " + quoted(arg) +
                             ": exactly one output file is accepted and it must come last");
            }
            request.output = std::string(arg);
            have_output = true;
            continue;
        }

        const auto once = [&](Seen flag) -> std::optional<ParseError> {
            if (seen & flag) return error("option " + quoted(arg) + " given more than once");
            seen |= flag;
            return std::nullopt;
        };
        // Reads the option's value. `value` stays empty on error.
        std::string_view value;
        const auto take_value = [&]() -> std::optional<ParseError> {
            if (i + 1 >= args.size()) return error("option " + quoted(arg) + " needs a value");
            value = args[++i];
            return std::nullopt;
        };

        if (arg == "-nostdin") {
            if (auto e = once(kNoStdin)) return *e;
            request.no_stdin = true;
        } else if (arg == "-y") {
            if (auto e = once(kOverwrite)) return *e;
            request.overwrite = true;
        } else if (arg == "-nostats") {
            if (auto e = once(kNoStats)) return *e;
            request.no_stats = true;
        } else if (arg == "-vn") {
            if (auto e = once(kNoVideo)) return *e;
            request.no_video = true;
        } else if (arg == "-i") {
            if (auto e = once(kInput)) return *e;
            if (auto e = take_value()) return *e;
            if (value.empty()) return error("option '-i' needs a non-empty input");
            request.input = std::string(value);
        } else if (arg == "-movflags") {
            if (auto e = once(kMovflags)) return *e;
            if (auto e = take_value()) return *e;
            if (value != "+faststart") {
                return error("unsupported value " + quoted(value) + " for '-movflags': only '+faststart' is accepted");
            }
            request.faststart = true;
        } else if (arg == "-v") {
            if (auto e = once(kLogLevel)) return *e;
            if (auto e = take_value()) return *e;
            if (value != "debug") {
                return error("unsupported value " + quoted(value) + " for '-v': only 'debug' is accepted");
            }
            request.debug_log = true;
        } else if (arg == "-progress") {
            if (auto e = once(kProgress)) return *e;
            if (auto e = take_value()) return *e;
            if (value != "-") {
                return error("unsupported value " + quoted(value) +
                             " for '-progress': only '-' (standard output) is accepted");
            }
            request.progress_to_stdout = true;
        } else if (arg == "-c:a" || arg == "-codec:a") {
            if (seen & kCodec) return error("audio codec given more than once");
            seen |= kCodec;
            if (auto e = take_value()) return *e;
            const auto codec = codec_from_name(value);
            if (!codec) return error("unsupported audio codec " + quoted(value));
            request.codec = *codec;
        } else if (arg == "-sample_fmt") {
            if (auto e = once(kSampleFmt)) return *e;
            if (auto e = take_value()) return *e;
            if (value != "s16") {
                return error("unsupported value " + quoted(value) + " for '-sample_fmt': only 's16' is accepted");
            }
            request.sample_fmt_s16 = true;
        } else if (arg == "-b:a") {
            if (auto e = once(kBitrate)) return *e;
            if (auto e = take_value()) return *e;
            bitrate_text = value;
            request.bitrate_bps = parse_bitrate(value);
            if (!request.bitrate_bps) return error("invalid bitrate " + quoted(value) + " for '-b:a'");
        } else if (arg == "-q:a") {
            if (auto e = once(kQuality)) return *e;
            if (auto e = take_value()) return *e;
            quality_text = value;
            request.quality = parse_quality(value);
            if (!request.quality) return error("invalid quality " + quoted(value) + " for '-q:a': expected 0 to 9");
        } else {
            return error("unsupported option " + quoted(arg));
        }
    }

    if (!(seen & kInput)) return error("no input: '-i INPUT' is required");
    if (!have_output) return error("no output file given");
    if (!(seen & kCodec)) return error("no audio codec: '-c:a' or '-codec:a' is required");
    if (request.bitrate_bps && request.quality) return error("'-b:a' and '-q:a' cannot be combined");

    const auto container = container_from_path(request.output);
    if (!container) {
        return error("output file " + quoted(request.output) +
                     " must end in .mp3, .flac, .ogg, .opus, .m4a or .wav");
    }
    request.container = *container;
    if (!codec_fits_container(request.codec, request.container)) {
        return error("audio codec " + quoted(to_string(request.codec)) + " cannot be written to a ." +
                     std::string(to_string(request.container)) + " file");
    }
    if (request.sample_fmt_s16 && request.codec != Codec::Flac) {
        return error("'-sample_fmt s16' is only accepted with '-codec:a flac'");
    }

    // spotDL passes its configured bitrate for every format, including stream
    // copies and lossless codecs where it has no meaning. FFmpeg ignores it
    // there; so does audioconv, and it says so.
    if (request.codec == Codec::Copy || is_lossless(request.codec)) {
        const std::string why = request.codec == Codec::Copy
                                    ? "the audio stream is copied"
                                    : "codec " + std::string(to_string(request.codec)) + " is lossless";
        if (request.bitrate_bps) {
            request.warnings.push_back("'-b:a " + std::string(bitrate_text) + "' has no effect: " + why);
            request.bitrate_bps.reset();
        }
        if (request.quality) {
            request.warnings.push_back("'-q:a " + std::string(quality_text) + "' has no effect: " + why);
            request.quality.reset();
        }
    }

    return request;
}

}  // namespace audioconv
