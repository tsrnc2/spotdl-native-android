// audioconv: the seam between the command line and the audio work.
//
// Step 02 (this code) owns everything on the command-line side. Steps 03 and
// 04 implement Pipeline: read decoded PCM from the app's Java decoder, encode,
// write the output file.
#pragma once

#include <string>

#include "cli.hpp"
#include "progress.hpp"

namespace audioconv {

// Process exit codes. spotDL treats every non-zero code as a failed
// conversion and stores the program's output as the error text.
enum class ExitCode : int {
    Ok = 0,
    ConversionFailed = 1,  // the pipeline started and failed
    BadArguments = 2,      // the command line was not accepted
    NotAvailable = 3,      // accepted, but this build cannot do it
    FileError = 4,         // input missing, or output exists without -y
};

struct PipelineResult {
    ExitCode code = ExitCode::Ok;
    std::string message;  // required when code is not Ok
};

class Pipeline {
public:
    virtual ~Pipeline() = default;

    // Converts request.input to request.output.
    // - Calls progress.begin() once the length is known, then progress.advance().
    // - On failure leaves no partial output file behind.
    virtual PipelineResult convert(const ConvertRequest& request, ProgressSink& progress) = 0;

    // Short text for the `-version` output, e.g. "none".
    virtual std::string codecs() const = 0;
};

// The pipeline of a build without codecs: refuses every conversion.
class UnavailablePipeline final : public Pipeline {
public:
    PipelineResult convert(const ConvertRequest& request, ProgressSink& progress) override;
    std::string codecs() const override;
};

}  // namespace audioconv
