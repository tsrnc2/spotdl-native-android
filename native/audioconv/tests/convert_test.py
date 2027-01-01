"""Converts real files on the host through spotDL's own convert() and compares them with FFmpeg's.

Decoding and AAC encoding come from codec_server.py (FFmpeg behind the app's protocol);
everything else is the shipped program. Test only.

usage: convert_test.py --audioconv PROGRAM --spotdl-utils DIR [--work DIR]
"""

import argparse
import concurrent.futures
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from codec_server import CodecServer  # noqa: E402
from compare import KINDS, kinds_for  # noqa: E402
from spotdl_contract_test import load_spotdl_ffmpeg  # noqa: E402

OPTIONS = None
# What spotDL is set to.
BITRATES = {"128k": "128k", "vbr5": "5", "aac": "128k", "copy": None, "pcm": "128k", "opus": "128k", "stream": "128k",
            "vorbis": "128k", "vorbis5": "5", "flac": "128k"}


class ConvertTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = OPTIONS.work or Path(tempfile.mkdtemp(prefix="audioconv-convert-"))
        cls.samples, cls.out = cls.work / "samples", cls.work / "out"
        cls.out.mkdir(parents=True, exist_ok=True)
        subprocess.run([HERE / "samples.sh", cls.samples], check=True)
        cls.server = CodecServer(str(cls.work / "codec.sock"))
        cls.ffmpeg = load_spotdl_ffmpeg(OPTIONS.spotdl_utils, cls.work)
        cls.song = cls.samples / "1-aac-44100-stereo.m4a"

    @classmethod
    def tearDownClass(cls):
        cls.server.close()

    def setUp(self):
        os.environ["AUDIOCONV_CODEC_SOCKET"] = self.server.path
        os.environ.pop("AUDIOCONV_TEST_FAULT", None)

    def test_files_match_ffmpeg(self):
        def convert(job):
            sample, kind = job
            extension, seen = KINDS[kind][0], []
            target = self.out / f"{sample.name}__{kind}.{extension}"
            return *self.ffmpeg.convert(
                sample, target, OPTIONS.audioconv, extension, BITRATES[kind], None, seen.append
            ), seen

        jobs = [(sample, kind) for sample in sorted(self.samples.iterdir()) for kind in kinds_for(sample)]
        with concurrent.futures.ThreadPoolExecutor() as pool:
            for ok, error, seen in pool.map(convert, jobs):
                self.assertTrue(ok, error)
                self.assertEqual((seen, seen[-1]), (sorted(seen), 100))
                self.assertGreater(len(set(seen)), 4, "progress did not move")
        command = [sys.executable, "-I", HERE / "compare.py", self.samples, self.out,
                   "--tagged", self.work / "tagged", "--spotdl-utils", OPTIONS.spotdl_utils]
        self.assertEqual(subprocess.run(command).returncode, 0)

    def assert_fails(self, code, text, source=None, output_format="mp3"):
        target = self.work / f"failed.{output_format}"
        ok, error = self.ffmpeg.convert(source or self.song, target, OPTIONS.audioconv, output_format, "128k")
        self.assertFalse(ok)
        self.assertEqual(error["return_code"], code, error)
        self.assertIn(text, error["error"])
        self.assertEqual(list(self.work.glob("failed.*")), [], "a failed conversion left a file")

    def test_no_server(self):
        os.environ["AUDIOCONV_CODEC_SOCKET"] = str(self.work / "nothing.sock")
        self.assert_fails(3, "cannot reach the app's audio codecs")
        del os.environ["AUDIOCONV_CODEC_SOCKET"]
        self.assert_fails(3, "AUDIOCONV_CODEC_SOCKET is not set")

    def test_codec_failures(self):
        os.environ["AUDIOCONV_TEST_FAULT"] = "short"
        self.assert_fails(1, "decoder stopped after")
        for output_format in ("m4a", "opus", "ogg", "flac"):
            self.assert_fails(1, "decoder stopped after", output_format=output_format)
        os.environ["AUDIOCONV_TEST_FAULT"] = "error"
        self.assert_fails(1, "decoder failed: requested by the test")

    def test_truncated_download(self):
        for sample in (self.song, self.samples / "2-aac-48000-stereo-fragmented.m4a",
                       self.samples / "4-opus-48000-stereo.webm"):
            cut = self.work / ("cut" + sample.suffix)
            cut.write_bytes(sample.read_bytes()[:-5000])
            self.assert_fails(1, "cut short", source=cut)
            self.assert_fails(1, "cut short", source=cut, output_format="opus")

    def test_damaged_lengths(self):
        """Files that claim far more audio than they hold (before: a crash, and gigabytes of index)."""
        damaged = self.work / "damaged.m4a"
        # No edit list, which would state the true length beside the false one.
        data = bytearray((self.samples / "6-aac-44100-no-edit-list.m4a").read_bytes())
        duration = data.index(b"stts") + 16
        for value, text in ((1 << 31, "100 hours"), (1024 | 1 << 24, "decoder stopped after")):
            data[duration : duration + 4] = value.to_bytes(4, "big")
            damaged.write_bytes(data)
            for output_format in ("m4a", "mp3", "wav", "opus", "ogg", "flac"):
                self.assert_fails(1, text, source=damaged, output_format=output_format)

    def test_longest_file_name(self):
        for extension in ("m4a", "mp3", "wav", "ogg", "opus", "flac"):
            folder = self.work / f"long-{extension}"
            folder.mkdir()
            target = folder / ("é" * ((254 - len(extension)) // 2) + "a" * (len(extension) % 2) + "." + extension)
            self.assertEqual(len(os.fsencode(target.name)), 255)
            ok, error = self.ffmpeg.convert(self.song, target, OPTIONS.audioconv, extension, "128k")
            self.assertTrue(ok, error)
            self.assertEqual(list(folder.iterdir()), [target])

    def test_killed_program_ends_its_sessions(self):
        target = self.work / "killed.mp3"
        process = subprocess.Popen(
            [OPTIONS.audioconv, "-y", "-i", self.samples / "7-opus-song-length.webm", "-c:a", "libmp3lame", target],
            stdout=subprocess.DEVNULL,
        )
        time.sleep(0.3)
        process.send_signal(signal.SIGKILL)
        process.wait()
        self.assertFalse(target.exists())
        for _ in range(200):
            if self.server.sessions == 0:
                return
            time.sleep(0.05)
        self.fail("the server kept a session of a dead program")


def main():
    global OPTIONS
    parser = argparse.ArgumentParser()
    parser.add_argument("--audioconv", required=True)
    parser.add_argument("--spotdl-utils", required=True, type=lambda text: Path(text).resolve())
    parser.add_argument("--work", type=Path)
    OPTIONS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest], verbosity=2)


if __name__ == "__main__":
    main()
