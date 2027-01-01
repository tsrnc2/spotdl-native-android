#include "app.hpp"

#include <sys/stat.h>

#include <iostream>
#include <ostream>
#include <vector>

#include "version.hpp"

namespace audioconv {
namespace {

bool path_exists(const std::string& path) {
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0;
}

bool is_regular_file(const std::string& path) {
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

bool looks_like_url(std::string_view input) { return input.find("://") != std::string_view::npos; }

void print_version(Pipeline& pipeline, std::ostream& out) {
    // First line: the two patterns spotDL searches for. The number is
    // audioconv's own version; the program does not claim to be FFmpeg.
    out << "ffmpeg version " << kVersion << "-audioconv Copyright (c) " << kCopyrightFirstYear << '-'
        << kCopyrightLastYear << " the spotdl-native-android authors\n"
        << "audioconv " << kVersion << ": audio converter that answers the FFmpeg command line of " << kContractSource
        << ". This program is not FFmpeg.\n"
        << "codecs: " << pipeline.codecs() << '\n'
        << std::flush;
}

int fail(std::ostream& err, ExitCode code, std::string_view message) {
    err << "audioconv: error: " << message << '\n' << std::flush;
    return static_cast<int>(code);
}

}  // namespace

int run(std::span<const std::string_view> args, Pipeline& pipeline, std::ostream& out, std::ostream& err) {
    ParseResult parsed = parse_args(args);

    if (const auto* bad = std::get_if<ParseError>(&parsed)) {
        const int code = fail(err, ExitCode::BadArguments, bad->message);
        err << "audioconv: accepted: " << usage() << '\n' << std::flush;
        return code;
    }
    if (std::holds_alternative<VersionRequest>(parsed)) {
        print_version(pipeline, out);
        return static_cast<int>(ExitCode::Ok);
    }

    const ConvertRequest& request = std::get<ConvertRequest>(parsed);
    for (const std::string& warning : request.warnings) {
        err << "audioconv: warning: " << warning << '\n';
    }
    err << std::flush;

    if (!looks_like_url(request.input) && !is_regular_file(request.input)) {
        return fail(err, ExitCode::FileError, "input file not found: " + request.input);
    }
    if (!request.overwrite && path_exists(request.output)) {
        return fail(err, ExitCode::FileError, "output file exists and '-y' was not given: " + request.output);
    }

    ProgressWriter progress(out, request.progress_to_stdout);
    const PipelineResult result = pipeline.convert(request, progress);
    if (result.code != ExitCode::Ok) {
        return fail(err, result.code, result.message.empty() ? "conversion failed" : result.message);
    }
    progress.finish();
    return static_cast<int>(ExitCode::Ok);
}

int run_main(int argc, char** argv, Pipeline& pipeline) {
    std::vector<std::string_view> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return run(args, pipeline, std::cout, std::cerr);
}

}  // namespace audioconv
