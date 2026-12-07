#!/usr/bin/env python3
"""Two copies linked by mgs2coop.asi: each copy's bot moves its own P1 (raw-pad injection), and
after each step we compare P1 on one copy with P2 (the remote player) on the other.
Pass: every step's x/z error below --tol on both sides. Copies: game/ and game2/.
Usage: python3 -I net_sync_test.py [--steps 12] [--frames 20] [--tol 150]"""
import argparse
import math
import os
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402


def conn(game, name):
    return Bridge.connect(endpoint_from_file(os.path.join(ROOT, game, "plugins", name), wait_s=30), timeout_s=30)


def err(a, b):
    return math.hypot(a[0] - b[0], a[2] - b[2]) if a and b else float("inf")


# Stick patterns (lx, ly): both stay inside the start room of VR Sneaking Level 01, out of the
# guard's view (walking right/up from the start gets a player caught). Copy B takes half-length
# steps, so the two paths differ.
A_MOVES = [(0, 128), (128, 255), (255, 128), (128, 0)]
B_MOVES = A_MOVES


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--steps", type=int, default=12)
    ap.add_argument("--frames", type=int, default=20)
    ap.add_argument("--tol", type=float, default=150)
    a = ap.parse_args()
    with conn("game", "mgs2coop_re_endpoint.json") as ra, conn("game2", "mgs2coop_re_endpoint.json") as rb, \
         conn("game", "mgs2coop_endpoint.json") as ma, conn("game2", "mgs2coop_endpoint.json") as mb:
        worst = 0.0
        snaps0 = (ma.call("net.state")["snaps"], mb.call("net.state")["snaps"])
        for i in range(a.steps):
            la, lb = A_MOVES[i % 4], B_MOVES[i % 4]
            ra.call("pad.raw", {"buttons": "0", "lx": la[0], "ly": la[1], "frames": a.frames, "wait": False})
            rb.call("pad.raw", {"buttons": "0", "lx": lb[0], "ly": lb[1], "frames": a.frames // 2, "wait": False})
            time.sleep(a.frames / 60 + 0.5)
            sa, sb = ma.call("net.state"), mb.call("net.state")
            e1, e2 = err(sa["p1"], sb["p2"]), err(sb["p1"], sa["p2"])
            worst = max(worst, e1, e2)
            print(f"step {i:2}: A.p1 {[round(v) for v in sa['p1']]} B.p2 {[round(v) for v in sb['p2']]} err {e1:6.1f} | "
                  f"B.p1 {[round(v) for v in sb['p1']]} A.p2 {[round(v) for v in sa['p2']]} err {e2:6.1f}")
        sa, sb = ma.call("net.state"), mb.call("net.state")
        snaps = (sa["snaps"] - snaps0[0], sb["snaps"] - snaps0[1])
        ok = worst < a.tol
        print(f"{'PASS' if ok else 'FAIL'}: worst x/z error {worst:.1f} (tolerance {a.tol}); position snaps during test A {snaps[0]:.0f}, B {snaps[1]:.0f}; "
              f"packets A tx {sa['tx']:.0f} rx {sa['rx']:.0f}, B tx {sb['tx']:.0f} rx {sb['rx']:.0f}")
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
