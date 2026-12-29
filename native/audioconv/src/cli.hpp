// audioconv: the FFmpeg command line that spotDL produces, parsed strictly.
//
// Only the options spotDL's convert() emits are accepted. Anything else is a
// ParseError: an option is never skipped silently.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace audioconv {

enum class Codec { Copy, Mp3, Flac, Vorbis, Opus, Aac, PcmS16le };
enum class Container { Mp3, Flac, Ogg, Opus, M4a, Wav };

std::string_view to_string(Codec codec);
std::string_view to_string(Container container);

struct ConvertRequest {
    std::string input;   // local path or URL, exactly as given after -i
    std::string output;  // last argument
    Codec codec = Codec::Copy;
    Container container = Container::Mp3;      // from the output file extension
    std::optional<std::uint32_t> bitrate_bps;  // -b:a
    std::optional<int> quality;                // -q:a, 0..9
    bool overwrite = false;                    // -y
    bool progress_to_stdout = false;           // -progress -
    bool faststart = false;                    // -movflags +faststart
    bool no_video = false;                     // -vn
    bool no_stdin = false;                     // -nostdin
    bool no_stats = false;                     // -nostats
    bool debug_log = false;                    // -v debug
    bool sample_fmt_s16 = false;               // -sample_fmt s16
    // Options that were understood but have no effect on this request,
    // e.g. -b:a with -c:a copy. They are reported, not hidden.
    std::vector<std::string> warnings;
};

struct VersionRequest {};

struct ParseError {
    std::string message;
};

using ParseResult = std::variant<ConvertRequest, VersionRequest, ParseError>;

// `args` excludes argv[0].
ParseResult parse_args(std::span<const std::string_view> args);

// One line listing the accepted command line, for error output.
std::string_view usage();

}  // namespace audioconv
