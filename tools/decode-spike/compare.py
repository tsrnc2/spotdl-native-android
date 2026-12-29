"""Compare pulled WAV files with ffmpeg on the same input. usage: compare.py SAMPLES OUT_DIR"""
import array, json, math, pathlib, subprocess, sys, wave

samples, out = map(pathlib.Path, sys.argv[1:])
passed = {"native": 0, "pool": 0, "java": 0}


def left(path):
    with wave.open(str(path)) as w:
        a = array.array("h", w.readframes(w.getnframes()))
        return w.getframerate(), w.getnchannels(), w.getnframes(), a[::w.getnchannels()], a


def corr(x, y):
    d = math.sqrt(sum(i * i for i in x) * sum(i * i for i in y))
    return sum(i * j for i, j in zip(x, y)) / d if d else 0.0


print("| track | route | rate (ffmpeg) | channels | seconds | ffmpeg -i seconds | frames minus ffmpeg | offset | match | level | result |")
print("|---|---|---|---|---|---|---|---|---|---|---|")
for src in sorted(samples.iterdir()):
    p = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-of", "json", "-show_streams", "-show_format", src]))
    st, dur = p["streams"][0], float(p["format"]["duration"])
    rate, ch = int(st["sample_rate"]), st["channels"]
    ref = out / (src.name + ".ffmpeg.wav")
    # FFmpeg's built-in Opus decoder and libopus (which Android uses) differ on
    # the 24 kHz mono track by themselves (match 0.987), so libopus is the reference.
    dec = ["-c:a", "libopus"] if st["codec_name"] == "opus" else []
    subprocess.check_call(["ffmpeg", "-v", "error", "-y", *dec, "-i", src, "-c:a", "pcm_s16le", ref])
    _, _, rn, r, rall = left(ref)
    for route in passed:
        f = out / f"{src.name}.{route}.wav"
        if route == "pool" and not any(out.glob("*.pool.wav")):
            continue
        if not f.exists() or f.stat().st_size <= 44:
            print(f"| {src.name} | {route} | - | - | - | {dur:.3f} | - | - | - | - | FAIL no audio |")
            continue
        wr, wc, wn, w, wall = left(f)
        at, n = rate * 3, 800
        win = r[at:at + n]
        lag = max(range(-3000, 3001), key=lambda k: corr(win, w[at + k:at + k + n]))
        # whole-file match at that offset, all channels
        a, b = rall[at * wc:], wall[(at + lag) * wc:]
        c = corr(a, b) if wc == ch else 0.0
        level = sum(i * j for i, j in zip(a, b)) / sum(i * i for i in a) if wc == ch else 0.0
        good = wr == rate and wc == ch and abs(wn / wr - dur) <= 0.05 and c > 0.99 and 0.98 < level < 1.02
        passed[route] += good
        print(f"| {src.name} | {route} | {wr} ({rate}) | {wc} ({ch}) | {wn / wr:.3f} | {dur:.3f} | {wn - rn:+d} | {lag:+d} | {c:.5f} | {level:.3f} | {'PASS' if good else 'FAIL'} |")
n = len(list(samples.iterdir()))
print("\nRESULT " + ", ".join(f"{k} {v}/{n}" for k, v in passed.items()))
sys.exit(n not in passed.values())  # at least one route must decode every track
