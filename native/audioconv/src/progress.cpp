#include "progress.hpp"

#include <algorithm>
#include <cstdio>
#include <ostream>

namespace audioconv {
namespace {

constexpr std::int64_t kMaxCentiseconds = 100LL * 60 * 60 * 100 - 1;  // 99:59:59.99

std::int64_t floor_to_cs(std::int64_t us) { return us <= 0 ? 0 : us / 10'000; }
std::int64_t ceil_to_cs(std::int64_t us) { return us <= 0 ? 0 : (us + 9'999) / 10'000; }

}  // namespace

std::string format_centiseconds(std::int64_t centiseconds) {
    const std::int64_t cs = std::clamp<std::int64_t>(centiseconds, 0, kMaxCentiseconds);
    const int hours = static_cast<int>(cs / 360'000);
    const int minutes = static_cast<int>(cs / 6'000 % 60);
    const int seconds = static_cast<int>(cs / 100 % 60);
    const int hundredths = static_cast<int>(cs % 100);
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%02d:%02d:%02d.%02d", hours, minutes, seconds, hundredths);
    return buffer;
}

ProgressWriter::ProgressWriter(std::ostream& out, bool emit_progress, std::int64_t min_step_us)
    : out_(out), emit_progress_(emit_progress), min_step_cs_(std::max<std::int64_t>(1, min_step_us / 10'000)) {}

void ProgressWriter::begin(std::int64_t duration_us) {
    if (began_) return;
    began_ = true;
    // Rounded up, so a position rounded down can never pass it.
    duration_cs_ = std::min(ceil_to_cs(duration_us), kMaxCentiseconds);
    out_ << "Duration: " << format_centiseconds(duration_cs_) << '\n' << std::flush;
}

void ProgressWriter::advance(std::int64_t out_time_us) {
    if (!began_) return;
    const std::int64_t cs = std::min(floor_to_cs(out_time_us), duration_cs_);
    if (cs <= position_cs_) return;
    position_cs_ = cs;
    if (printed_cs_ < 0 || position_cs_ - printed_cs_ >= min_step_cs_) print_out_time(position_cs_);
}

void ProgressWriter::finish() {
    if (!began_) return;
    if (printed_cs_ != position_cs_) print_out_time(position_cs_);
}

void ProgressWriter::print_out_time(std::int64_t centiseconds) {
    printed_cs_ = centiseconds;
    if (!emit_progress_) return;
    // Flushed per line: spotDL reads the pipe line by line while we run.
    out_ << "out_time=" << format_centiseconds(centiseconds) << '\n' << std::flush;
}

}  // namespace audioconv
