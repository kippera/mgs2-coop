#!/usr/bin/env python3
"""Measure how lockstep copes with simulated network trouble. Both copies must be in game with
lockstep running (e.g. after lobby_test.py --load). For each condition, net.sim is set on both
copies (each copy's sends), the session runs for --secs seconds, and the change in tick, stalls,
stall time, mismatches and the dead flag is printed; then the simulator is cleared.
Usage: python3 -I netsim_test.py [--secs 10] [--only NAME ...]"""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy

CONDITIONS = [
    ("clean", {}),
    ("loss10", {"loss": 10}),
    ("loss20", {"loss": 20}),
    ("loss30", {"loss": 30}),
    ("lag30j30", {"delay": 30, "jitter": 30}),
    ("lag60j60", {"delay": 60, "jitter": 60}),
    ("outage3s", {"outage": 3000}),
    ("outage8s", {"outage": 8000}),
    ("outage15s", {"outage": 15000}),
]
CLEAR = {"loss": 0, "delay": 0, "jitter": 0, "outage": 0}


def snap(c):
    st = c.mod.call("ls.state")
    return {k: st.get(k) for k in ("tick", "stalls", "stallMs", "mismatches", "dead", "active", "epoch", "needReplies", "prevReplies")}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--secs", type=float, default=10)
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    for name, sim in CONDITIONS:
        if a.only and name not in a.only: continue
        b = [snap(c) for c in (H, G)]
        t0 = time.time()
        for c in (H, G): c.mod.call("net.sim", dict(CLEAR, **sim))
        time.sleep(a.secs + sim.get("outage", 0) / 1000)
        for c in (H, G): c.mod.call("net.sim", CLEAR)
        time.sleep(2)
        dt = time.time() - t0
        e = [snap(c) for c in (H, G)]
        for c, x, y in zip(("host", "guest"), b, e):
            ticks = (y["tick"] or 0) - (x["tick"] or 0) if y["epoch"] == x["epoch"] else None
            print(f"{name:10s} {c:5s} ticks {ticks} in {dt:.1f}s ({(ticks or 0) / dt:.0f}/s) stalls +{y['stalls'] - x['stalls']} "
                  f"stall ms +{y['stallMs'] - x['stallMs']} mismatches +{y['mismatches'] - x['mismatches']} dead {y['dead']} active {y['active']} "
                  f"needReplies +{(y.get('needReplies') or 0) - (x.get('needReplies') or 0)}", flush=True)
        if any(y["dead"] for y in e):
            print(f"{name}: lockstep went dead; stopping the run here", flush=True)
            break
    return 0


if __name__ == "__main__":
    sys.exit(main())
