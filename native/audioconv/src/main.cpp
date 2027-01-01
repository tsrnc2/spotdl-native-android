// audioconv: the shipped program. It has no codec backend yet (steps 03/04).
#include "app.hpp"

int main(int argc, char** argv) {
    audioconv::UnavailablePipeline pipeline;
    return audioconv::run_main(argc, argv, pipeline);
}
