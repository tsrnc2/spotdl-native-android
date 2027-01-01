// Parser tests. The argument lists are written the way spotDL's convert()
// (spotdl/utils/ffmpeg.py at fa5471f) builds them; spotdl_contract_test.py
// checks the same thing against the real function.
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "check.hpp"
#include "cli.hpp"

using namespace audioconv;

namespace {

using Args = std::vector<std::string_view>;

// The fixed head of every spotDL conversion command.
Args spotdl(std::string_view input, std::initializer_list<std::string_view> tail) {
    Args args = {"-nostdin", "-y", "-i", input, "-movflags", "+faststart", "-v", "debug", "-progress", "-", "-nostats"};
    args.insert(args.end(), tail.begin(), tail.end());
    return args;
}

const ConvertRequest* accepted(const ParseResult& result) {
    if (const auto* bad = std::get_if<ParseError>(&result)) {
        std::cerr << "  unexpected parse error: " << bad->message << '\n';
    }
    return std::get_if<ConvertRequest>(&result);
}

std::string rejected(const Args& args) {
    const ParseResult result = parse_args(args);
    const auto* bad = std::get_if<ParseError>(&result);
    return bad ? bad->message : std::string();
}

bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

void check_common_head(const ConvertRequest& r) {
    CHECK(r.no_stdin);
    CHECK(r.overwrite);
    CHECK(r.faststart);
    CHECK(r.debug_log);
    CHECK(r.progress_to_stdout);
    CHECK(r.no_stats);
}

}  // namespace

// --- the six formats, default arguments -------------------------------------

TEST(mp3_default) {
    const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-b:a", "128k", "/o/s.mp3"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    check_common_head(*r);
    CHECK_EQ(r->input, "/t/a.webm");
    CHECK_EQ(r->output, "/o/s.mp3");
    CHECK(r->codec == Codec::Mp3);
    CHECK(r->container == Container::Mp3);
    CHECK_EQ(r->bitrate_bps.value_or(0), 128000u);
    CHECK(!r->quality);
    CHECK(!r->no_video);
    CHECK(r->warnings.empty());
}

