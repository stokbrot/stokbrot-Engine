"""End-to-end test of hot reload (Task 3.7): the real player runs with asset.hot_reload while this script changes a source PNG.

Usage: hot_reload.py <stok_player> <stok_cooker> <sandbox project folder>

The script never sleeps to wait for the player: it reads the player's log line by line and continues when the line it needs appears
(with a timeout, so a bug fails the test instead of hanging it).
  1. cook a project with one solid-colour PNG; a plain run (no hot reload) shows the texture over the whole target: the "before" picture
  2. a run with hot reload: wait for "hot reload watching", overwrite the PNG with another colour, wait for "reloaded texture",
     the player leaves by itself (asset.exit_after_reloads); its last frame shows the new colour
  3. a run with hot reload on a broken PNG: the cooker fails, the log says so, the old texture stays on screen
"""
import json
import queue
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

TIMEOUT = 90  # seconds to wait for a log line


def check(condition, message):
    print(("PASS: " if condition else "FAIL: ") + message)
    if not condition:
        check.failures += 1


check.failures = 0


def solid_png(color):
    width, height = 64, 64
    row = b"\x00" + bytes(color) * width
    raw = row * height

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def read_png_pixel(path, x, y):
    """The RGB of one pixel of an 8-bit RGB or RGBA, non-interlaced PNG (what the player writes)."""
    data = Path(path).read_bytes()
    position, idat = 8, b""
    width = height = channels = 0
    while position < len(data):
        length, kind = struct.unpack(">I4s", data[position:position + 8])
        body = data[position + 8:position + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color_type = struct.unpack(">IIBB", body[:10])
            channels = {2: 3, 6: 4}[color_type]
            assert depth == 8
        elif kind == b"IDAT":
            idat += body
        position += 12 + length
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for r in range(height):
        filter_type = raw[r * (stride + 1)]
        line = bytearray(raw[r * (stride + 1) + 1:(r + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - channels] if i >= channels else 0
            b = previous[i]
            c = previous[i - channels] if i >= channels else 0
            if filter_type == 1:
                line[i] = (line[i] + a) & 255
            elif filter_type == 2:
                line[i] = (line[i] + b) & 255
            elif filter_type == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif filter_type == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        previous = line
    return tuple(rows[y][x * channels:x * channels + 3])


def near(actual, expected, tolerance=14):
    return all(abs(a - e) <= tolerance for a, e in zip(actual, expected))


class Player:
    """The player as a subprocess whose log lines arrive on a queue."""

    def __init__(self, exe, args):
        self.process = subprocess.Popen([exe, *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
        self.lines = queue.Queue()
        self.log = []
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\n"))
        self.lines.put(None)

    def wait_for(self, text):
        deadline = time.monotonic() + TIMEOUT
        while time.monotonic() < deadline:
            try:
                line = self.lines.get(timeout=1)
            except queue.Empty:
                continue
            if line is None:
                return None
            self.log.append(line)
            if text in line:
                return line
        return None

    def finish(self):
        try:
            code = self.process.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            self.process.kill()
            code = None
        while True:
            try:
                line = self.lines.get(timeout=1)
            except queue.Empty:
                break
            if line is None:
                break
            self.log.append(line)
        return code


def main():
    if "--skip" in sys.argv:
        print("SKIPPED: " + sys.argv[sys.argv.index("--skip") + 1])
        return 77
    player, cooker, sandbox = sys.argv[1], sys.argv[2], Path(sys.argv[3])
    with tempfile.TemporaryDirectory(prefix="stok_hot_reload_") as tmp:
        tmp = Path(tmp)
        project = tmp / "project"
        shutil.copytree(sandbox, project, ignore=shutil.ignore_patterns(".cache"))
        picture = project / "assets" / "picture.png"
        picture.parent.mkdir(parents=True, exist_ok=True)
        picture.write_bytes(solid_png((200, 40, 40)))
        scan = subprocess.run([cooker, "scan", "--project", str(project), "--fix"], capture_output=True, text=True)
        guids = {Path(a["path"]).name: a["guid"] for a in json.loads(scan.stdout)["assets"]}
        guid = guids["picture.png"]
        cook = subprocess.run([cooker, "cook", "--project", str(project)], capture_output=True, text=True)
        check(cook.returncode == 0, "the project cooks")

        def args(name, *extra):
            return ["--headless", "--user-dir", str(tmp / f"user_{name}"), "--project", str(project), "--screenshot", str(tmp / f"{name}.png"),
                    "--stats", str(tmp / f"{name}.json"), "--set", "gpu.validation=true", "--set", "render.width=64", "--set", "render.height=48",
                    "--set", f"render.debug_texture={guid}", *extra]

        def stats_of(name):
            path = tmp / f"{name}.json"
            return json.loads(path.read_text())["counters"] if path.exists() else {}

        # 1. before: the plain run
        run = subprocess.run([player, *args("before", "--frames", "3")], capture_output=True, text=True, timeout=TIMEOUT)
        check(run.returncode == 0, f"the plain run exits 0 ({run.returncode}) {run.stderr[-300:]}")
        before = read_png_pixel(tmp / "before.png", 32, 24)
        check(near(before, (200, 40, 40)), f"before: the texture covers the target ({before})")

        hot = ["--set", "asset.hot_reload=true", "--set", "asset.watch_interval_ms=50", "--set", "asset.exit_after_reloads=1",
               "--set", f"asset.cooker_path={cooker}", "--frames", "1000000"]

        # 2. a valid change
        p = Player(player, args("after", *hot))
        check(p.wait_for("hot reload watching") is not None, "the watcher starts")
        picture.write_bytes(solid_png((40, 60, 220)))
        line = p.wait_for("reloaded texture")
        check(line is not None and guid in line, "the player logs 'reloaded texture <guid>' after the source changed")
        code = p.finish()
        check(code == 0, f"the player leaves by itself with exit code 0 ({code})")
        c = stats_of("after")
        check(c.get("asset.reloaded") == 1 and c.get("asset.reload_failed") == 0, f"one reload, no failed one ({c.get('asset.reloaded')}, {c.get('asset.reload_failed')})")
        check(c.get("asset.watcher.cooks") == 1 and c.get("asset.watcher.cook_failures") == 0, "the watcher cooked once")
        check(c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0,
              "zero validation errors and warnings, nothing leaked (the old texture was retired once)")
        after = read_png_pixel(tmp / "after.png", 32, 24)
        check(near(after, (40, 60, 220)), f"after: the new colour is on screen ({after})")
        check(not near(before, after, 60), "before and after differ")

        # 3. a broken source keeps the old asset
        picture_ok = picture.read_bytes()
        p = Player(player, args("broken", *hot))
        check(p.wait_for("hot reload watching") is not None, "the watcher starts again")
        picture.write_bytes(b"this is not a png")
        line = p.wait_for("hot reload: cooking")
        # the "changed, cooking" line comes first, then the error
        error_line = line if line and "failed" in line else p.wait_for("failed")
        check(error_line is not None and "picture.png" in error_line, "the log names the source that does not cook")
        code = p.finish()
        check(code == 0, f"the player exits 0 ({code})")
        c = stats_of("broken")
        check(c.get("asset.watcher.cook_failures") == 1 and c.get("asset.reloaded", 0) == 0, "one failed cook, no reload")
        check(c.get("gpu.validation.errors") == 0 and c.get("gpu.leaks") == 0, "no validation errors, nothing leaked")
        kept = read_png_pixel(tmp / "broken.png", 32, 24)
        check(near(kept, (40, 60, 220)), f"the old texture is still on screen ({kept})")
        check(any("[error]" in l and "picture.png" in l for l in p.log), "the failure is logged as an error")
        check(picture_ok != picture.read_bytes(), "(the test did change the file)")

    print(f"{check.failures} failure(s)")
    return 1 if check.failures else 0


if __name__ == "__main__":
    sys.exit(main())
