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
area on both copies (a printed line). Out of the world, counted from those snapshots (both copies,
both players): a position that is not finite (null in ls.state) or has |x|, |y| or |z| > 1e6 (no
fixed y floor: w11a's dock floor is at y -45000; a fall with no floor passes 1e6 in about 2.5 s); and
P2's out-of-world guard repairs (ls.state p2place.repairs), which catch a fall well before that. At
the end: a summary, PASS when there were no new mismatches, no out-of-world snapshot, no guard repair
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


WORLD_BOUND = 1.0e6   # the mod's pos_in_world bound


def pos_out(p):
    """'far' (not finite / |x|, |y| or |z| > 1e6), or None for an in-world position."""
    if not p: return None   # no such player now
    if any(v is None for v in p) or any(abs(v) > WORLD_BOUND for v in p): return "far"
    return None


def fmt_pos(p):
    return [None if v is None else round(v) for v in (p or [])]


def guard_repairs(s):
    return (s.get("p2place") or {}).get("repairs", 0)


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
    g0 = [guard_repairs(s) for s in s0]
    oow = []                                  # (seconds, copy, player, kind, position)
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
                for k in (0, 1):
                    for who in ("p1", "p2"):
                        kind = pos_out(s[k].get(who))
                        if kind:
                            oow.append((lines * 10, ("host", "guest")[k], who, kind, fmt_pos(s[k].get(who))))
                            print(f"OUT OF WORLD: {('host', 'guest')[k]} {who} {kind} at {fmt_pos(s[k].get(who))}", flush=True)
                print(f"{lines * 10:5d}s area {s[0].get('area')}/{s[1].get('area')} epoch {s[0].get('epoch')} "
                      f"ticks/s {rates[0] and round(rates[0], 1)} mism {s[0]['mismatches'] - m0[0]}/{s[1]['mismatches'] - m0[1]} "
                      f"desync {s[0].get('desyncTick')} delay {s[0].get('myDelay')}/{s[0].get('peerDelay')} "
                      f"active {s[0]['active']}/{s[1]['active']} p1 {fmt_pos(s[0].get('p1'))} p2 {fmt_pos(s[0].get('p2'))} "
                      f"repairs {guard_repairs(s[0]) - g0[0]}/{guard_repairs(s[1]) - g0[1]}", flush=True)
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
        dg = [guard_repairs(s1[k]) - g0[k] for k in (0, 1)]
        print(f"mismatches +{dm[0]} / +{dm[1]}; desyncTick {s1[0].get('desyncTick')}; worst 10-s ticks/s {round(worst, 1)}; "
              f"epochs {s0[0].get('epoch')} -> {s1[0].get('epoch')}; active {s1[0]['active']}/{s1[1]['active']}")
        pp = [s1[k].get("p2place") or {} for k in (0, 1)]
        print(f"out of world: {len(oow)} snapshot(s); P2 guard repairs +{dg[0]} / +{dg[1]}; "
              f"switch placements {pp[0].get('switchPlaced')}/{pp[1].get('switchPlaced')}, rejected {pp[0].get('switchRejected')}/{pp[1].get('switchRejected')}; "
              f"P1 out (logged only) {pp[0].get('p1Out')}/{pp[1].get('p1Out')}")
        for t, cp, who, kind, p in oow[:20]: print(f"  {t:5d}s {cp} {who} {kind} at {p}")
        reasons = []
        if crashed: reasons.append("crash / lost bridge")
        if dm != [0, 0]: reasons.append("mismatches")
        if oow: reasons.append(f"out of world ({len(oow)} snapshot(s))")
        if dg != [0, 0]: reasons.append(f"P2 guard repairs ({dg[0]}/{dg[1]})")
        print("PASS" if not reasons else "FAIL: " + ", ".join(reasons))
        return 0 if not reasons else 1
    print("FAIL"); return 1


if __name__ == "__main__":
    sys.exit(main())
