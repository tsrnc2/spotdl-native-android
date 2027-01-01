// audioconv: version and contract identity.
#pragma once

namespace audioconv {

// Version of this program (not of FFmpeg).
inline constexpr const char kVersion[] = "0.3.0";

// The caller this command line is written for.
inline constexpr const char kContractSource[] = "spotdl/utils/ffmpeg.py at fa5471f";

// Years printed in the `Copyright (c) YYYY-YYYY` line that spotDL reads as the build year.
inline constexpr int kCopyrightFirstYear = 2026;
inline constexpr int kCopyrightLastYear = 2026;

}  // namespace audioconv
