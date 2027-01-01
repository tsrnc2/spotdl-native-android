# audioconv

A C++20 program that answers the FFmpeg command line spotDL uses, so the app can later run it in place of
the bundled `libffmpeg.so` without changing spotDL. Clank board tasks `SPOTDL-20261212-AUDIOCONV-02-CLI-CONTRACT`
(command line), `SPOTDL-20261212-AUDIOCONV-03-MP3-M4A-WAV` and `SPOTDL-20261212-AUDIOCONV-04-OPUS-OGG-FLAC` (conversions).

**State: all six formats of spotDL work** (mp3, m4a, wav, opus, ogg, flac). It is not packaged into the app, and the
FFmpeg bundle is untouched (the switch is step 05).

No third-party code in this folder: the C++ standard library, POSIX and Android's public API. MP3, Opus and Vorbis
encoding use the app's own `libmp3lame.so` (LAME, LGPL), `libopus.so`, `libvorbis.so`, `libvorbisenc.so` and `libogg.so`
(BSD), loaded at run time. Python and the FFmpeg program appear in tests only.

## The contract

Source: `convert()`, `get_ffmpeg_version()` and `is_ffmpeg_installed()` in
`app/src/main/python/spotdl/utils/ffmpeg.py` (spotDL at `fa5471f`).

### `-version`

```
ffmpeg version 0.3.0-audioconv Copyright (c) 2026-2026 the spotdl-native-android authors
audioconv 0.3.0: audio converter that answers the FFmpeg command line of spotdl/utils/ffmpeg.py at fa5471f. This program is not FFmpeg.
codecs: mp3 (LAME), m4a (copy, or Android's AAC encoder), opus (copy, or libopus), ogg (libvorbis), flac, wav
```

The first line carries the two patterns spotDL searches for (`ffmpeg version \w?(\d+\.)?(\d+)` and
`Copyright \(c\) \d\d\d\d\-\d\d\d\d`). spotDL reads version `0.3` and build year `2026`; it only reports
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
| 3 | Accepted, but this build cannot do it: an input that is not AAC in MP4 or Opus in WebM, more than two channels (unless copied), `-q:a` for m4a or opus (FFmpeg fails on opus too), a missing encoder library, or no way to reach the app's codecs. |
| 4 | Input file not found, or output exists and `-y` was not given. |

spotDL treats every non-zero code as a failed conversion and keeps the program's output as the error text.

## How a conversion runs

```
spotDL --starts--> audioconv                                   app process
                   reads the m4a or webm file
                   compressed packets  --- private socket ---> MediaCodec decoder (Java)
                   trims, encodes, writes  <--- samples -----
```

- **Why the app decodes.** Step 01 found that MediaCodec hangs in a native program on Android 7 and 17 and works in
  Java on every version tried. `android/server/.../AudioCodecServer.java` therefore runs MediaCodec in the app's
  process and lends it to audioconv over a Unix socket in the app's private files. One connection is one decoder or
  AAC encoder. It never opens files and refuses other users. When spotDL kills audioconv, the socket closes and the
  codec is released. The messages are listed in `src/codec_client.hpp`.
- **Why audioconv reads and writes the files itself.** The board task proposed `AMediaExtractor` and `AMediaMuxer`.
  Their results differ by version: Android 7 and 8 leave in the 1,024 AAC start samples, no version cuts the end of
  Opus tracks, and Android 7 reports 2.0 s for a fragmented 10.7 s file. With our own small readers and m4a writer the
  start and end are right on every version, the copy needs no codec at all, and everything except MediaCodec
  can be tested on a computer.
- **Finding the server.** audioconv reads the socket's path from `AUDIOCONV_CODEC_SOCKET`. If it is unset or
  nobody answers, a conversion that needs a codec fails with a readable error. There is no silent fallback.
- **Android's own codecs.** The server prefers Android's software codecs (`c2.android.*`, `OMX.google.*`), which
  behave alike on every phone. Its AAC encoder puts 2,048 samples before the track without saying so; the server
  states that number and the emulator tests check it to the sample.

| Output | How |
|---|---|
| mp3 | Decoded samples into LAME at `-b:a` (128k if none) or `-q:a`. LAME's info frame tells players the exact length. |
| m4a, copy | AAC packets are copied unchanged into a new m4a. No codec is used. |
| m4a, encoded | Decoded samples into Android's AAC encoder at `-b:a` (128k if none). |
| wav | Decoded samples, 16-bit. |
| opus, copy | Opus packets from WebM are copied unchanged into Ogg pages. No codec is used. |
| opus, encoded | Decoded samples, brought to 48 kHz, into libopus at `-b:a` (96k stereo, 64k mono if none), as FFmpeg sets it. |
| ogg | Decoded samples into libvorbis at `-b:a` or `-q:a` (3 if none), as FFmpeg sets it. |
| flac | Decoded samples, 16-bit, through our own encoder, with the MD5 sum that lets players prove them unchanged. |

