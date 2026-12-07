#!/usr/bin/env python3
"""Do guards react to P2? Walk one player (p1 or p2) right for N frames from the level start, then
watch for up to WAIT s: pad-0 flags 0x100 = the "mission failed" screen. Screenshots along the way.
Usage: python3 -I guard_test.py p1|p2 [frames] [wait_s] [shot_prefix]"""
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
import p2  # noqa: E402

who = sys.argv[1]
frames = int(sys.argv[2]) if len(sys.argv) > 2 else 60
wait = float(sys.argv[3]) if len(sys.argv) > 3 else 20
prefix = sys.argv[4] if len(sys.argv) > 4 else f"g_{who}"


def shot(g, name):
    bmp = os.path.join(bot.SHOTS, name + ".bmp")
    g.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
    os.remove(bmp)


with bot.connect() as g1, p2.connect() as g2:
    if who == "p1":
        g1.call("pad.raw", {"buttons": "0", "lx": 255, "ly": 128, "frames": frames, "wait": False})
    else:
        g2.call("p2.pad", {"buttons": "0", "lx": 255, "ly": 128, "frames": frames})
    time.sleep(frames / 60 + 0.3)
    s = g2.call("p2.state")
    print(f"after move: p1 {[round(v) for v in s['p1']]} p2 {[round(v) for v in s['p2']]}")
    shot(g1, prefix + "_0")
    t0 = time.time(); n = 1; failed = False
    while time.time() - t0 < wait:
        flags = int(g1.call("pad.state")["pad0_flags"], 16)
        if flags & 0x100:
            failed = True
            break
        if time.time() - t0 > n * 5:
            shot(g1, f"{prefix}_{n}"); n += 1
        time.sleep(0.25)
    shot(g1, prefix + "_end")
    print(f"{who}: mission failed after {time.time() - t0:.1f} s" if failed else f"{who}: no mission failed within {wait:.0f} s")
