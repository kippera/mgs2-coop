#!/usr/bin/env python3
"""Hold (in-sync freeze) checks on two copies in game with lockstep running: random holds via
ls.holdtest on the host only, the guest only and both (mismatches must stay 0), then a 3 s outage
(the bridge must answer during the hold, held=True) and lag at the session's delay.
Usage: python3 -I holdtest_run.py [--secs 20]"""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy

def st(c):
    s = c.mod.call("ls.state")
    return {k: s.get(k) for k in ("tick", "mismatches", "desyncTick", "stalls", "stallMs", "holds", "holdFrames", "held", "holdReason", "holdMs", "dead", "epoch")}

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--secs", type=float, default=20); a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    for name, who in (("host", (H,)), ("guest", (G,)), ("both", (H, G))):
        b = [st(c) for c in (H, G)]
        for c in who: c.mod.call("ls.holdtest", {"pct": 5, "max": 30})
        time.sleep(a.secs)
        for c in (H, G): c.mod.call("ls.holdtest", {"pct": 0})
        time.sleep(2)
        e = [st(c) for c in (H, G)]
        for n, x, y in zip(("host", "guest"), b, e):
            print(f"holdtest on {name:5s} {n:5s} ticks +{y['tick'] - x['tick']} holds +{y['holds'] - x['holds']} holdFrames +{y['holdFrames'] - x['holdFrames']} "
                  f"mismatches +{y['mismatches'] - x['mismatches']} desyncTick {y['desyncTick']} dead {y['dead']}", flush=True)
    # outage: the bridge answers during the hold
    for c in (H, G): c.mod.call("net.sim", {"outage": 3000})
    time.sleep(1.5)
    t0 = time.time(); s = st(H); dt = time.time() - t0
    print(f"during outage: host answered in {dt*1000:.0f} ms: held {s['held']} reason {s['holdReason']} holdMs {s['holdMs']}", flush=True)
    time.sleep(4)
    print("after outage:", {k: st(H)[k] for k in ("held", "mismatches", "dead")}, flush=True)
    return 0

if __name__ == "__main__":
    sys.exit(main())