TEST(flac_default) {
    const auto result = parse_args(
        spotdl("/t/a.m4a", {"-codec:a", "flac", "-sample_fmt", "s16", "-b:a", "128k", "/o/s.flac"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Flac);
    CHECK(r->container == Container::Flac);
    CHECK(r->sample_fmt_s16);
    // spotDL passes its bitrate even for lossless output; it is reported and dropped.
    CHECK(!r->bitrate_bps);
    CHECK_EQ(r->warnings.size(), 1u);
}

TEST(ogg_default) {
    const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "libvorbis", "-b:a", "128k", "/o/s.ogg"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Vorbis);
    CHECK(r->container == Container::Ogg);
    CHECK_EQ(r->bitrate_bps.value_or(0), 128000u);
}

TEST(opus_from_m4a_uses_c_a) {
    // Not a webm input: spotDL writes `-c:a libopus`, not `-codec:a`.
    const auto result = parse_args(spotdl("/t/a.m4a", {"-c:a", "libopus", "-b:a", "128k", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Opus);
    CHECK(r->container == Container::Opus);
    CHECK_EQ(r->bitrate_bps.value_or(0), 128000u);
}

TEST(opus_codec_a_spelling) {
    // FFMPEG_FORMATS["opus"] itself: reachable only through other callers, still part of the table.
    const auto result = parse_args(spotdl("/t/a.m4a", {"-codec:a", "libopus", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Opus);
    CHECK(!r->bitrate_bps);
}

TEST(m4a_encode) {
    // m4a input with a bitrate set is re-encoded, not copied.
    const auto result = parse_args(spotdl("/t/a.m4a", {"-codec:a", "aac", "-b:a", "128k", "/o/s.m4a"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Aac);
    CHECK(r->container == Container::M4a);
    CHECK_EQ(r->bitrate_bps.value_or(0), 128000u);
}

TEST(wav_default) {
    const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "pcm_s16le", "-b:a", "128k", "/o/s.wav"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::PcmS16le);
    CHECK(r->container == Container::Wav);
    CHECK(!r->bitrate_bps);
    CHECK_EQ(r->warnings.size(), 1u);
}

// --- copy paths ---------------------------------------------------------------

TEST(copy_m4a_to_m4a) {
    const auto result = parse_args(spotdl("/t/a.m4a", {"-vn", "-c:a", "copy", "/o/s.m4a"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Copy);
    CHECK(r->container == Container::M4a);
    CHECK(r->no_video);
    CHECK(r->warnings.empty());
}

TEST(copy_webm_to_opus) {
    const auto result = parse_args(spotdl("/t/a.webm", {"-vn", "-c:a", "copy", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Copy);
    CHECK(r->container == Container::Opus);
}

TEST(copy_webm_to_opus_with_bitrate) {
    // spotDL copies webm to opus even when a bitrate is set and still appends it.
    const auto result = parse_args(spotdl("/t/a.webm", {"-vn", "-c:a", "copy", "-b:a", "128k", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(r->codec == Codec::Copy);
    CHECK(!r->bitrate_bps);
    CHECK_EQ(r->warnings.size(), 1u);
    if (!r->warnings.empty()) CHECK(contains(r->warnings[0], "-b:a 128k"));
}

TEST(copy_with_quality_is_reported) {
    const auto result = parse_args(spotdl("/t/a.webm", {"-vn", "-c:a", "copy", "-q:a", "5", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(!r->quality);
    CHECK_EQ(r->warnings.size(), 1u);
}

// --- bitrate forms ------------------------------------------------------------

TEST(bitrate_forms) {
    struct Form {
        std::string_view text;
        std::uint32_t bps;
    };
    for (const Form& form : {Form{"8k", 8000}, Form{"96k", 96000}, Form{"160K", 160000}, Form{"320k", 320000},
                             Form{"1M", 1000000}, Form{"128000", 128000}}) {
        const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-b:a", form.text, "/o/s.mp3"}));
        const auto* r = accepted(result);
        CHECK(r != nullptr);
        if (r) CHECK_EQ(r->bitrate_bps.value_or(0), form.bps);
    }
}

TEST(bitrate_rejected) {
    for (std::string_view text : {"", "k", "0", "0k", "abc", "12x", "-5k", "1.5k", "99999999999k"}) {
        const std::string message =
            rejected(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-b:a", text, "/o/s.mp3"}));
        CHECK(contains(message, "invalid bitrate"));
    }
}

TEST(quality_forms) {
    // A bitrate made only of digits is passed by spotDL as `-q:a N` (variable bitrate).
    for (int q = 0; q <= 9; ++q) {
        const std::string text = std::to_string(q);
        const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-q:a", text, "/o/s.mp3"}));
        const auto* r = accepted(result);
        CHECK(r != nullptr);
        if (r) {
            CHECK_EQ(r->quality.value_or(-1), q);
            CHECK(!r->bitrate_bps);
        }
    }
}

TEST(quality_rejected) {
    for (std::string_view text : {"", "10", "-1", "5.5", "high"}) {
        const std::string message = rejected(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-q:a", text, "/o/s.mp3"}));
        CHECK(contains(message, "invalid quality"));
    }
}

TEST(no_bitrate_at_all) {
    // spotDL's bitrate "disable".
    const auto result = parse_args(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "/o/s.mp3"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (r) {
        CHECK(!r->bitrate_bps);
        CHECK(!r->quality);
    }
}

TEST(bitrate_and_quality_together) {
    CHECK(contains(rejected(spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-b:a", "128k", "-q:a", "2", "/o/s.mp3"})),
                   "cannot be combined"));
}

// --- unknown and malformed input fails loudly ------------------------------------

TEST(unknown_options_are_rejected) {
    for (std::string_view option : {"-af", "-ar", "-ac", "-map", "-f", "-acodec", "-c", "-c:v", "-b", "-q", "-ss",
                                    "-metadata", "-threads", "-loglevel", "-hide_banner", "-n", "--help", "-h"}) {
        const std::string message =
            rejected(spotdl("/t/a.webm", {option, "x", "-codec:a", "libmp3lame", "/o/s.mp3"}));
        CHECK(contains(message, "unsupported option"));
        CHECK(contains(message, option));
    }
}

TEST(unknown_option_from_ffmpeg_args) {
    // spotDL appends the user's --ffmpeg-args after the bitrate, before the output.
    const std::string message = rejected(
        spotdl("/t/a.webm", {"-codec:a", "libmp3lame", "-b:a", "128k", "-af", "loudnorm", "/o/s.mp3"}));
    CHECK(contains(message, "unsupported option '-af'"));
}

TEST(unsupported_values_are_rejected) {
    CHECK(contains(rejected({"-i", "/t/a.webm", "-movflags", "frag_keyframe", "-c:a", "aac", "/o/s.m4a"}),
                   "'-movflags'"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-v", "quiet", "-c:a", "aac", "/o/s.m4a"}), "'-v'"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-progress", "/tmp/p.txt", "-c:a", "aac", "/o/s.m4a"}),
                   "'-progress'"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "flac", "-sample_fmt", "s32", "/o/s.flac"}), "'-sample_fmt'"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "libfdk_aac", "/o/s.m4a"}), "unsupported audio codec"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "libmp3lame", "-sample_fmt", "s16", "/o/s.mp3"}),
                   "only accepted with"));
}

TEST(missing_parts_are_rejected) {
    CHECK(contains(rejected({}), "no arguments"));
    CHECK(contains(rejected({"-c:a", "aac", "/o/s.m4a"}), "no input"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac"}), "no output"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "/o/s.m4a"}), "no audio codec"));
    CHECK(contains(rejected({"-i"}), "needs a value"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a"}), "needs a value"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "-b:a"}), "needs a value"));
    CHECK(contains(rejected({"-i", "", "-c:a", "aac", "/o/s.m4a"}), "non-empty input"));
}

TEST(repeats_are_rejected) {
    CHECK(contains(rejected({"-y", "-y", "-i", "/t/a.webm", "-c:a", "aac", "/o/s.m4a"}), "more than once"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-i", "/t/b.webm", "-c:a", "aac", "/o/s.m4a"}), "more than once"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "-codec:a", "aac", "/o/s.m4a"}), "more than once"));
}

TEST(output_must_be_last_and_single) {
    CHECK(contains(rejected({"-i", "/t/a.webm", "/o/s.m4a", "-c:a", "aac"}), "must come last"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "/o/a.m4a", "/o/b.m4a"}), "must come last"));
}

TEST(codec_must_fit_the_output_file) {
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "libmp3lame", "/o/s.wav"}), "cannot be written"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "copy", "/o/s.mp3"}), "cannot be written"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "/o/s.mkv"}), "must end in"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "/o/noextension"}), "must end in"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-c:a", "aac", "/o.dir/.m4a"}), "must end in"));
}

TEST(output_extension_case_and_dots) {
    const auto result = parse_args(Args{"-i", "/t/a.webm", "-c:a", "libmp3lame", "/o/01 - A.B. - Song.MP3"});
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (r) CHECK(r->container == Container::Mp3);
}

TEST(url_input_is_kept_verbatim) {
    // convert() also accepts a (url, format) tuple and passes the URL after -i.
    const auto result = parse_args(spotdl("https://example.invalid/a?b=c&d=e", {"-c:a", "libopus", "/o/s.opus"}));
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (r) CHECK_EQ(r->input, "https://example.invalid/a?b=c&d=e");
}

TEST(optional_flags_default_to_off) {
    const auto result = parse_args(Args{"-i", "/t/a.webm", "-c:a", "aac", "/o/s.m4a"});
    const auto* r = accepted(result);
    CHECK(r != nullptr);
    if (!r) return;
    CHECK(!r->no_stdin);
    CHECK(!r->overwrite);
    CHECK(!r->faststart);
    CHECK(!r->debug_log);
    CHECK(!r->progress_to_stdout);
    CHECK(!r->no_stats);
    CHECK(!r->no_video);
}

// --- -version -------------------------------------------------------------------

TEST(version_alone) {
    const auto result = parse_args(Args{"-version"});
    CHECK(std::holds_alternative<VersionRequest>(result));
}

TEST(version_with_other_arguments) {
    CHECK(contains(rejected({"-version", "-y"}), "only argument"));
    CHECK(contains(rejected({"-i", "/t/a.webm", "-version"}), "only argument"));
}
