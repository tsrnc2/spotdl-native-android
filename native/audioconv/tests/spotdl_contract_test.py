"""Runs spotDL's own ffmpeg functions against audioconv.

Test only. It loads the app's vendored spotdl/utils/ffmpeg.py unchanged (and
the real to_ms from formatter.py) and calls is_ffmpeg_installed,
get_ffmpeg_version and convert with:

  --audioconv  the shipped program (input that is not audio, so nothing converts)
  --fake       audioconv_fake: same command-line front end, pipeline replaced
               by one that only reports progress

Usage: python3 -I spotdl_contract_test.py --audioconv A --fake F --spotdl-utils DIR
"""

import argparse
import ast
import importlib.util
import itertools
import os
import sys
import tempfile
import types
import typing
import unittest
from pathlib import Path

OPTIONS = None
FFMPEG = None  # the loaded spotdl.utils.ffmpeg module


def load_spotdl_ffmpeg(utils_dir: Path, scratch: Path):
    """Import ffmpeg.py without importing the rest of spotDL (it needs yt-dlp and more)."""
    formatter_source = (utils_dir / "formatter.py").read_text(encoding="utf-8")
    to_ms_nodes = [
        node
        for node in ast.parse(formatter_source).body
        if isinstance(node, ast.FunctionDef) and node.name == "to_ms"
    ]
    assert len(to_ms_nodes) == 1, "to_ms not found in formatter.py"
    formatter = types.ModuleType("spotdl.utils.formatter")
    formatter.__dict__["Optional"] = typing.Optional
    exec(  # the real function body, compiled from the vendored file
        compile(ast.Module(body=to_ms_nodes, type_ignores=[]), str(utils_dir / "formatter.py"), "exec"),
        formatter.__dict__,
    )

    config = types.ModuleType("spotdl.utils.config")
    config.get_spotdl_path = lambda: scratch
    requests = types.ModuleType("requests")  # only used by download_ffmpeg, never called here

    package = types.ModuleType("spotdl")
    package.__path__ = []
    utils = types.ModuleType("spotdl.utils")
    utils.__path__ = []
    sys.modules.update(
        {
            "spotdl": package,
            "spotdl.utils": utils,
            "spotdl.utils.config": config,
            "spotdl.utils.formatter": formatter,
            "requests": requests,
        }
    )
    spec = importlib.util.spec_from_file_location("spotdl.utils.ffmpeg", utils_dir / "ffmpeg.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules["spotdl.utils.ffmpeg"] = module
    spec.loader.exec_module(module)
    return module


FORMATS = ["mp3", "flac", "ogg", "opus", "m4a", "wav"]
INPUT_EXTENSIONS = ["webm", "m4a"]
# None is spotDL's "disable"; "128k" is what the app sets; "5" is a variable bitrate.
BITRATES = [None, "128k", "320k", "5"]


class ContractTest(unittest.TestCase):
    def setUp(self):
        self.scratch = Path(tempfile.mkdtemp(prefix="audioconv-contract-"))
        os.environ["AUDIOCONV_FAKE_DURATION_MS"] = "3000"
        os.environ.pop("AUDIOCONV_FAKE_FAIL", None)

    def make_input(self, extension: str) -> Path:
        path = self.scratch / f"input.{extension}"
        path.write_bytes(b"not audio")
        return path

    # --- acceptance 1: is_ffmpeg_installed and get_ffmpeg_version accept it unchanged

    def test_is_ffmpeg_installed(self):
        self.assertTrue(FFMPEG.is_ffmpeg_installed(OPTIONS.audioconv))

    def test_get_ffmpeg_version(self):
        version, year = FFMPEG.get_ffmpeg_version(OPTIONS.audioconv)
        self.assertIsInstance(version, float)
        self.assertGreater(version, 0)
        self.assertIsInstance(year, int)
        self.assertGreaterEqual(year, 2026)

    # --- every argument set convert() builds is accepted by the parser

    def test_convert_matrix_is_accepted(self):
        count = 0
        for output_format, extension, bitrate in itertools.product(FORMATS, INPUT_EXTENSIONS, BITRATES):
            with self.subTest(format=output_format, input=extension, bitrate=bitrate):
                source = self.make_input(extension)
                target = self.scratch / f"out.{output_format}"
                os.environ["AUDIOCONV_FAKE_DURATION_MS"] = "200"
                ok, error = FFMPEG.convert(source, target, OPTIONS.fake, output_format, bitrate)
                self.assertTrue(ok, error)
                # The shipped program accepts the same arguments (exit 3 = accepted,
                # but not convertible: the input is not audio, or the format is
                # not built yet) and must not report success.
                ok, error = FFMPEG.convert(source, target, OPTIONS.audioconv, output_format, bitrate)
                self.assertFalse(ok)
                self.assertEqual(error["return_code"], 3, error)
                self.assertRegex(error["error"], "neither an MP4|cannot write this format yet|m4a needs a bitrate")
                count += 1
        self.assertEqual(count, len(FORMATS) * len(INPUT_EXTENSIONS) * len(BITRATES))

    # --- acceptance 2 (host part): spotDL's progress handler moves

    def test_progress_handler_moves(self):
        seen = []
        ok, error = FFMPEG.convert(
            self.make_input("webm"), self.scratch / "out.mp3", OPTIONS.fake, "mp3", "128k", None, seen.append
        )
        self.assertTrue(ok, error)
        self.assertEqual(seen[0], 0)
        self.assertEqual(seen[-1], 100)
        self.assertEqual(seen, sorted(seen))
        between = sorted({value for value in seen if 0 < value < 100})
        self.assertGreaterEqual(len(between), 3, seen)
        self.assertLessEqual(max(seen), 100)

    def test_failure_with_progress_handler(self):
        os.environ["AUDIOCONV_FAKE_FAIL"] = "1"
        seen = []
        ok, error = FFMPEG.convert(
            self.make_input("webm"), self.scratch / "out.mp3", OPTIONS.fake, "mp3", "128k", None, seen.append
        )
        self.assertFalse(ok)
        self.assertEqual(error["return_code"], 1)
        self.assertIn("fake failure requested", error["error"])
        self.assertIsInstance(error["version"], float)

    # --- acceptance 4: unknown flags fail loudly

    def test_unknown_flag_from_ffmpeg_args(self):
        for handler in (None, lambda _progress: None):
            with self.subTest(with_progress_handler=handler is not None):
                ok, error = FFMPEG.convert(
                    self.make_input("webm"),
                    self.scratch / "out.mp3",
                    OPTIONS.audioconv,
                    "mp3",
                    "128k",
                    "-af loudnorm",
                    handler,
                )
                self.assertFalse(ok)
                self.assertEqual(error["return_code"], 2, error)
                self.assertIn("unsupported option '-af'", error["error"])

    def test_missing_input(self):
        ok, error = FFMPEG.convert(
            self.scratch / "missing.webm", self.scratch / "out.mp3", OPTIONS.fake, "mp3", "128k"
        )
        self.assertFalse(ok)
        self.assertEqual(error["return_code"], 4, error)
        self.assertIn("input file not found", error["error"])


def main():
    global OPTIONS, FFMPEG
    parser = argparse.ArgumentParser()
    parser.add_argument("--audioconv", required=True)
    parser.add_argument("--fake", required=True)
    parser.add_argument("--spotdl-utils", required=True, type=Path)
    OPTIONS, rest = parser.parse_known_args()
    FFMPEG = load_spotdl_ffmpeg(OPTIONS.spotdl_utils.resolve(), Path(tempfile.mkdtemp(prefix="audioconv-spotdl-")))
    unittest.main(argv=[sys.argv[0], *rest], verbosity=2)


if __name__ == "__main__":
    main()
