"""Compare pulled WAV files with ffmpeg on the same input. usage: compare.py SAMPLES OUT_DIR"""
import array, json, math, pathlib, subprocess, sys, wave

samples, out = map(pathlib.Path, sys.argv[1:])
ok = True


def left(path):
    with wave.open(str(path)) as w:
        a = array.array("h", w.readframes(w.getnframes()))
        return w.getframerate(), w.getnchannels(), w.getnframes(), a[::w.getnchannels()], a


def corr(x, y):
    d = math.sqrt(sum(i * i for i in x) * sum(i * i for i in y))
    return sum(i * j for i, j in zip(x, y)) / d if d else 0.0


print("| track | route | rate (ffmpeg) | channels | seconds | ffmpeg -i seconds | frames minus ffmpeg | offset | match | result |")
print("|---|---|---|---|---|---|---|---|---|---|")
for src in sorted(samples.iterdir()):
    p = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-of", "json", "-show_streams", "-show_format", src]))
    st, dur = p["streams"][0], float(p["format"]["duration"])
    rate, ch = int(st["sample_rate"]), st["channels"]
    ref = out / (src.name + ".ffmpeg.wav")
    subprocess.check_call(["ffmpeg", "-v", "error", "-y", "-i", src, "-c:a", "pcm_s16le", ref])
    _, _, rn, r, rall = left(ref)
    for route in ("native", "java"):
        f = out / f"{src.name}.{route}.wav"
        if not f.exists() or f.stat().st_size <= 44:
            print(f"| {src.name} | {route} | - | - | - | {dur:.3f} | - | - | - | FAIL no audio |")
            ok &= route != "native"
            continue
        wr, wc, wn, w, wall = left(f)
        at, n = rate * 3, 800
        win = r[at:at + n]
        lag = max(range(-3000, 3001), key=lambda k: corr(win, w[at + k:at + k + n]))
        # whole-file match at that offset, all channels
        a, b = rall[at * wc:], wall[(at + lag) * wc:]
        c = corr(a, b) if wc == ch else 0.0
        good = wr == rate and wc == ch and abs(wn / wr - dur) <= 0.05 and c > 0.99
        ok &= good or route != "native"
        print(f"| {src.name} | {route} | {wr} ({rate}) | {wc} ({ch}) | {wn / wr:.3f} | {dur:.3f} | {wn - rn:+d} | {lag:+d} | {c:.5f} | {'PASS' if good else 'FAIL'} |")
sys.exit(not ok)
