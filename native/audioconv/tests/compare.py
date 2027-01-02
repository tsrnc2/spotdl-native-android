"""Compares audioconv's files with FFmpeg's for the same inputs and arguments.

usage: compare.py SAMPLES CONVERTED [--tagged DIR --spotdl-utils DIR]

CONVERTED holds SAMPLE__KIND.EXT files (kinds below). With --tagged, spotDL's own
embed_metadata puts tags and a cover on copies of them, and they are checked again.
Needs ffmpeg, numpy and, for the tags, mutagen.
"""

import argparse
import concurrent.futures
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy

# Kind: extension and the arguments spotDL gives for it.
KINDS = {
    "128k": ("mp3", ["-codec:a", "libmp3lame", "-b:a", "128k"]),
    "vbr5": ("mp3", ["-codec:a", "libmp3lame", "-q:a", "5"]),
    "aac": ("m4a", ["-codec:a", "aac", "-b:a", "128k"]),
    "copy": ("m4a", ["-vn", "-c:a", "copy"]),
    "pcm": ("wav", ["-codec:a", "pcm_s16le"]),
}
MAX_DIFFERENCE = 0.050  # seconds, from the board task


def kinds_for(sample: Path) -> list:
    return [kind for kind in KINDS if kind != "copy" or sample.suffix == ".m4a"]


def run(*command) -> bytes:
    return subprocess.run([str(part) for part in command], stdout=subprocess.PIPE, check=True).stdout


def probe(path: Path) -> dict:
    data = json.loads(run("ffprobe", "-v", "error", "-of", "json", "-show_streams", "-show_format", path))
    stream = next(stream for stream in data["streams"] if stream["codec_type"] == "audio")
    return {
        "codec": stream["codec_name"],
        "rate": int(stream["sample_rate"]),
        "channels": stream["channels"],
        "seconds": float(data["format"]["duration"]),
    }


def decoder(sample: Path) -> list:
    # Android's Opus decoder is libopus; FFmpeg's built-in one sounds slightly different.
    return ["-c:a", "libopus"] if sample.suffix == ".webm" else []


def pcm(path: Path, rate: int, channels: int, options=()) -> numpy.ndarray:
    raw = run("ffmpeg", "-nostdin", "-v", "error", *options, "-i", path, "-map", "0:a", "-ar", rate, "-ac", channels,
              "-f", "s16le", "-")
    return numpy.frombuffer(raw, "<i2").reshape(-1, channels).astype(numpy.float32)


def packets(path: Path) -> list:
    text = run("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:a", "-c", "copy", "-f", "framemd5", "-").decode()
    return [line.split(",")[-1].strip() for line in text.splitlines() if not line.startswith("#")]


def offset_and_match(reference: numpy.ndarray, other: numpy.ndarray) -> tuple:
    """How many samples `other` is late, and how alike the two are at that offset."""
    size = 1 << 17
    a, b = reference[:size].mean(axis=1), other[:size].mean(axis=1)
    spectrum = numpy.fft.rfft(b, 2 * size) * numpy.conj(numpy.fft.rfft(a, 2 * size))
    late = int(numpy.argmax(numpy.fft.irfft(spectrum)))
    late -= 2 * size if late > size else 0
    a, b = reference[max(0, -late):], other[max(0, late):]
    length = min(len(a), len(b))
    a, b = a[:length].ravel(), b[:length].ravel()
    return late, float(a @ b / numpy.sqrt((a @ a) * (b @ b)))


def index_before_audio(path: Path) -> bool:
    data, at, order = path.read_bytes(), 0, []
    while at < len(data):
        size = int.from_bytes(data[at : at + 4], "big")
        order.append(data[at + 4 : at + 8])
        at += size
    return at == len(data) and order.index(b"moov") < order.index(b"mdat")


def ffmpeg_convert(sample: Path, kind: str, target: Path) -> None:
    run("ffmpeg", "-nostdin", "-y", "-v", "error", *decoder(sample), "-i", sample, "-movflags", "+faststart",
        *KINDS[kind][1], target)


