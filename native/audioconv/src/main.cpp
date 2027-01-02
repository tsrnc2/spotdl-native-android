// audioconv: the shipped program.
#include <cstdlib>

#include "app.hpp"
#include "codec_client.hpp"
#include "media_pipeline.hpp"

int main(int argc, char** argv) {
    const char* socket = std::getenv(audioconv::kSocketVariable);
    audioconv::MediaPipeline pipeline(socket ? socket : "");
    return audioconv::run_main(argc, argv, pipeline);
}
