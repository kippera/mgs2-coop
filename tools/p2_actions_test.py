#!/usr/bin/env python3
"""Smoke test for P2's actions in lockstep: the guest's bot presses each button (and a few combos)
for P2, with short walks in between; afterwards both copies must still run, be in step (no new
mismatching ticks) and agree on both players' positions. Screenshots of the guest per step.
Run with a lockstep pair already in gameplay (e.g. after play_coop.sh or lsrun).
Usage: python3 -I p2_actions_test.py"""
import os
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402

# (name, PS2 pad bits, frames held, stick lx, ly)
STEPS = [("walk up", 0, 40, 128, 0), ("Cross (crouch)", 0x40, 8, 128, 128), ("crawl", 0, 40, 128, 0),
         ("Cross (stand)", 0x40, 8, 128, 128), ("Circle (punch)", 0x20, 6, 128, 128),
         ("Circle x3 combo", 0x20, 4, 128, 128), ("Circle", 0x20, 4, 128, 128), ("Circle", 0x20, 4, 128, 128),
         ("Square (no weapon)", 0x80, 30, 128, 128), ("Triangle", 0x10, 8, 128, 128),
         ("R1 first person", 0x08, 60, 128, 128), ("L1 hold", 0x04, 30, 128, 128),
         ("L2 item menu", 0x01, 30, 128, 128), ("R2 weapon menu", 0x02, 30, 128, 128),
         ("walk right", 0, 40, 255, 128), ("Select", 0x100, 6, 128, 128),
         ("Start (pause)", 0x800, 6, 128, 128), ("Start (resume)", 0x800, 6, 128, 128),
         ("walk left", 0, 40, 0, 128), ("run + Cross (roll)", 0x40, 10, 128, 0)]


def ep(game, name):
    return endpoint_from_file(os.path.join(ROOT, game, "plugins", name))


def main():
    with Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as rb, \
         Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as ma, \
         Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as mb:
        before = (ma.call("ls.state")["mismatches"], mb.call("ls.state")["mismatches"])
        for i, (name, bits, frames, lx, ly) in enumerate(STEPS):
            rb.call("pad.raw", {"buttons": f"{bits:X}", "lx": lx, "ly": ly, "frames": frames, "wait": False})
            time.sleep(frames / 60 + 0.8)
            s = mb.call("ls.state")
            print(f"{i:2d} {name:20s} P2 {[round(v) for v in s['p2']]} tick {s['tick']}", flush=True)
            bmp = os.path.join(bot.SHOTS, f"p2act_{i:02d}.bmp")
            rb.call("game.screenshot", {"path": bot.winpath(bmp)})
            bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
            os.remove(bmp)
        time.sleep(1.5)
        a, b = ma.call("ls.state"), mb.call("ls.state")
        print(f"host  mismatches {a['mismatches'] - before[0]} new, tick {a['tick']}, p1 {[round(v) for v in a['p1']]} p2 {[round(v) for v in a['p2']]}")
        print(f"guest mismatches {b['mismatches'] - before[1]} new, tick {b['tick']}, p1 {[round(v) for v in b['p1']]} p2 {[round(v) for v in b['p2']]}")
        xz = lambda p: [round(p[0]), round(p[2])]   # y bobs while idle; the copies are read a few ticks apart
        same = xz(a["p1"]) == xz(b["p1"]) and xz(a["p2"]) == xz(b["p2"])
        ok = same and a["mismatches"] == before[0] and b["mismatches"] == before[1] and not a["dead"] and not b["dead"]
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
