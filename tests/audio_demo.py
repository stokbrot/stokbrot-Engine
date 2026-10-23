#!/usr/bin/env python3
"""The player's audio demo (Task 7.9): an offline render is deterministic and pans as the orbit says, and the device path runs.

Usage: audio_demo.py <stok_player.exe>

`--audio-demo 6 --headless --audio-dump out.wav` renders 6 s offline (a hum orbits the listener, one orbit per 6 s: front, right, behind, left;
footsteps every 0.5 s). The device path runs against SDL's dummy audio driver, so no sound is made and no real device is opened.
"""
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER = sys.argv[1]
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def run(tmp, name, *args, env=None):
    stats = tmp / f"{name}.json"
    r = subprocess.run([PLAYER, "--user-dir", str(tmp / "user"), "--stats", str(stats), *args], capture_output=True, text=True, timeout=120,
                       env={**os.environ, **(env or {})})
    c = json.loads(stats.read_text())["counters"] if stats.exists() else {}
    return r, c


def rms(values):
    return math.sqrt(sum(v * v for v in values) / len(values))


with tempfile.TemporaryDirectory() as tmpdir:
    tmp = Path(tmpdir)
    r1, c1 = run(tmp, "a", "--headless", "--audio-demo", "6", "--audio-dump", str(tmp / "a.wav"))
    r2, _ = run(tmp, "b", "--headless", "--audio-demo", "6", "--audio-dump", str(tmp / "b.wav"))
    check("offline demo exits 0 twice", r1.returncode == 0 and r2.returncode == 0, r1.stderr + r2.stderr)
    a, b = (tmp / "a.wav").read_bytes(), (tmp / "b.wav").read_bytes()
    check("two offline renders are byte identical", a == b and len(a) > 44)
    check("the WAV is 48 kHz stereo float, 6 s", a[:4] == b"RIFF" and struct.unpack("<HHI", a[20:28]) == (3, 2, 48000) and (len(a) - 44) == 6 * 48000 * 8,
          (len(a), struct.unpack("<HHI", a[20:28])))
    count = (len(a) - 44) // 4
    samples = struct.unpack(f"<{count}f", a[44:])
    left, right = samples[0::2], samples[1::2]
    second = lambda s, k: s[k * 48000:(k + 1) * 48000]
    check("the sound is audible and never clips", 0.05 < max(map(abs, samples)) <= 1.0, max(map(abs, samples)))
    # t = 1..2 s the hum is on the right (angle 60..120 deg), t = 4..5 s on the left (240..300 deg); footsteps are the same on both sides
    check("second 1: more energy on the right ear", rms(second(right, 1)) > 1.3 * rms(second(left, 1)), (rms(second(left, 1)), rms(second(right, 1))))
    check("second 4: more energy on the left ear", rms(second(left, 4)) > 1.3 * rms(second(right, 4)), (rms(second(left, 4)), rms(second(right, 4))))
    check("stats: 12 footsteps, the hum, no steals, no clipping, 6 s rendered",
          c1.get("audio.eventsPosted") == 12 and c1.get("audio.voicesStarted") == 13 and c1.get("audio.voicesStolen") == 0 and
          c1.get("audio.clippedSamples") == 0 and c1.get("audio.framesRendered") == 6 * 48000, {k: v for k, v in c1.items() if k.startswith("audio")})

    r, c = run(tmp, "dev", "--audio-demo", "1.2", env={"SDL_AUDIODRIVER": "dummy"})
    check("the device path runs against the dummy driver and the callback pulled about 1.2 s", r.returncode == 0 and 40000 < c.get("audio.framesRendered", 0) < 90000,
          (r.returncode, r.stderr[-300:], c.get("audio.framesRendered")))
    r, _ = run(tmp, "bad", "--audio-demo", "0")
    check("a bad --audio-demo is a usage error (exit 2)", r.returncode == 2, r.returncode)
    r, _ = run(tmp, "run", "--headless", "--frames", "30", "--audio-dump", str(tmp / "x.wav"))
    check("--audio-dump works for any run, not only the demo (Task 9.3): a 30 frame run writes a file", r.returncode == 0 and (tmp / "x.wav").exists(), r.returncode)

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("OK")
