#!/usr/bin/env python3
"""Scenario test of audio in the player (Task 9.3): the sound table project://sounds/sounds.json becomes mixer sounds and events, the player's
footsteps and the game module's sounds reach the mixer, `--audio-dump` writes the offline stream of any run (not only the demo), and the bus cvars
silence it. Deterministic (--fixed-dt, headless, no device): the dump is read back and measured.

Every run is its own player process in its own copy of the fps_game project with generated sounds (a 0.2 s 440 Hz tone).

Usage: audio_runtime_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import math
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0
RATE = 48000


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


GROUND = entity(1, "ground", [0, -0.5, 0], Collider={"shape": "Box", "halfExtents": [30, 0.5, 60]})
WALK_SCENE = {"format": "stok.scene", "version": 1, "entities": [
    GROUND,
    entity(2, "player", [0, 0, 0], CharacterController={"playerControlled": True}),
    entity(3, "eye", [0, 1.6, 0], Camera={"fovY": 1.0}, PlayerCamera={}),
]}
# a ball falls through a trigger volume: enterEvent "alarm.start" makes the module play alarm_siren / door_motor / alarm_siren
ALARM_SCENE = {"format": "stok.scene", "version": 1, "entities": [
    GROUND,
    entity(2, "ball", [-5, 3, 0], Collider={"shape": "Sphere", "radius": 0.5}, RigidBody={"kind": "Dynamic"}),
    entity(3, "zone", [-5, 0.5, 0], Collider={"shape": "Box", "halfExtents": [1, 1, 1], "trigger": True, "enterEvent": "alarm.start"}),
    entity(4, "eye", [0, 1.6, 5], Camera={"fovY": 1.0}),
]}

TABLE = {
    "sounds": {"tone": "project://sounds/tone.wav"},
    "events": [
        {"name": "alarm_siren", "sounds": ["tone"], "bus": "sfx"},
        {"name": "door_motor", "sounds": ["tone"], "bus": "ui"},
        {"name": "footstep.default", "sounds": ["tone"], "bus": "sfx", "spatial": True, "minDistance": 2, "maxDistance": 30},
    ],
    "footsteps": {"stride": 2.2, "runStride": 3.0},
}


def write_tone(path, seconds=0.2, frequency=440.0):
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(16000 * math.sin(2 * math.pi * frequency * i / RATE))) for i in range(int(seconds * RATE))))


def read_dump(path):
    """Float WAV (stereo) -> (left, right) lists."""
    data = path.read_bytes()
    pos = 12
    while pos + 8 <= len(data):
        tag, size = data[pos:pos + 4], struct.unpack("<I", data[pos + 4:pos + 8])[0]
        if tag == b"data":
            n = size // 4
            samples = struct.unpack(f"<{n}f", data[pos + 8:pos + 8 + n * 4])
            return list(samples[0::2]), list(samples[1::2])
        pos += 8 + size + (size & 1)
    return [], []


def bursts(left, right, window=0.01):
    """Start times (s) of the sounds: runs of 10 ms windows with RMS above a small threshold, separated by at least 50 ms of silence."""
    step = int(RATE * window)
    starts, last_loud = [], None
    for w in range(len(left) // step):
        a = w * step
        rms = math.sqrt(sum(left[i] ** 2 + right[i] ** 2 for i in range(a, a + step)) / (2 * step))
        if rms > 0.002:
            if last_loud is None or (w - last_loud) * window > 0.05:
                starts.append(w * window)
            last_loud = w
    return starts


def peak(left, right):
    return max([abs(s) for s in left] + [abs(s) for s in right] + [0.0])


with tempfile.TemporaryDirectory(prefix="stok_audio_scn_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)

    def run(tag, world, frames, events=(), table=TABLE, *extra):
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache", "sounds"))
        (project / "scenes").mkdir(exist_ok=True)
        (project / "scenes" / "level.scene").write_text(json.dumps(world))
        if table is not None:
            write_tone(project / "sounds" / "tone.wav")
            (project / "sounds" / "sounds.json").write_text(table if isinstance(table, str) else json.dumps(table))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": list(events)}))
        saved, stats, dump = tmp / f"{tag}.scene", tmp / f"{tag}.json", tmp / f"{tag}.wav"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats), "--audio-dump", str(dump), *extra],
                           capture_output=True, text=True, timeout=120)
        st = json.loads(stats.read_text()) if stats.exists() else {}
        return r, st, (read_dump(dump) if dump.exists() else ([], []))

    key = lambda k, a, b: [{"frame": a, "type": "key_down", "key": k}, {"frame": b, "type": "key_up", "key": k}]

    # 1. footsteps: walking W at 4 m/s with a stride of 2.2 m steps every 0.55 s
    r, st, (left, right) = run("walk", WALK_SCENE, 121, key("W", 0, 120))
    c = st.get("counters", {})
    out = r.stdout + r.stderr
    check("the player runs a project with a sound table and writes a dump", r.returncode == 0 and len(left) > 0, out[-600:])
    check("the dump has one frame per rendered frame (121 frames at 60 Hz = 2.017 s of 48 kHz audio)", abs(len(left) - 121 * RATE / 60) <= 2, len(left))
    starts = bursts(left, right)
    check("three footsteps in two seconds, about every 0.55 s, silence before the first", len(starts) == 3 and 0.45 < starts[0] < 0.7 and
          all(abs((starts[i + 1] - starts[i]) - 0.55) < 0.06 for i in range(2)), starts)
    check("stats: three footsteps, three voices started, the listener moved every frame",
          c.get("player.footsteps") == 3 and c.get("audio.runtime.footsteps") == 3 and c.get("audio.voicesStarted") == 3 and
          c.get("audio.runtime.listenerUpdates", 0) >= 121 and c.get("audio.runtime.soundsLoaded") == 1 and c.get("audio.runtime.events") == 3,
          {k: v for k, v in c.items() if k.startswith(("audio", "player.foot"))})
    check("a footstep is quieter than a 2D sound (3D gain at 1.6 m, within the min distance 2 = 1) and not clipped",
          0.1 < peak(left, right) < 0.55 and c.get("audio.clippedSamples", 0) == 0, peak(left, right))
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)

    # 2. the game module's sounds: the alarm plays when the ball reaches the trigger
    r, st, (left, right) = run("alarm", ALARM_SCENE, 240)
    run_values, c = st.get("run", {}), st.get("counters", {})
    log = run_values.get("game.sound_log", "")
    times = [float(s.split("@")[1]) for s in log.split(",")] if log else []
    starts = bursts(left, right)
    check("the module's three alarm sounds (two on sfx, one on ui) are heard at their times",
          r.returncode == 0 and len(times) == 3 and len(starts) >= 2 and abs(starts[0] - times[0]) < 0.05 and
          peak(left, right) > 0.05, [log, starts])
    check("stats: three sounds requested, three voices started, none unknown",
          c.get("game.sounds") == 3 and c.get("audio.runtime.played") == 3 and c.get("audio.voicesStarted") == 3 and c.get("audio.runtime.unknown") == 0,
          {k: v for k, v in c.items() if k.startswith(("audio", "game.sounds"))})

    # 3. buses: sfx = 0 silences the two sfx sounds and leaves the ui one, master = 0 everything
    r, st, (left, right) = run("sfx0", ALARM_SCENE, 240, (), TABLE, "--set", "audio.volume.sfx=0")
    starts = bursts(left, right)
    check("audio.volume.sfx = 0: only the ui-bus sound (door_motor, the second one) is left",
          r.returncode == 0 and len(starts) == 1 and 0.05 < peak(left, right) and st["counters"].get("audio.voicesStarted") == 3 and
          abs(starts[0] - times[1]) < 0.05, [starts, times])
    r, st, (left, right) = run("master0", ALARM_SCENE, 240, (), TABLE, "--set", "audio.volume.master=0")
    check("audio.volume.master = 0: the stream is exactly silent although the voices ran",
          r.returncode == 0 and peak(left, right) == 0.0 and len(left) > 0 and st["counters"].get("audio.voicesStarted") == 3, peak(left, right))
    r, st, _ = run("badvol", ALARM_SCENE, 5, (), TABLE, "--set", "audio.volume.sfx=3")
    check("a volume outside 0..1 is refused as a usage error", r.returncode == 2, r.returncode)

    # 4. broken or missing tables
    r, st, (left, right) = run("notable", ALARM_SCENE, 240, (), None)
    c = st.get("counters", {})
    check("a project without a sound table is silent and not an error (the module's sounds count as unknown)",
          r.returncode == 0 and peak(left, right) == 0.0 and c.get("audio.runtime.unknown") == 3 and c.get("log.errors") == 0, c)
    broken = dict(TABLE, sounds={"tone": "project://sounds/tone.wav", "bad": "project://sounds/bad.wav"})
    # the run helper writes tone.wav only: bad.wav does not exist
    r, st, (left, right) = run("badsound", ALARM_SCENE, 240, (), broken)
    c = st.get("counters", {})
    check("a sound file that does not load is a warning: counted, the other sounds still play",
          r.returncode == 0 and c.get("audio.runtime.soundFailures") == 1 and c.get("audio.runtime.soundsLoaded") == 1 and c.get("log.errors") == 0 and
          peak(left, right) > 0.05, c)
    r, st, _ = run("badjson", ALARM_SCENE, 5, (), "{ this is not json")
    check("a sound table that is not JSON stops the player with the input-file exit code (3)", r.returncode == 3, [r.returncode, (r.stdout + r.stderr)[-300:]])

    # 5. determinism: the same run gives the same stream
    _, _, a = run("det1", WALK_SCENE, 90, key("W", 0, 89))
    _, _, b = run("det2", WALK_SCENE, 90, key("W", 0, 89))
    check("a second run gives a bit-identical stream", len(a[0]) > 0 and a == b, [len(a[0]), len(b[0])])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all audio runtime scenario checks passed")
