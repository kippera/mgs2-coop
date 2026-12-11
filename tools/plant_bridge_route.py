#!/usr/bin/env python3
"""From the end of the Strut A stairs cutscene (w12b, P1 just given control back) to the door toward
the Strut A-F bridge, by the owner's directions (2026-12-11): hold right about 2 s, up about 4-5 s;
the door is then at 45 degrees up-right of the player. Stick directions are camera-relative.
P1 is driven by the host's bot; when the exit gate holds P1 at the door (exitPending on both copies),
P2 is placed on P1's spot on the same tick on both copies (placement works inside an area) and the
exit runs for both. Prints positions and areas; no test warp.
Usage: python3 -I plant_bridge_route.py [--up 4.5] [--diag 3]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--right", type=float, default=2.0)
    ap.add_argument("--up", type=float, default=4.5)
    ap.add_argument("--diag", type=float, default=3.0, help="max seconds up-right toward the door")
    a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    st = lambda c: c.mod.call("ls.state")
    s = st(H); area0 = s.get("area")
    print("start", area0, [round(v) for v in s["p1"]], flush=True)
    def hold(lx, ly, secs):
        H.re.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": int(secs * 60), "wait": True})
        s = st(H); print(f"  stick ({lx},{ly}) {secs}s -> {s.get('area')} {[round(v) for v in s['p1']]} exitPending {s.get('exitPending')}", flush=True)
        return s
    hold(255, 128, a.right)
    hold(128, 0, a.up)
    s = None
    for i in range(int(a.diag / 0.5)):
        s = hold(218, 38, 0.5)
        if s.get("exitPending") or s.get("area") != area0: break
    s = st(H)
    if s.get("area") != area0:
        print("area changed to", s.get("area"), "(P1 alone? the gate should have held it)"); return 1
    if not s.get("exitPending"):
        print("FAILED: not at the door (no exit pending)"); return 1
    p = s["p1"]
    T = max(st(H)["tick"], st(G)["tick"]) + 30
    for c in (H, G): c.mod.call("ls.place", {"who": 2, "x": p[0], "y": p[1], "z": p[2], "tick": T})
    for i in range(40):
        time.sleep(1)
        x, y = st(H), st(G)
        if x.get("area") != area0 and y.get("area") == x.get("area") and x["active"] and y["active"]: break
    print("now", [(z.get("area"), z["mismatches"]) for z in (x, y)])
    print("PASS" if x.get("area") != area0 and y.get("area") == x.get("area") else "FAIL")
    return 0


if __name__ == "__main__":
    sys.exit(main())
