#!/usr/bin/env python3
"""Scenario test of the enemy AI (Task 9.9): the real player with the fps_game module, deterministic with --fixed-dt, headless, no GPU.

Every run builds a small level (a ground box, sometimes walls) with an enemy (Enemy + Health + CharacterController + NavAgent) and the player
(Health, Weapon, at the origin). Enemy numbers come from an enemy.json written per run. State is read from the saved scene and the stats.
Enemy states: 0 Patrol, 1 Investigate, 2 Chase, 3 Attack, 4 Cover, 5 Dead.

Usage: enemy_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0
PATROL, INVESTIGATE, CHASE, ATTACK, COVER, DEAD = range(6)
ENEMY = {"$type": "fps_game.EnemyData", "patrolSpeed": 3.0, "chaseSpeed": 4.0, "viewDistance": 25.0, "viewHalfAngle": 0.9, "eyeHeight": 1.6,
         "hearingRadius": 30.0, "loseSightTime": 4.0, "searchTime": 3.0, "attackRange": 15.0, "fireRate": 2.0, "damage": 10.0, "aimError": 0.0,
         "reactionTime": 0.3, "coverBelow": 0.4, "coverTime": 20.0, "turnRate": 6.0, "repathInterval": 0.4, "corpseSeconds": 100.0}
GUN = {"$type": "fps_game.WeaponData", "damage": 25.0, "fireRate": 6.0, "magazine": 12, "reserve": 36, "reloadTime": 1.5, "range": 100.0,
       "spread": 0.0, "recoilPitch": 0.0, "recoilYaw": 0.0, "recoilRecovery": 0.15}
FACE_PLAYER = [0, 1, 0, 0]       # a half turn: looks along +z, at a player standing at the origin
LEFT = [0, math.sqrt(0.5), 0, math.sqrt(0.5)]  # a quarter turn left: looks along -x


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, rotation=(0, 0, 0, 1), **components):
    comps = {"Name": {"value": name}, "Transform": {"position": list(position), "rotation": list(rotation), "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


def box(n, name, position, half, surface="stone"):
    return entity(n, name, position, Collider={"shape": "Box", "halfExtents": list(half), "surface": surface})


def player(health=100.0, position=(0, 0, 0), rotation=(0, 0, 0, 1)):
    return [entity(2, "player", position, rotation, CharacterController={"playerControlled": True},
                   **{"fps_game.Weapon": {}, "fps_game.Health": {"current": health, "max": health}}),
            entity(3, "eye", [position[0], position[1] + 1.6, position[2]], Camera={"fovY": 1.0, "viewModelFovY": 0.7}, PlayerCamera={})]


def enemy(position, rotation=(0, 0, 0, 1), health=100.0, route="", state=0, last_known=None, speed=3.0):
    fields = {"route": route, "state": state}
    if last_known:
        fields.update({"hasLastKnown": True, "lastKnown": list(last_known)})
    return entity(10, "enemy", position, rotation, CharacterController={}, NavAgent={"speed": speed},
                  **{"fps_game.Enemy": fields, "fps_game.Health": {"current": health, "max": 100.0}})


GROUND = box(1, "ground", [0, -0.5, 0], [40, 0.5, 40], "dirt")


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def pos(saved, name):
    return components(saved, name).get("Transform", {}).get("position", [0, 0, 0])


def dist(a, b):
    return math.dist(a, b)


def clicks(*spans):
    events = []
    for first, last in spans:
        events.append({"frame": first, "type": "mouse_down", "button": "Left"})
        events.append({"frame": last, "type": "mouse_up", "button": "Left"})
    return events


with tempfile.TemporaryDirectory(prefix="stok_enemy_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    counter = [0]

    def run(entities, frames, data=None, events=(), gun=None):
        counter[0] += 1
        tag = f"r{counter[0]}"
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
        (project / "scenes").mkdir(exist_ok=True)
        scene = {"format": "stok.scene", "version": 1, "entities": [GROUND] + entities}
        (project / "scenes" / "level.scene").write_text(json.dumps(scene))
        (project / "data" / "enemy.json").write_text(json.dumps({**ENEMY, **(data or {})}))
        (project / "data" / "weapon.json").write_text(json.dumps({**GUN, **(gun or {})}))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": list(events)}))
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats)],
                           capture_output=True, text=True, timeout=180)
        st = json.loads(stats.read_text()) if stats.exists() else {}
        return r, saved, st

    def foe(saved):
        return components(saved, "enemy").get("fps_game.Enemy", {})

    def health(saved, name):
        return components(saved, name).get("fps_game.Health", {}).get("current")

    def no_errors(st):
        c = st.get("counters", {})
        return c.get("log.errors") == 0 and c.get("log.critical") == 0

    # 1. patrol: A (-6,-20) -> B (6,-20) and back, 3 m/s, 0.5 s wait at each; the player is far behind and never seen
    far = player(position=(0, 0, 30))
    route = [enemy([-6, 0, -20], route="r1"),
             entity(20, "wp_a", [-6, 0, -20], **{"fps_game.Waypoint": {"route": "r1", "order": 0, "wait": 0.5}}),
             entity(21, "wp_b", [6, 0, -20], **{"fps_game.Waypoint": {"route": "r1", "order": 1, "wait": 0.5}})]
    r, saved, st = run(far + route, 150)
    check("the player runs the enemy scene", r.returncode == 0 and foe(saved), (r.stdout + r.stderr)[-600:])
    check("patrol: after 2.5 s the enemy walks from A to B (next stop is waypoint 1)", -5.0 < pos(saved, "enemy")[0] < 5.0 and foe(saved).get("waypoint") == 1
          and foe(saved).get("state") == PATROL, [pos(saved, "enemy"), foe(saved)])
    r, saved, st = run(far + route, 330)
    check("patrol: after 5.5 s it has been to B and is on its way back (next stop is waypoint 0)", pos(saved, "enemy")[0] > 0.5 and foe(saved).get("waypoint") == 0
          and foe(saved).get("state") == PATROL, [pos(saved, "enemy"), foe(saved)])
    r, saved, st = run(far + route, 600)
    check("patrol: after 10 s it has been to A again (next stop is waypoint 1)", foe(saved).get("waypoint") == 1 and foe(saved).get("state") == PATROL
          and abs(pos(saved, "enemy")[2] + 20.0) < 0.5, [pos(saved, "enemy"), foe(saved)])
    c = st.get("counters", {})
    check("the navmesh was built once and the enemy is an agent", c.get("nav.meshBuilds") == 1 and c.get("nav.agents") == 1 and c.get("nav.requests", 0) >= 3,
          {k: v for k, v in c.items() if k.startswith("nav")})
    check("no errors in the log", no_errors(st), c)
    r2, saved2, st2 = run(far + route, 600)
    check("deterministic: a second run ends in the same place", pos(saved2, "enemy") == pos(saved, "enemy") and foe(saved2) == foe(saved),
          [pos(saved2, "enemy"), pos(saved, "enemy")])

    # 2. perception: the enemy at (0,0,-10) looks along -z. The player in front and in the open is seen, behind a wall or behind its back is not
    stander = enemy([0, 0, -10])
    ahead = player(position=(0, 0, -20))
    r, saved, st = run(ahead + [stander], 30)
    check("sight: a player in the cone with a clear line is seen and the enemy leaves Patrol", foe(saved).get("sees") is True and foe(saved).get("state") in (CHASE, ATTACK),
          foe(saved))
    wall = box(30, "wall", [0, 2, -15], [5, 2, 0.25])
    r, saved, st = run(ahead + [stander, wall], 30)
    check("sight: a wall in the line hides the player", foe(saved).get("sees") is False and foe(saved).get("state") == PATROL, foe(saved))
    r, saved, st = run(player(position=(0, 0, 0)) + [stander], 30)
    check("sight: a player behind the enemy's back is not seen", foe(saved).get("sees") is False and foe(saved).get("state") == PATROL, foe(saved))
    r, saved, st = run(ahead + [stander], 30, {"viewDistance": 5.0})
    check("sight: beyond the view distance nothing is seen", foe(saved).get("sees") is False and foe(saved).get("state") == PATROL, foe(saved))

    # 3. hearing: the player (looking along -x, away from everyone) fires one shot; the enemy 10 m behind hears it only inside the hearing radius
    shooter = player(rotation=LEFT)
    r, saved, st = run(shooter + [stander], 90, events=clicks((5, 8)))
    f = foe(saved)
    check("hearing: a shot within the radius turns Patrol into Investigate (or more)", f.get("heardShots") == 1 and f.get("state") != PATROL and f.get("hasLastKnown") is True, f)
    r, saved, st = run(shooter + [stander], 90, {"hearingRadius": 5.0}, events=clicks((5, 8)))
    check("hearing: out of the radius the shot goes unnoticed", foe(saved).get("state") == PATROL and foe(saved).get("hasLastKnown") is not True, foe(saved))

    # 4. chase around an obstacle: the enemy knows where the player was, a 16 m wall is between them
    block = box(31, "block", [0, 2, -14], [8, 2, 0.5])
    chaser = enemy([0, 0, -6], state=CHASE, last_known=[0, 0, -24], speed=4.0)
    big = player(health=1000.0, position=(0, 0, -24))
    close = {"attackRange": 4.0}
    r, saved, st = run(big + [chaser, block], 180, close)
    check("chase: it turns away from the straight line to get around the wall", abs(pos(saved, "enemy")[0]) > 3.0 and pos(saved, "enemy")[2] > -14.6, pos(saved, "enemy"))
    r, saved, st = run(big + [chaser, block], 900, close)
    check("chase: later it is behind the wall, close to the player", pos(saved, "enemy")[2] < -17.0 and dist(pos(saved, "enemy"), [0, 0, -24]) < 5.0 and foe(saved).get("state") in (CHASE, ATTACK),
          [pos(saved, "enemy"), foe(saved)])
    check("chase: no errors in the log", no_errors(st), st.get("counters"))

    # 5. shooting back: 10 per hit; a perfect aim hits every time, a bad aim misses
    facing = enemy([0, 0, -10], FACE_PLAYER)
    r, saved, st = run(player(position=(0, 0, 0)) + [facing], 180)
    f = foe(saved)
    check("attack: the enemy stops and shoots (about every half second)", f.get("state") == ATTACK and f.get("shots", 0) >= 4, f)
    check("attack: aim error 0 hits every shot and the player loses 10 per hit", f.get("hits") == f.get("shots") and health(saved, "player") == 100.0 - 10.0 * f.get("hits", 0),
          [f, health(saved, "player")])
    log = [e.split("@")[0] for e in st.get("run", {}).get("game.sound_log", "").split(",") if e]
    check("attack: every shot makes a sound", log.count("enemy.fire") == f.get("shots"), log)
    r, saved, st = run(player(position=(0, 0, 0)) + [facing], 180, {"aimError": 0.5})
    f = foe(saved)
    check("attack: a wide aim error misses most shots", f.get("shots", 0) >= 4 and f.get("hits", 99) < f.get("shots", 0), f)
    r, saved, st = run(player(health=20.0, position=(0, 0, 0)) + [facing], 300)
    # the death screen opens and pauses the fixed ticks (Task 9.10), so the world is frozen right after the killing shot: no shot after it
    check("attack: the player dies at 0 health and the enemy stops shooting", health(saved, "player") == 0.0 and foe(saved).get("shots") == 2 and foe(saved).get("hits") == 2,
          [health(saved, "player"), foe(saved)])

    # 6. cover: hurt below 40 %, the enemy runs to the cover point the player cannot see (not the nearer one in the open) and stays
    shield = box(32, "shield", [6, 2, -10], [0.5, 2, 3])
    covers = [entity(40, "cover_open", [-6, 0, -10], **{"fps_game.CoverPoint": {}}), entity(41, "cover_hidden", [8, 0, -12], **{"fps_game.CoverPoint": {}})]
    r, saved, st = run(player(health=1000.0) + [enemy([0, 0, -10], FACE_PLAYER, health=30.0), shield] + covers, 360)
    f = foe(saved)
    check("cover: it sits at the hidden cover point, not the open one", f.get("state") == COVER and f.get("searching") is True and dist(pos(saved, "enemy"), [8, 0, -12]) < 1.2,
          [pos(saved, "enemy"), f])
    r, saved, st = run(player(health=1000.0) + [enemy([0, 0, -10], FACE_PLAYER, health=30.0), shield] + covers, 900, {"coverTime": 1.0})
    check("cover: after the cover time it fights again", foe(saved).get("state") in (CHASE, ATTACK) and foe(saved).get("coverUsed") is True, foe(saved))

    # 7. death: three hits of 25 from the player's gun take 70 health to 0; the enemy shoots back until then
    r, saved, st = run(player(health=1000.0) + [enemy([0, 0, -10], FACE_PLAYER, health=70.0)], 120, events=clicks((5, 40)))
    f = foe(saved)
    w = components(saved, "player").get("fps_game.Weapon", {})
    check("death: the enemy dies after enough hits", f.get("state") == DEAD and health(saved, "enemy") == 0.0 and w.get("hits", 0) >= 3 and w.get("kills") == 1, [f, w])
    check("death: a dead enemy leaves the navigation", "NavAgent" not in components(saved, "enemy") and st.get("counters", {}).get("nav.agents") == 0,
          [list(components(saved, "enemy")), st.get("counters", {}).get("nav.agents")])
    check("death: it shot at the player before it died", f.get("shots", 0) >= 1, f)
    r, saved, st = run(player(health=1000.0) + [enemy([0, 0, -10], FACE_PLAYER, health=70.0)], 400, {"corpseSeconds": 1.0}, events=clicks((5, 40)))
    check("death: the corpse is removed after corpseSeconds", not components(saved, "enemy"), list(components(saved, "enemy")))
    check("death: no errors in the log", no_errors(st), st.get("counters"))

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all enemy scenario checks passed")
