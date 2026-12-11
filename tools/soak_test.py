#!/usr/bin/env python3
"""Soak test on two copies in a lobby session (lockstep running, P2 in play; e.g. right after
lobby_test.py --load --up 1): both bots play random inputs for --mins minutes and the run watches for
desyncs, holds, slowdowns and crashes. No test warp, no saves, no pause menu (Start / Select are
never pressed), no Stinger (the first-person button is pressed with ordinary weapons only).

Each bot, independently: walk a random direction for a random time, crouch / stand, short first-person
looks, punch, weapon / item switch taps, a quick-chat preset now and then; the guest sometimes changes
its look (lobby.pickLook). Both players get rations first (an automatic ration use revives a player at
zero life), so a fall or a hit does not end the run in a game over. Optional --sim D J [L] keeps the
network simulator on for the whole run (delay, jitter, loss on both copies' sends).

Every 10 s: ticks/s, mismatches, desync tick, delays, holds, both players' life and position, and the
area on both copies (a printed line). At the end: a summary, PASS when there were no new mismatches
and both copies are alive.
Usage: python3 -I soak_test.py [--mins 45] [--sim 20 10 2] [--seed N] [--looks]"""
import argparse
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402

CROSS, SQUARE, R1, R2, L2, TRI = 0x40, 0x80, 0x08, 0x02, 0x01, 0x10
R3, UP, RIGHT, DOWN, LEFT = 0x400, 0x1000, 0x2000, 0x4000, 0x8000


def pad(c, buttons=0, frames=6, lx=128, ly=128, rx=128, ry=128, wait=False):
    c.re.call("pad.raw", {"buttons": "%X" % buttons, "frames": frames, "lx": lx, "ly": ly, "rx": rx, "ry": ry, "wait": wait})


def act(c, rnd, guest, looks):
    r = rnd.random()
    if r < 0.45:   # walk / run
        ang = rnd.random() * 6.283
        import math
        mag = rnd.choice((60, 127))
        pad(c, 0, rnd.randint(10, 70), lx=int(128 + mag * math.cos(ang)), ly=int(128 + mag * math.sin(ang)))
    elif r < 0.55:
        pad(c, CROSS, 4)                       # crouch / stand
    elif r < 0.63:
        pad(c, R1, rnd.randint(20, 60), rx=rnd.randint(40, 216), ry=rnd.randint(60, 196))   # first-person look
    elif r < 0.71:
        pad(c, SQUARE, 4)                      # punch / fire the current weapon
    elif r < 0.78:
        pad(c, R2, 3)                          # weapon switch tap
    elif r < 0.84:
        pad(c, L2, 3)                          # item switch tap
    elif r < 0.88:
        pad(c, R3 | rnd.choice((UP, RIGHT, DOWN, LEFT)), 6)   # quick chat (with its sound)
    elif r < 0.90 and guest and looks:
        lk = rnd.choice([l["label"] for l in c.mod.call("lobby.looks")["looks"]] + [""])
        try: c.mod.call("lobby.pickLook", {"label": lk})
        except Exception: pass
    else:
        pass                                   # idle


def snapshot(H, G):
    out = []
    for c in (H, G):
        s = c.mod.call("ls.state")
        out.append(s)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mins", type=float, default=45)
    ap.add_argument("--sim", type=int, nargs="+", help="delay jitter [loss] for net.sim on both copies")
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--looks", action="store_true", help="the guest also changes its look now and then")
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    H, G = Copy("game"), Copy("game2")
    s0 = snapshot(H, G)
    if not all(s["active"] for s in s0):
        print("lockstep is not active on both copies"); return 2
    m0 = [s["mismatches"] for s in s0]
    # rations for both (gear given to P1 reaches P2 by the gain rule; rations are per player)
    T = max(s["tick"] for s in s0) + 30
    for who in (1, 2):
        for c in (H, G):
            try: c.mod.call("ls.give", {"who": who, "kind": "item", "id": 1, "count": 5, "tick": T})
            except Exception as e: print("give:", e)
    time.sleep(1.5)
    T = max(s["tick"] for s in snapshot(H, G)) + 30
    for who in (1, 2):
        for c in (H, G):
            try: c.mod.call("ls.equip", {"who": who, "kind": "item", "id": 1, "tick": T})
            except Exception as e: print("equip:", e)
    if a.sim:
        d, j = a.sim[0], a.sim[1] if len(a.sim) > 1 else 0
        loss = a.sim[2] if len(a.sim) > 2 else 0
        for c in (H, G): c.mod.call("net.sim", {"delay": d, "jitter": j, "loss": loss})
        print(f"net.sim on both copies: delay {d} jitter {j} loss {loss}", flush=True)
    t_end = time.time() + a.mins * 60
    last = time.time(); tick_last = [s["tick"] for s in s0]; epoch_last = [s.get("epoch") for s in s0]
    worst = 60.0; lines = 0; crashed = None
    try:
        while time.time() < t_end:
            for c, guest in ((H, False), (G, True)):
                try: act(c, rnd, guest, a.looks)
                except Exception as e: crashed = f"{c.game}: {e}"; break
            if crashed: break
            time.sleep(rnd.uniform(0.3, 1.2))
            if time.time() - last >= 10:
                try: s = snapshot(H, G)
                except Exception as e: crashed = f"state: {e}"; break
                dt = time.time() - last; last = time.time()
                rates = []
                for k in (0, 1):
                    if s[k].get("epoch") == epoch_last[k]: rates.append((s[k]["tick"] - tick_last[k]) / dt)
                    else: rates.append(None)
                    tick_last[k] = s[k]["tick"]; epoch_last[k] = s[k].get("epoch")
                if rates[0]: worst = min(worst, rates[0])
                lines += 1
                print(f"{lines * 10:5d}s area {s[0].get('area')}/{s[1].get('area')} epoch {s[0].get('epoch')} "
                      f"ticks/s {rates[0] and round(rates[0], 1)} mism {s[0]['mismatches'] - m0[0]}/{s[1]['mismatches'] - m0[1]} "
                      f"desync {s[0].get('desyncTick')} delay {s[0].get('myDelay')}/{s[0].get('peerDelay')} "
                      f"active {s[0]['active']}/{s[1]['active']} p1 {[round(v) for v in s[0]['p1']]} p2 {[round(v) for v in (s[0].get('p2') or [])]}", flush=True)
    finally:
        if a.sim:
            for c in (H, G):
                try: c.mod.call("net.sim", {"delay": 0, "jitter": 0, "loss": 0})
                except Exception: pass
    try: s1 = snapshot(H, G)
    except Exception as e: crashed = crashed or f"final state: {e}"; s1 = None
    print("===== summary")
    if crashed: print("CRASH / LOST BRIDGE:", crashed)
    if s1:
        dm = [s1[k]["mismatches"] - m0[k] for k in (0, 1)]
        print(f"mismatches +{dm[0]} / +{dm[1]}; desyncTick {s1[0].get('desyncTick')}; worst 10-s ticks/s {round(worst, 1)}; "
              f"epochs {s0[0].get('epoch')} -> {s1[0].get('epoch')}; active {s1[0]['active']}/{s1[1]['active']}")
        print("PASS" if not crashed and dm == [0, 0] else "FAIL")
        return 0 if not crashed and dm == [0, 0] else 1
    print("FAIL"); return 1


if __name__ == "__main__":
    sys.exit(main())
