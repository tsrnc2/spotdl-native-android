"""Makes what the phone test needs besides the samples. usage: phone-assets.py SAMPLES OUT_DIR

OUT_DIR/ffmpeg: FFmpeg's own mp3 and m4a files for the short samples, to compare with on the phone.
OUT_DIR/listen: a short tune, for listening to the results.
"""

import concurrent.futures
import subprocess
import sys
from pathlib import Path

import numpy

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests"))
from compare import KINDS, ffmpeg_convert, kinds_for  # noqa: E402

RATE = 44100


def tune() -> numpy.ndarray:
    """Plucked broken chords (C, A minor, F, G, C), low notes left and high notes right."""
    chords = [(48, 52, 55, 60), (45, 48, 52, 57), (41, 45, 48, 53), (43, 47, 50, 55), (48, 52, 55, 60)]
    step = int(0.25 * RATE)
    out = numpy.zeros((step * 8 * len(chords) + 2 * RATE, 2))
    time = numpy.arange(2 * RATE) / RATE
    for bar, chord in enumerate(chords):
        for beat, note in enumerate([0, 1, 2, 3, 2, 3, 2, 1]):
            start = (bar * 8 + beat) * step
            pitch = 440 * 2 ** ((chord[note] + 12 - 69) / 12)
            sound = sum(numpy.sin(2 * numpy.pi * pitch * k * time) / k**2 for k in range(1, 6))
            sound *= numpy.exp(-3 * time) * numpy.minimum(time / 0.005, 1)
            right = 0.25 + note / 6
            out[start : start + len(time)] += 0.25 * numpy.outer(sound, [1 - right, right])
    return (numpy.clip(out, -1, 1) * 32767).astype("<i2")


def main() -> None:
    samples, out = map(Path, sys.argv[1:])
    (out / "ffmpeg").mkdir(parents=True)
    (out / "listen").mkdir()
    jobs = [(sample, kind) for sample in sorted(samples.iterdir()) if not sample.name.startswith("7-")
            for kind in kinds_for(sample) if kind != "pcm"]
    with concurrent.futures.ThreadPoolExecutor() as pool:
        list(pool.map(lambda job: ffmpeg_convert(
            *job, out / "ffmpeg" / f"{job[0].name}__{job[1]}.{KINDS[job[1]][0]}"), jobs))
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-f", "s16le", "-ar", str(RATE), "-ac", "2", "-i", "pipe:0",
                    "-c:a", "aac", "-b:a", "160k", str(out / "listen" / "tune.m4a")], input=tune().tobytes(), check=True)


if __name__ == "__main__":
    main()
