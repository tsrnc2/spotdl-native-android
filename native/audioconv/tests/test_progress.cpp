#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "progress.hpp"

using namespace audioconv;

namespace {

std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);) out.push_back(line);
    return out;
}

// spotDL's DUR_REGEX and TIME_REGEX.
const std::regex kDuration(R"(Duration: (\d{2}):(\d{2}):(\d{2})\.(\d{2}))");
const std::regex kOutTime(R"(out_time=(\d{2}):(\d{2}):(\d{2})\.(\d{2}))");

}  // namespace

TEST(format_centiseconds_values) {
    CHECK_EQ(format_centiseconds(0), "00:00:00.00");
    CHECK_EQ(format_centiseconds(1), "00:00:00.01");
    CHECK_EQ(format_centiseconds(99), "00:00:00.99");
    CHECK_EQ(format_centiseconds(100), "00:00:01.00");
    CHECK_EQ(format_centiseconds(20541), "00:03:25.41");
    CHECK_EQ(format_centiseconds(360000), "01:00:00.00");
    CHECK_EQ(format_centiseconds(-5), "00:00:00.00");
    CHECK_EQ(format_centiseconds(35999999), "99:59:59.99");
    CHECK_EQ(format_centiseconds(36000000), "99:59:59.99");
}

TEST(duration_line_once_and_matches_spotdl_pattern) {
    std::ostringstream out;
    ProgressWriter writer(out, true);
    writer.begin(205'410'000);
    writer.begin(1);  // ignored
    const auto all = lines(out.str());
    CHECK_EQ(all.size(), 1u);
    CHECK_EQ(all[0], "Duration: 00:03:25.41");
    CHECK(std::regex_search(all[0], kDuration));
}

TEST(duration_rounds_up_position_rounds_down) {
    std::ostringstream out;
    ProgressWriter writer(out, true, 0);
    writer.begin(1'001'000);    // 1.001 s -> 1.01
    writer.advance(1'001'000);  // 1.001 s -> 1.00
    writer.finish();
    const auto all = lines(out.str());
    CHECK_EQ(all.size(), 2u);
    CHECK_EQ(all[0], "Duration: 00:00:01.01");
    CHECK_EQ(all[1], "out_time=00:00:01.00");
}

TEST(progress_lines_are_rate_limited_monotonic_and_capped) {
    std::ostringstream out;
    ProgressWriter writer(out, true, 500'000);
    writer.begin(3'000'000);
    for (std::int64_t us = 0; us <= 3'500'000; us += 100'000) writer.advance(us);
    writer.advance(1'000'000);  // going backwards is ignored
    writer.finish();
    const auto all = lines(out.str());
    CHECK(all.size() >= 2);
    std::string last;
    int progress_lines = 0;
    for (std::size_t i = 1; i < all.size(); ++i) {
        CHECK(std::regex_match(all[i], kOutTime));
        CHECK(all[i] > last);  // fixed-width text: string order is time order
        last = all[i];
        ++progress_lines;
    }
    CHECK_EQ(last, "out_time=00:00:03.00");  // capped at Duration
    CHECK(progress_lines >= 5);
    CHECK(progress_lines <= 8);  // 3 s at one line per 0.5 s, plus first and last
}

TEST(finish_prints_the_last_position_once) {
    std::ostringstream out;
    ProgressWriter writer(out, true, 500'000);
    writer.begin(10'000'000);
    writer.advance(100'000);  // first advance prints
    writer.advance(300'000);  // within the step: not printed yet
    writer.finish();
    writer.finish();
    const auto all = lines(out.str());
    CHECK_EQ(all.size(), 3u);
    if (all.size() == 3) {
        CHECK_EQ(all[1], "out_time=00:00:00.10");
        CHECK_EQ(all[2], "out_time=00:00:00.30");
    }
}

TEST(no_progress_lines_without_the_progress_option) {
    std::ostringstream out;
    ProgressWriter writer(out, false);
    writer.begin(2'000'000);
    writer.advance(1'000'000);
    writer.finish();
    CHECK_EQ(out.str(), "Duration: 00:00:02.00\n");
}

TEST(nothing_before_begin) {
    std::ostringstream out;
    ProgressWriter writer(out, true);
    writer.advance(1'000'000);
    writer.finish();
    CHECK_EQ(out.str(), "");
    CHECK(!writer.began());
}
