# Can Android decode the downloads without FFmpeg?

Board task SPOTDL-20261212-AUDIOCONV-01-SPIKE, run Dec 29, 2026. Throwaway test; nothing here is part of the app.

**Go, with the decoding done in Java (`MediaCodec`).** A plain native program, started the way the app starts
`libffmpeg.so` today, hangs on Android 7 and 17.

Tracks (of 5) with FFmpeg's sample rate and channels, a length within 0.05 s of `ffmpeg -i`, and matching sound:

| Android | API | Native program | Native + binder threads | Java MediaCodec |
|---|---|---|---|---|
| 7.0 | 24 | 0 (hangs) | 4 | 4 |
| 8.0 | 26 | 4 | 4 | 4 |
| 10 | 29 | 5 | 5 | 5 |
| 16 | 36 | 5 | 5 | 5 |
| 17 | 37.2 | 0 (hangs) | 5 | 5 |

- **Why it hangs:** on those versions the decoder answers over binder, and a plain executable has no binder threads.
  Starting them fixes it, but only through functions that are not in the public NDK, so Java is the safer base.
- **The missed track:** on Android 7 and 8 the 22,050 Hz AAC file is 0.073 s longer than `ffmpeg -i` says. Android
  leaves in the 1,024 encoder start samples that FFmpeg cuts (all three routes; also track 1, 0.03 s). The sound
  itself matches. The converter must cut them.
- **Opus** output keeps 648 extra samples (0.0135 s) at the end on every version. The converter should cut these too.
- **Match below 1.0** on tracks 2 and 3 is AAC noise substitution: track 1, made without it, matches exactly. For
  Opus the reference is FFmpeg with libopus, because FFmpeg's built-in decoder differs from libopus on track 5 (0.987).

Not tested: real phones or arm64 (these are x86_64 emulators), Android 9 (its image needs an SDK licence nobody has
accepted here), 11 to 15, real downloads, HE-AAC, a foreground service or Python as the parent process, and speed.

Commands: `.github/workflows/decode-spike.yml` runs `samples.sh`, `build.sh`, `run.sh` and `compare.py` in that order.
Logs per version: `results/`. Final run: https://github.com/tsrnc2/spotdl-native-android/actions/runs/52558109946