**Ogg pages** (`src/ogg.cpp`) are our own: about one second each, every one with its checksum and the exact position in
samples, so players know the length and can seek. The last position cuts the padding at the end to the sample. Packets
that lie wholly in the padding are left out of a copy. A packet of an impossible length is an error, because every later
position would be wrong.

**Why FLAC and the resampler are our own code** and not libFLAC and the one of speexdsp, which the board task named. Both
can be checked completely: a FLAC file either gives back the same samples or it does not, and a resampler's error can be
measured with pure tones (more than 85 dB below the tone up to 80 % of the band). That is about 600 lines, MD5
included, against two more libraries to build, license and update. The FLAC files are about as large as FFmpeg's.
libopus and libvorbis are different: how good they sound is years of tuning that no test here could show, and the app
already has them.

**Vorbis bitrates.** libvorbis refuses bitrates that do not fit the track, such as 128k for 22,050 Hz mono. FFmpeg then
fails; audioconv takes the nearest bitrate that works, as LAME does for mp3, or quality 3 where libvorbis knows no
bitrates at all (64 kHz and above).

The app always passes 128k, and spotDL then re-encodes m4a downloads instead of copying them (it copies only when the
bitrate is off). audioconv follows spotDL's arguments, as FFmpeg does.

The output is written as `OUTPUT.part` and renamed when it is complete, so a failed or killed conversion never leaves
a half file under the real name. A killed one leaves the `.part` file. Names of 251 to 255 bytes have no room for
`.part`; the part file is then `audioconv-HASH.part` in the same folder.

A decoder that stops early, or a download that is cut short, is an error and not a shorter track. Lengths are only what
the file claims: a track of 100 hours or more is refused, and room for the m4a index is limited by the packets that are
really there.

## Build and test

Host (any Linux with CMake 3.22+, a C++20 compiler and Python 3; the third test also needs `ffmpeg`, LAME,
libopus, libvorbis, numpy and mutagen; `flac` is used if it is there):

```
cmake -S native/audioconv -B build/audioconv -DCMAKE_BUILD_TYPE=Release -DAUDIOCONV_CONVERT_TEST=ON
cmake --build build/audioconv -j
ctest --test-dir build/audioconv --output-on-failure
```

- `unit` runs `audioconv_tests`: the parser over spotDL's argument sets, the output lines, the exit codes, the
  readers, writers and trims, 9,000 damaged files through the readers and, on the host, 4,200 through the whole conversion.
  Ogg pages and FLAC files are taken apart by readers that share no code with the writers.
- `spotdl_contract` runs spotDL's own `is_ffmpeg_installed`, `get_ffmpeg_version` and `convert` (loaded
  unchanged from the app's vendored copy) against `audioconv` and against `audioconv_fake`.
- `convert` converts seven synthetic downloads through spotDL's `convert()` and compares each file with FFmpeg's for
  the same arguments: length, position to the sample, likeness to the input, identical packets for copies, and tags and
  cover put on by spotDL's own `embed_metadata`. `tests/ogg_check.py` checks every Ogg page, before and after tagging, and
  that the file holds exactly the samples of the wav file. FLAC must decode to the wav file's samples, bit for bit. `tests/codec_server.py` stands in for the app's server.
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

CI (`.github/workflows/audioconv.yml`) repeats this on emulators with the real server: `android/testapp` starts
`libaudioconv.so` the way spotDL starts FFmpeg, the files are compared with FFmpeg's in the same way, tagged, and
played to the end by the system's `MediaPlayer`.

Results of the last run, 60 files per version (seven inputs to mp3 and ogg at 128k and variable, m4a, opus, flac and wav,
and the copies):

| Android | API | Program and encoders | Files that match FFmpeg's | Tags and cover | Played to the end |
|---|---|---|---|---|---|
| 7.0 | 24 | x86_64 | 60 | 60 | 60 |
| 8.0 | 26 | x86_64 | 60 | 60 | 60 |
| 10 | 29 | x86_64 | 60 | 60 | 60 |
| 14 | 34 | arm64, the app's own encoders, translated by the emulator | 60 | 60 | 60 |
| 16 | 36 | x86_64 | 60 | 60 | 60 |
| 17 | 37.2 | x86_64 | 60 | 60 | 60 |

The largest difference in length was 27 ms (limit: 50 ms). Most of it is the padding at the end of an AAC file, which
audioconv cuts and FFmpeg keeps.

## Not covered yet

- A real phone. The arm64 program and the app's own encoders ran only through an emulator's translation.
- Licence notices in the app for LAME, libopus, libvorbis and libogg. They are in the app today without one.
- The app itself: nothing starts `AudioCodecServer` or sets `AUDIOCONV_CODEC_SOCKET` in it yet, and the parent process
  in the tests is a Java activity, not Python in the foreground service (step 05).
- Speed on a phone. Emulator times vary too much to say: a 240 s track took 4 to 8 s on Android 16 and 17 and up to
  two minutes on the single-core Android 7, 8 and 10 emulators.
- Real downloads, HE-AAC, more than two channels, and AAC with `-q:a`.
- Callers other than spotDL's `convert()`. yt-dlp is not given this program's path today.
