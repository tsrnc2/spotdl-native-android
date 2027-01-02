// Whole-program behaviour with the pipeline replaced: exit codes, which
// stream gets which text, and the -version text spotDL parses.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "app.hpp"
#include "check.hpp"
#include "media_pipeline.hpp"

using namespace audioconv;

namespace {

class RecordingPipeline final : public Pipeline {
public:
    PipelineResult result;
    std::int64_t duration_us = 2'000'000;
    int calls = 0;
    ConvertRequest last;

    PipelineResult convert(const ConvertRequest& request, ProgressSink& progress) override {
        ++calls;
        last = request;
        progress.begin(duration_us);
        for (std::int64_t us = 0; us <= duration_us; us += 250'000) progress.advance(us);
        return result;
    }
    std::string codecs() const override { return "test"; }
};

struct Outcome {
    int code;
    std::string out;
    std::string err;
};

Outcome run_with(Pipeline& pipeline, const std::vector<std::string_view>& args) {
    std::ostringstream out, err;
    const int code = run(args, pipeline, out, err);
    return {code, out.str(), err.str()};
}

bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

// A real file to act as the input; removed when the object goes away.
struct TempFile {
    std::string path;
    explicit TempFile(const char* suffix) {
        // TMPDIR lets the tests run where /tmp does not exist (Android: /data/local/tmp).
        const char* dir = std::getenv("TMPDIR");
        std::string name = std::string(dir && *dir ? dir : "/tmp") + "/audioconv-test-XXXXXX";
        const int fd = ::mkstemp(name.data());
        if (fd >= 0) ::close(fd);
        std::remove(name.c_str());
        path = name + suffix;
        std::ofstream(path) << "x";
    }
    ~TempFile() { std::remove(path.c_str()); }
};

}  // namespace

TEST(version_text_matches_spotdl_patterns) {
    MediaPipeline pipeline("");
    const Outcome o = run_with(pipeline, {"-version"});
    CHECK_EQ(o.code, 0);
    CHECK_EQ(o.err, "");
    // spotDL's VERSION_REGEX and YEAR_REGEX.
    CHECK(std::regex_search(o.out, std::regex(R"(ffmpeg version \w?(\d+\.)?(\d+))")));
    CHECK(std::regex_search(o.out, std::regex(R"(Copyright \(c\) \d\d\d\d\-\d\d\d\d)")));
    const std::string first_line = o.out.substr(0, o.out.find('\n'));
    CHECK(first_line.rfind("ffmpeg version ", 0) == 0);
    CHECK(contains(o.out, "not FFmpeg"));
    CHECK(contains(o.out, "codecs: mp3 (LAME), m4a"));
}

TEST(successful_conversion_prints_duration_then_progress) {
    TempFile input(".webm");
    RecordingPipeline pipeline;
    const std::string output = input.path + ".out.mp3";
    const Outcome o = run_with(pipeline, {"-nostdin", "-y", "-i", input.path, "-movflags", "+faststart", "-v", "debug",
                                          "-progress", "-", "-nostats", "-codec:a", "libmp3lame", "-b:a", "128k",
                                          output});
    CHECK_EQ(o.code, 0);
    CHECK_EQ(o.err, "");
    CHECK_EQ(pipeline.calls, 1);
    CHECK_EQ(pipeline.last.output, output);
    CHECK(o.out.rfind("Duration: 00:00:02.00\n", 0) == 0);
    CHECK(contains(o.out, "out_time=00:00:00.25\n"));  // first advance past zero
    CHECK(contains(o.out, "out_time=00:00:01.25\n"));  // then one line per 0.5 s of audio
    const std::string tail = "out_time=00:00:02.00\n";
    CHECK(o.out.size() >= tail.size() && o.out.compare(o.out.size() - tail.size(), tail.size(), tail) == 0);
}

TEST(bad_arguments_exit_2_and_never_reach_the_pipeline) {
    RecordingPipeline pipeline;
    const Outcome o = run_with(pipeline, {"-i", "/nonexistent.webm", "-af", "loudnorm", "-c:a", "aac", "/o/s.m4a"});
    CHECK_EQ(o.code, 2);
    CHECK_EQ(o.out, "");
    CHECK(contains(o.err, "audioconv: error: unsupported option '-af'"));
    CHECK(contains(o.err, "audioconv: accepted: "));
    CHECK_EQ(pipeline.calls, 0);
}

TEST(no_arguments_exit_2) {
    RecordingPipeline pipeline;
    const Outcome o = run_with(pipeline, {});
    CHECK_EQ(o.code, 2);
    CHECK(contains(o.err, "no arguments"));
}

TEST(missing_input_file_exit_4) {
    RecordingPipeline pipeline;
    const Outcome o = run_with(pipeline, {"-y", "-i", "/nonexistent/a.webm", "-c:a", "aac", "/tmp/s.m4a"});
    CHECK_EQ(o.code, 4);
    CHECK(contains(o.err, "input file not found: /nonexistent/a.webm"));
    CHECK_EQ(pipeline.calls, 0);
}

TEST(url_input_is_not_checked_as_a_file) {
    RecordingPipeline pipeline;
    const Outcome o =
        run_with(pipeline, {"-y", "-i", "https://example.invalid/a", "-c:a", "libopus", "/tmp/audioconv-url.opus"});
    CHECK_EQ(o.code, 0);
    CHECK_EQ(pipeline.calls, 1);
}

TEST(existing_output_needs_y) {
    TempFile input(".webm");
    TempFile output(".mp3");
    RecordingPipeline pipeline;
    const Outcome without = run_with(pipeline, {"-i", input.path, "-c:a", "libmp3lame", output.path});
    CHECK_EQ(without.code, 4);
    CHECK(contains(without.err, "'-y' was not given"));
    CHECK_EQ(pipeline.calls, 0);
    const Outcome with = run_with(pipeline, {"-y", "-i", input.path, "-c:a", "libmp3lame", output.path});
    CHECK_EQ(with.code, 0);
    CHECK_EQ(pipeline.calls, 1);
}

TEST(pipeline_failure_is_reported_with_its_code) {
    TempFile input(".webm");
    RecordingPipeline pipeline;
    pipeline.result = {ExitCode::ConversionFailed, "decoder stopped at 00:00:01.00"};
    const Outcome o = run_with(pipeline, {"-y", "-i", input.path, "-progress", "-", "-c:a", "libmp3lame",
                                          input.path + ".o.mp3"});
    CHECK_EQ(o.code, 1);
    CHECK(contains(o.err, "audioconv: error: decoder stopped at 00:00:01.00"));
}

TEST(formats_of_later_steps_are_refused_with_exit_3) {
    TempFile input(".webm");
    MediaPipeline pipeline("");
    const std::vector<std::pair<std::string, std::string>> later = {
        {"flac", ".flac"}, {"libvorbis", ".ogg"}, {"libopus", ".opus"}, {"copy", ".opus"}};
    for (const auto& [codec, extension] : later) {
        const Outcome o = run_with(pipeline, {"-y", "-i", input.path, "-progress", "-", "-c:a", codec,
                                              input.path + ".o" + extension});
        CHECK_EQ(o.code, 3);
        CHECK_EQ(o.out, "");  // no Duration, no progress: nothing ran
        CHECK(contains(o.err, "cannot write this format yet"));
    }
}

TEST(unreadable_input_is_refused_without_an_output_file) {
    TempFile input(".webm");
    MediaPipeline pipeline("");
    const std::string output = input.path + ".o.mp3";
    const Outcome o = run_with(pipeline, {"-y", "-i", input.path, "-progress", "-", "-c:a", "libmp3lame", output});
    CHECK_EQ(o.code, 3);
    CHECK_EQ(o.out, "");
    CHECK(contains(o.err, "neither an MP4 (m4a) nor a WebM file"));
    CHECK(!std::ifstream(output).good());
    CHECK(!std::ifstream(output + ".part").good());
}

TEST(ignored_bitrate_is_warned_on_stderr) {
    TempFile input(".webm");
    RecordingPipeline pipeline;
    const Outcome o = run_with(pipeline, {"-y", "-i", input.path, "-vn", "-c:a", "copy", "-b:a", "128k",
                                          input.path + ".o.opus"});
    CHECK_EQ(o.code, 0);
    CHECK(contains(o.err, "audioconv: warning: '-b:a 128k' has no effect"));
    CHECK(!pipeline.last.bitrate_bps);
}
