#!/usr/bin/env python3
"""Drive player 1 down the stairs in area w12b (after plant_door_route.py) until the stairs
cutscene starts, then take screenshots of both copies through the cutscene's cuts.
Steering is closed-loop: two short stick probes measure how the stick maps to world x/z under the
current camera, then the bot steers toward the stairs' foot. Stops at the first cut (a new player
work) and screenshots both copies every few seconds.
Usage: python3 -I plant_stairs_route.py [tag]"""
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402

ROOT = bot.ROOT
FIXED = True                  # hold stick down (probing steered sideways on this camera)
TARGET = (-7730.0, -3600.0)   # foot of the stairs (x, z); the cutscene's trigger is near here


def push(g, lx, ly, frames):
    g.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": frames, "wait": False})
    time.sleep(frames / 60 + 0.25)


def pos(g):
    s = bot.game_state(g)
    return s, (s["pos"][0], s["pos"][2]) if s.get("pos") else None


def probe(g):
    _, a = pos(g)
    push(g, 255, 128, 12)
    _, b = pos(g)
    push(g, 128, 0, 12)
    _, c = pos(g)
    if not (a and b and c):
        return None
    return (b[0] - a[0], b[1] - a[1]), (c[0] - b[0], c[1] - b[1])


def shoot(tag, i):
    from bridge_client import Bridge, endpoint_from_file
    for game in ("game", "game2"):
        ep = endpoint_from_file(os.path.join(ROOT, game, "plugins", "mgs2coop_re_endpoint.json"))
        with Bridge.connect(ep, timeout_s=30) as r:
            bmp = os.path.join(bot.SHOTS, f"stairs_{tag}_{game}_{i:02d}.bmp")
            r.call("game.screenshot", {"path": bot.winpath(bmp)})
            bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
            os.remove(bmp)


def main():
    tag = sys.argv[1] if len(sys.argv) > 1 else "run"
    with bot.connect() as g:
        for _ in range(60):   # wait for the player (the area may still be loading)
            s, p = pos(g)
            if p and s.get("work") not in (None, "0"):
                break
            time.sleep(1)
        time.sleep(3)
        s, p = pos(g)
        work0 = s.get("work")
        print("start", s["area"], p, "work", work0, flush=True)
        for step in range(60):
            s, p = pos(g)
            if not p:   # momentarily no player (area still settling)
                time.sleep(0.5)
                continue
            if s.get("work") != work0 or s["area"] != "w12b":
                print("cut / change at step", step, s["area"], p, flush=True)
                break
            if FIXED:   # the owner's directions: stick down walks down the stairs from the door
                print(f"step {step} pos {round(p[0])},{round(p[1])} stick down", flush=True)
                push(g, 128, 255, 40)
                continue
            m = probe(g)
            s, p = pos(g)
            if s.get("work") != work0 or not p:
                print("cut during probe", flush=True)
                break
            if not m:
                continue
            (rx, rz), (ux, uz) = m
            dx, dz = TARGET[0] - p[0], TARGET[1] - p[1]
            det = rx * uz - rz * ux
            if abs(det) < 1e-3:
                push(g, 128, 0, 20)
                continue
            a = (dx * uz - dz * ux) / det   # amount of "right"
            b = (rx * dz - rz * dx) / det   # amount of "up"
            n = max(abs(a), abs(b), 1e-6)
            lx, ly = int(128 + 127 * a / n), int(128 - 127 * b / n)
            print(f"step {step} pos {round(p[0])},{round(p[1])} stick {lx},{ly}", flush=True)
            push(g, max(0, min(255, lx)), max(0, min(255, ly)), 40)
        for i in range(10):
            time.sleep(2.5)
            s, p = pos(g)
            print("cutscene", i, s["area"], p, "work", s.get("work"), flush=True)
            shoot(tag, i)
    return 0


if __name__ == "__main__":
    sys.exit(main())
