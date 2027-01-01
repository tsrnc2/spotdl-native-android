"""Runs spotDL's own embed_metadata, unchanged, with a made-up song and cover. Test only."""

import ast
import base64
import dataclasses
import importlib.util
import subprocess
import sys
import types
import typing
from pathlib import Path

from mutagen.flac import FLAC, Picture
from mutagen.id3 import ID3
from mutagen.mp4 import MP4
from mutagen.oggopus import OggOpus
from mutagen.oggvorbis import OggVorbis
from mutagen.wave import WAVE

COVER = subprocess.run(
    ["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc=s=640x640", "-frames:v", "1",
     "-f", "mjpeg", "pipe:1"],
    stdout=subprocess.PIPE, check=True,
).stdout


def module(name: str, **values) -> types.ModuleType:
    result = types.ModuleType(name)
    result.__dict__.update(values)
    sys.modules[name] = result
    return result


def embedder(utils: Path):
    """Returns a function that tags a file and lists what is missing afterwards."""
    # The real Song class, without song.py's imports (Spotify client, rapidfuzz).
    tree = ast.parse((utils.parent / "types" / "song.py").read_text(encoding="utf-8"))
    song_class = next(node for node in tree.body if isinstance(node, ast.ClassDef) and node.name == "Song")
    for package in ("spotdl", "spotdl.types", "spotdl.utils"):
        module(package, __path__=[])
    song_module = module("spotdl.types.song", dataclass=dataclasses.dataclass, asdict=dataclasses.asdict,
                         **{name: getattr(typing, name) for name in ("Any", "Dict", "List", "Optional", "Tuple")})
    exec(compile(ast.Module([song_class], []), "song.py", "exec"), song_module.__dict__)

    class GlobalConfig:
        @staticmethod
        def get_parameter(_name):
            return None

    module("spotdl.utils.config", GlobalConfig=GlobalConfig)
    module("spotdl.utils.lrc", parse_lrc_timestamps=None, remove_lrc=None)  # only for timed lyrics
    module("requests", get=lambda *_args, **_kwargs: types.SimpleNamespace(content=COVER))
    spec = importlib.util.spec_from_file_location("spotdl.utils.metadata", utils / "metadata.py")
    metadata = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(metadata)

    song = song_module.Song(
        name="Tést title", artists=["First", "Second"], artist="First", genres=["pop"], disc_number=1, disc_count=2,
        album_name="Album", album_artist="First", duration=10, year=2026, date="2026-12-30", track_number=3,
        tracks_count=12, song_id="id", explicit=False, publisher="Label", url="https://example.com/track",
        isrc="XX0000000000", cover_url="https://example.com/cover.jpg", copyright_text="Someone",
        download_url="https://example.com/source", lyrics="la la", popularity=50,
    )

    def embed(path: Path) -> list:
        metadata.embed_metadata(path, song)
        if path.suffix == ".m4a":
            tags = MP4(path).tags
            title, artists, covers = tags["\xa9nam"][0], tags["\xa9ART"], [bytes(cover) for cover in tags["covr"]]
        elif path.suffix in (".flac", ".ogg", ".opus"):
            file = {".flac": FLAC, ".ogg": OggVorbis, ".opus": OggOpus}[path.suffix](path)
            title, artists = file.tags["title"][0], file.tags["artist"]
            pictures = file.pictures if path.suffix == ".flac" else [
                Picture(base64.b64decode(text)) for text in file.tags["metadata_block_picture"]]
            covers = [picture.data for picture in pictures]
        else:
            tags = WAVE(path).tags if path.suffix == ".wav" else ID3(path)
            title, artists = tags["TIT2"].text[0], tags["TPE1"].text
            covers = [picture.data for picture in tags.getall("APIC")]
        problems = []
        if title != song.name:
            problems.append(f"title {title!r}")
        if "/".join(artists) != "First/Second":
            problems.append(f"artists {artists!r}")
        if covers != [COVER]:
            problems.append("cover")
        return problems

    return embed
