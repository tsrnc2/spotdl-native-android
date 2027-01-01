// audioconv_fake: TEST ONLY. The real command-line front end with a pipeline
// that converts nothing: it reports AUDIOCONV_FAKE_DURATION_MS of progress
// (default 2000) and writes no output file. It lets spotDL's real convert()
// be run against the parser and the progress lines. Never packaged.
#include <chrono>
#include <cstdlib>
#include <thread>

#include "app.hpp"

namespace {

class FakePipeline final : public audioconv::Pipeline {
public:
    audioconv::PipelineResult convert(const audioconv::ConvertRequest&, audioconv::ProgressSink& progress) override {
        const char* text = std::getenv("AUDIOCONV_FAKE_DURATION_MS");
        const long long duration_ms = text ? std::atoll(text) : 2000;
        progress.begin(duration_ms * 1000);
        for (long long ms = 0; ms <= duration_ms; ms += 100) {
            progress.advance(ms * 1000);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (std::getenv("AUDIOCONV_FAKE_FAIL")) {
            return {audioconv::ExitCode::ConversionFailed, "fake failure requested by AUDIOCONV_FAKE_FAIL"};
        }
        return {};
    }
    std::string codecs() const override { return "none (TEST ONLY fake pipeline)"; }
};

}  // namespace

int main(int argc, char** argv) {
    FakePipeline pipeline;
    return audioconv::run_main(argc, argv, pipeline);
}