def check(sample: Path, kind: str, converted: Path, scratch: Path) -> tuple:
    extension = KINDS[kind][0]
    ours, theirs = converted / f"{sample.name}__{kind}.{extension}", scratch / f"{sample.name}__{kind}.{extension}"
    if not ours.exists():
        return f"| {sample.name} | {kind} | - | - | - | - | - | FAIL: no file |", False
    ffmpeg_convert(sample, kind, theirs)
    a, b = probe(ours), probe(theirs)
    source = pcm(sample, b["rate"], b["channels"], decoder(sample))
    our_late, our_match = offset_and_match(source, pcm(ours, b["rate"], b["channels"]))
    late, match = offset_and_match(source, pcm(theirs, b["rate"], b["channels"]))
    problems = []
    if (a["codec"], a["rate"], a["channels"]) != (b["codec"], b["rate"], b["channels"]):
        problems.append(f"format {a} instead of {b}")
    if abs(a["seconds"] - b["seconds"]) > MAX_DIFFERENCE:
        problems.append("length")
    if abs(our_late) > 1:
        problems.append("sound is shifted")
    if our_match < match - 0.02:
        problems.append("sound differs")
    if extension == "wav" and our_match < 0.999:
        problems.append("sound differs from the source")
    if extension == "m4a" and not index_before_audio(ours):
        problems.append("index after audio")
    if kind == "copy" and packets(ours) != packets(sample):
        problems.append("packets are not identical")
    row = (f"| {sample.name} | {kind}.{extension} | {a['seconds']:.3f} | {b['seconds']:.3f} | "
           f"{(a['seconds'] - b['seconds']) * 1000:+.1f} ms | {our_late:+d} ({late:+d}) | {our_match:.4f} ({match:.4f}) | "
           f"{'FAIL: ' + ', '.join(problems) if problems else 'PASS'} |")
    return row, not problems


def tag_check(path: Path, tagged: Path, embed) -> str:
    """Tags a copy the way spotDL does; returns what is wrong with it, or nothing."""
    copy = tagged / path.name
    shutil.copy(path, copy)
    before, problems = probe(copy), embed(copy)
    after = probe(copy)
    if abs(before["seconds"] - after["seconds"]) > 0.001:
        problems.append("length changed")
    if packets(copy) != packets(path):
        problems.append("audio changed")
    return ", ".join(problems)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("samples", type=Path)
    parser.add_argument("converted", type=Path)
    parser.add_argument("--tagged", type=Path)
    parser.add_argument("--spotdl-utils", type=Path)
    options = parser.parse_args()
    jobs = [(sample, kind) for sample in sorted(options.samples.iterdir()) for kind in kinds_for(sample)]
    good = True
    print("| Input | Output | Seconds | FFmpeg | Difference | Samples late (FFmpeg) | Match with input (FFmpeg) | Result |")
    print("|---|---|---|---|---|---|---|---|")
    with tempfile.TemporaryDirectory() as scratch, concurrent.futures.ThreadPoolExecutor() as pool:
        rows = list(pool.map(lambda job: check(*job, options.converted, Path(scratch)), jobs))
        if options.tagged:  # FFmpeg's own long MP3, for the player test
            options.tagged.mkdir(parents=True, exist_ok=True)
            for path in Path(scratch).glob("7-*__128k.mp3"):
                shutil.copy(path, options.tagged / f"ffmpeg-{path.name}")
    for row, passed in rows:
        print(row)
        good &= passed
    print(f"\n{sum(passed for _, passed in rows)} of {len(rows)} files match FFmpeg's.")
    if options.tagged:
        sys.path.insert(0, str(Path(__file__).parent))
        from spotdl_tags import embedder

        embed = embedder(options.spotdl_utils)
        paths = [options.converted / f"{sample.name}__{kind}.{KINDS[kind][0]}" for sample, kind in jobs]
        failures = {path.name: problem for path in paths if (problem := tag_check(path, options.tagged, embed))}
        print(f"\nTags and cover: {len(paths) - len(failures)} of {len(paths)} files. {failures or ''}")
        good &= not failures
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
