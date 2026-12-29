#!/usr/bin/env python3
"""Run the spotDL Python worker and Android permission branch with local test doubles."""

import importlib.util
import json
import logging
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
from threading import Event
from types import ModuleType, SimpleNamespace
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[1] / "app/src/main"


def load_runner():
    spec = importlib.util.spec_from_file_location("spotdl_fixture", SOURCE / "python/spotdl_runner.py")
    runner = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runner)
    return runner


def stub_module(name, **attributes):
    module = ModuleType(name)
    module.__dict__.update(attributes)
    return module


def forbid_network(*_args, **_kwargs):
    raise AssertionError("the offline smoke attempted a network connection")


def check_worker(runner, root):
    home = root / "home"
    output = root / "output"
    output.mkdir()
    previous = output / "previous.mp3"
    previous.write_bytes(b"older unrelated data")
    calls = []
    stop = Event()

    class FixtureDownloader:
        def __init__(self, _settings):
            self.progress_handler = SimpleNamespace(close=lambda: None)

        def download_multiple_songs(self, songs):
            calls.append(list(songs))
            results = []
            for song in songs:
                artifact = output / f"{song}.mp3"
                artifact.write_bytes(f"synthetic audio {song}".encode())
                results.append((song, artifact))
                if song == "first":
                    stop.set()
            return results

    modules = {
        "spotdl.download.downloader": stub_module("spotdl.download.downloader", Downloader=FixtureDownloader),
        "spotdl.utils.config": stub_module("spotdl.utils.config", DOWNLOADER_OPTIONS={}, SPOTIFY_OPTIONS={}),
        "spotdl.utils.search": stub_module("spotdl.utils.search", parse_query=lambda **options: options["query"]),
        "spotdl.utils.spotify": stub_module("spotdl.utils.spotify", SpotifyClient=SimpleNamespace(init=lambda **_: None)),
    }

    def run(items):
        return json.loads(runner.download(json.dumps(items), str(home), str(output), "mp3"))

    def advance(items, checkpoint):
        # This coordinator belongs to the fixture. Android owns the production job lifecycle.
        finished = json.loads(checkpoint.read_text()) if checkpoint.exists() else []
        for item in items[len(finished):]:
            if stop.is_set():
                break
            result = run([item])
            expected = output / f"{item}.mp3"
            assert result["ok"] and result["files"] == [str(expected)]
            assert expected.read_bytes() == f"synthetic audio {item}".encode()
            finished.append(item)
            pending = checkpoint.with_suffix(".pending")
            pending.write_text(json.dumps(finished) + "\n")
            pending.replace(checkpoint)
        return finished

    with patch.dict(sys.modules, modules), patch.object(runner, "_prepare_env", return_value=home), \
         patch.object(runner, "_default_ffmpeg", return_value="/fixture/no-real-ffmpeg"), \
         patch.object(socket.socket, "connect", side_effect=forbid_network), \
         patch.object(socket.socket, "connect_ex", side_effect=forbid_network), \
         patch.object(socket, "create_connection", side_effect=forbid_network):
        empty = run([])
        assert not empty["ok"] and empty["files"] == [] and calls == []
        print("worker start rejected empty input before invoking the provider")
        single = run(["single"])
        assert single["ok"] and single["files"] == [str(output / "single.mp3")]
        assert (output / "single.mp3").read_bytes() == b"synthetic audio single"
        assert calls == [["single"]]
        print("single synthetic item returned its exact file and excluded prior output")

        checkpoint = root / "job.json"
        stop.set()
        assert advance(["first", "second"], checkpoint) == [] and not checkpoint.exists()
        assert calls == [["single"]]
        print("fixture Stop before start invoked no worker")

        stop.clear()
        assert advance(["first", "second"], checkpoint) == ["first"]
        assert calls == [["single"], ["first"]] and not (output / "second.mp3").exists()
        print("fixture Stop during the first download saved its result before pausing")
        stop.clear()
        assert advance(["first", "second"], checkpoint) == ["first", "second"]
        assert advance(["first", "second"], checkpoint) == ["first", "second"]
        assert calls == [["single"], ["first"], ["second"]]
        assert previous.read_bytes() == b"older unrelated data"
        print("fixture resume reloaded the saved checkpoint and invoked only the unfinished item")

        stop.clear()
        batch = run(["first", "third"])
        assert batch["ok"] and stop.is_set() and calls[-1] == ["first", "third"]
        assert batch["files"] == [str(output / "first.mp3"), str(output / "third.mp3")]
        print("current batch call has no injected Stop check between provider items")
    logging.shutdown()


def check_permissions(root):
    activity = (SOURCE / "java/com/local/spotdlnative/MainActivity.java").read_text()
    method_start = activity.index("    private void requestRuntimePermissions() {")
    method_end = activity.index("\n    }", method_start) + len("\n    }")
    probe = root / "PermissionProbe.java"
    probe.write_text("""
import java.util.ArrayList;
import java.util.List;

class PermissionProbe {
    static class Build {
        static class VERSION { static int SDK_INT; }
        static class VERSION_CODES { static final int P = 28, TIRAMISU = 33; }
    }
    static class Manifest {
        static class permission {
            static final String POST_NOTIFICATIONS = "notifications";
            static final String WRITE_EXTERNAL_STORAGE = "storage";
        }
    }
    static class PackageManager { static final int PERMISSION_GRANTED = 0; }
    List<String> requests = new ArrayList<>();
    boolean granted;
    int checkSelfPermission(String permission) {
        return granted ? PackageManager.PERMISSION_GRANTED : -1;
    }
    void requestPermissions(String[] permissions, int requestCode) {
        requests.add(permissions[0] + ":" + requestCode);
    }
""" + activity[method_start:method_end] + """
    static void check(int api, boolean granted, List<String> expected) {
        Build.VERSION.SDK_INT = api;
        PermissionProbe probe = new PermissionProbe();
        probe.granted = granted;
        probe.requestRuntimePermissions();
        if (!probe.requests.equals(expected)) {
            throw new AssertionError(api + " " + granted + " " + probe.requests);
        }
    }
    public static void main(String[] args) {
        check(24, false, List.of("storage:1002"));
        check(28, false, List.of("storage:1002"));
        check(28, true, List.of());
        check(29, false, List.of());
        check(32, false, List.of());
        check(33, false, List.of("notifications:1001"));
        check(36, false, List.of("notifications:1001"));
        check(36, true, List.of());
        System.out.println("activity permission method matched all eight API/grant cases");
    }
}
""")
    subprocess.run(["java", str(probe)], cwd=root, check=True, timeout=20)


def main():
    with tempfile.TemporaryDirectory(prefix="spotdl-lifecycle-") as directory:
        root = Path(directory).resolve()
        check_worker(load_runner(), root)
        check_permissions(root)


if __name__ == "__main__":
    main()
