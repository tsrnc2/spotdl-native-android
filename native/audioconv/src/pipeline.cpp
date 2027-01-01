#include "pipeline.hpp"

namespace audioconv {

PipelineResult UnavailablePipeline::convert(const ConvertRequest& request, ProgressSink&) {
    return {ExitCode::NotAvailable,
            "this build has no codec backend, so nothing was converted (requested: " +
                std::string(to_string(request.codec)) + " into ." + std::string(to_string(request.container)) + ")"};
}

std::string UnavailablePipeline::codecs() const { return "none (command-line contract build)"; }

}  // namespace audioconv
