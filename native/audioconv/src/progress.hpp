// audioconv: the two kinds of line spotDL reads from the converter's output.
//
//   Duration: HH:MM:SS.cc      once, before any progress line
//   out_time=HH:MM:SS.cc       while converting, when `-progress -` was given
//
// spotDL divides out_time by Duration to move its progress bar, so out_time
// never exceeds the printed Duration and never goes backwards.
#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>

namespace audioconv {

// HH:MM:SS.cc from a count of centiseconds. Negative counts print as zero.
// Hours use two digits; inputs of 100 hours or more are clamped to 99:59:59.99
// because spotDL's pattern only accepts two hour digits.
std::string format_centiseconds(std::int64_t centiseconds);

// What a conversion reports while it runs.
class ProgressSink {
public:
    virtual ~ProgressSink() = default;
    // Total length of the audio. Call once, before advance().
    virtual void begin(std::int64_t duration_us) = 0;
    // Length of audio written so far.
    virtual void advance(std::int64_t out_time_us) = 0;
};

class ProgressWriter final : public ProgressSink {
public:
    // A progress line is printed when out_time moved by at least `min_step_us`
    // since the last printed line.
    ProgressWriter(std::ostream& out, bool emit_progress, std::int64_t min_step_us = 500'000);

    void begin(std::int64_t duration_us) override;
    void advance(std::int64_t out_time_us) override;
    // Prints the last position reached if it was not printed yet.
    void finish();

    bool began() const { return began_; }

private:
    void print_out_time(std::int64_t centiseconds);

    std::ostream& out_;
    bool emit_progress_;
    std::int64_t min_step_cs_;
    bool began_ = false;
    std::int64_t duration_cs_ = 0;
    std::int64_t position_cs_ = 0;
    std::int64_t printed_cs_ = -1;
};

}  // namespace audioconv
