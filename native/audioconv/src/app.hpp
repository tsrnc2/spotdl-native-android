// audioconv: one run of the program, with its outputs injected for tests.
#pragma once

#include <iosfwd>
#include <span>
#include <string_view>

#include "pipeline.hpp"

namespace audioconv {

// `args` excludes argv[0]. Returns the process exit code.
// `out` is standard output (Duration and out_time lines, the version text);
// `err` is standard error (warnings and errors).
int run(std::span<const std::string_view> args, Pipeline& pipeline, std::ostream& out, std::ostream& err);

// Same, from main()'s arguments.
int run_main(int argc, char** argv, Pipeline& pipeline);

}  // namespace audioconv
