# audioconv

A C++20 program that answers the FFmpeg command line spotDL uses, so the app can later run it in place of
the bundled `libffmpeg.so` without changing spotDL. Clank board task `SPOTDL-20261212-AUDIOCONV-02-CLI-CONTRACT`.

**State: command-line contract only.** There is no codec backend yet (steps 03 and 04). The shipped program
accepts spotDL's arguments and then refuses the conversion with exit code 3; it never reports a conversion
it did not do. It is not packaged into the app, and the FFmpeg bundle is untouched (the switch is step 05).

No third-party code: the C++ standard library and POSIX `stat` only. Python appears in one test.

## The contract

Source: `convert()`, `get_ffmpeg_version()` and `is_ffmpeg_installed()` in
`app/src/main/python/spotdl/utils/ffmpeg.py` (spotDL at `fa5471f`).

### `-version`

```
ffmpeg version 0.1.0-audioconv Copyright (c) 2026-2026 the spotdl-native-android authors
audioconv 0.1.0: audio converter that answers the FFmpeg command line of spotdl/utils/ffmpeg.py at fa5471f. This program is not FFmpeg.
codecs: none (command-line contract build)
```

The first line carries the two patterns spotDL searches for (`ffmpeg version \w?(\d+\.)?(\d+)` and
`Copyright \(c\) \d\d\d\d\-\d\d\d\d`). spotDL reads version `0.1` and build year `2026`; it only reports
them in error records. The number is audioconv's own version.

### Conversion

```
audioconv [-nostdin] [-y] -i INPUT [-movflags +faststart] [-v debug] [-progress -] [-nostats]
          [-vn] (-c:a | -codec:a) CODEC [-sample_fmt s16] [-b:a RATE | -q:a 0..9] OUTPUT
```

| spotDL output | Arguments after the fixed head | Output file |
|---|---|---|
| mp3 | `-codec:a libmp3lame` | `.mp3` |
| flac | `-codec:a flac -sample_fmt s16` | `.flac` |
| ogg | `-codec:a libvorbis` | `.ogg` |
| opus, input not webm | `-c:a libopus` | `.opus` |
| m4a | `-codec:a aac` | `.m4a` |
| wav | `-codec:a pcm_s16le` | `.wav` |
| opus from webm (copy) | `-vn -c:a copy` | `.opus` |
| m4a from m4a, no bitrate (copy) | `-vn -c:a copy` | `.m4a` |

Rules:

- Every option may appear once. The output file is the last argument and its extension must fit the codec.
- `-b:a` takes digits with an optional `k` or `M` (`128k`). `-q:a` takes `0` to `9`. Not both.
- spotDL appends its bitrate to every command, including stream copies (webm to opus is copied even when
  a bitrate is set) and lossless output. There the bitrate has no meaning: audioconv drops it and prints
  `audioconv: warning: ... has no effect` on standard error.
- `-i` keeps its value as given; a value containing `://` is treated as a URL and not checked as a file.
- **Anything else is an error**: unknown options (including anything from spotDL's `--ffmpeg-args`),
  other values for `-movflags`, `-v`, `-progress`, `-sample_fmt`, other codecs, repeated options.

### Output

Standard output, each line flushed as it is written:

```
Duration: HH:MM:SS.cc      once, when the length is known
out_time=HH:MM:SS.cc       with -progress -, about one line per 0.5 s of audio written, and one at the end
```

`Duration` is rounded up and `out_time` rounded down to the hundredth, `out_time` never goes backwards
and never passes `Duration`, so spotDL's percentage stays within 0 to 100. Lengths of 100 hours or more
print as `99:59:59.99`. Warnings and errors go to standard error as `audioconv: warning: ...` and
`audioconv: error: ...`.

### Exit codes

| Code | Meaning |
|---|---|
| 0 | Converted. |
| 1 | The conversion started and failed. |
| 2 | The command line was not accepted. The accepted form is printed. |
| 3 | Accepted, but this build cannot do it (today: every conversion). |
| 4 | Input file not found, or output exists and `-y` was not given. |

spotDL treats every non-zero code as a failed conversion and keeps the program's output as the error text.

## How it fits with Java decoding (proposed, not built or tested)

Step 01 found that a plain spawned native program gets no audio from Android's decoder on Android 7 and 17
(emulators), while decoding with `MediaCodec` in Java worked on every version tried. So audioconv does not
decode. Proposed split, to be proven in step 03:

- **Process ownership.** spotDL still starts audioconv with `subprocess`, unchanged. audioconv owns the
  command line, the `Duration` and `out_time` lines, the exit code, encoding and the output file. The app
  process (the Java foreground service) owns decoding: a decode server using `MediaExtractor` and
  `MediaCodec` (public API only) on a Unix-domain socket in the app's private files directory.
- **Finding the server.** `spotdl_runner.py` (the app's own glue, not the vendored spotDL) sets
  `AUDIOCONV_DECODE_SOCKET` next to `LD_LIBRARY_PATH`. If it is unset or unreachable, audioconv exits
  non-zero with a readable error. No silent fallback.
- **How PCM crosses.** A versioned, framed protocol: audioconv sends `OPEN(input)`; the server answers
  `FORMAT(sample_rate, channels, duration_us)`, then length-prefixed interleaved 16-bit PCM chunks, then
  `END` or `ERROR(message)`. A blocking socket gives back-pressure. The server checks the peer's uid. When
  spotDL kills audioconv, the socket closes and the server stops the decoder. The trims step 01 found
  (1,024 AAC start samples on Android 7 and 8, 648 Opus end samples) belong to the server.
- **How progress crosses.** It does not need to: audioconv prints `Duration` from `FORMAT` and derives
  `out_time` from the PCM frames it has written.
- **Copies** (`-vn -c:a copy`) need no decoder; how to remux is left to steps 03 and 04.

Rejected: starting binder threads inside the executable (works, but only through functions outside the
public NDK); converting in-process through JNI (spotDL would have to change).

In the code, the seam is `Pipeline` in `src/pipeline.hpp`. Steps 03 and 04 implement it; nothing on the
command-line side should need to change.

## Build and test

Host (any Linux with CMake 3.22+, a C++20 compiler, Python 3 for one test):

```
cmake -S native/audioconv -B build/audioconv -DCMAKE_BUILD_TYPE=Release
cmake --build build/audioconv -j
ctest --test-dir build/audioconv --output-on-failure
```

- `unit` runs `audioconv_tests`: the parser over spotDL's argument sets, the output lines, the exit codes.
- `spotdl_contract` runs spotDL's own `is_ffmpeg_installed`, `get_ffmpeg_version` and `convert` (loaded
  unchanged from the app's vendored copy) against `audioconv` and against `audioconv_fake`.
- `audioconv_fake` is **test only**: the same command-line front end with a pipeline that converts nothing
  and only reports progress. It exists so spotDL's progress loop can be run. It is never packaged.

Android (NDK r26 or newer):

```
cmake -S native/audioconv -B build/audioconv-arm64 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24
cmake --build build/audioconv-arm64 -j
```

This produces `libaudioconv.so`, an executable named like a library so the installer will extract it
beside `libffmpeg.so` once it is packaged.

## Not covered yet

- Any real conversion, and with it the acceptance point "the progress bar moves in the app".
- The decode server, its protocol and the socket, on any device.
- Packaging into the APK and the switch away from `libffmpeg.so`.
- Callers other than spotDL's `convert()`. yt-dlp is not given this program's path today.
