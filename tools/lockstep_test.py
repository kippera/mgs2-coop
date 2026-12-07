#!/usr/bin/env python3
"""Lockstep test: copy 1 (host) and copy 2 (guest) are linked by mgs2coop.asi in lockstep mode.
Each copy's bot moves its own player (host: P1, guest: P2) at its own pace; afterwards both
copies must show the same P1 and P2 positions and the per-tick fingerprint check must not have
found a desync. Usage: python3 -I lockstep_test.py [--rounds 12]"""
import argparse
import os
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402


def conn(game, name):
    return Bridge.connect(endpoint_from_file(os.path.join(ROOT, game, "plugins", name), wait_s=30), timeout_s=30)


MOVES = [(0, 128), (128, 255), (255, 128), (128, 0)]   # safe loop near the VR start


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=12)
    a = ap.parse_args()
    with conn("game", "mgs2coop_re_endpoint.json") as ra, conn("game2", "mgs2coop_re_endpoint.json") as rb, \
         conn("game", "mgs2coop_endpoint.json") as ma, conn("game2", "mgs2coop_endpoint.json") as mb:
        for i in range(a.rounds):
            h, g = MOVES[i % 4], MOVES[(i + 1) % 4]
            ra.call("pad.raw", {"buttons": "0", "lx": h[0], "ly": h[1], "frames": 18, "wait": False})
            time.sleep(0.13 * (i % 3))       # the guest moves at a different moment
            rb.call("pad.raw", {"buttons": "0", "lx": g[0], "ly": g[1], "frames": 12, "wait": False})
            time.sleep(0.6)
        time.sleep(1.0)
        sa, sb = ma.call("ls.state"), mb.call("ls.state")
        # positions are read at slightly different ticks; let both settle (players idle) and reread
        time.sleep(0.5)
        sa, sb = ma.call("ls.state"), mb.call("ls.state")
        r = lambda v: [round(x, 1) for x in v]
        print(f"host  copy: tick {sa['tick']:.0f}  P1 {r(sa['p1'])}  P2 {r(sa['p2'])}  stalls {sa['stalls']:.0f}  fp checked {sa['fpChecked']:.0f}  desync {sa['desyncTick']:.0f}")
        print(f"guest copy: tick {sb['tick']:.0f}  P1 {r(sb['p1'])}  P2 {r(sb['p2'])}  stalls {sb['stalls']:.0f}  fp checked {sb['fpChecked']:.0f}  desync {sb['desyncTick']:.0f}")
        same = r(sa["p1"])[::2] == r(sb["p1"])[::2] and r(sa["p2"])[::2] == r(sb["p2"])[::2]
        ok = same and sa["desyncTick"] < 0 and sb["desyncTick"] < 0
        print("PASS" if ok else "FAIL", "(x/z of P1 and P2 equal in both copies:", same, ")")
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
