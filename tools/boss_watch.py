#!/usr/bin/env python3
"""Watch a Boss Survival fight on a lockstep session (host = game, guest = game2, both in the fight with
P2 built, e.g. after lobby_test.py --fight N-1 and boss_reach.py --fight N) and check bossnear (coop.cpp
"bosses target either player") on both copies.

Every --every seconds prints, per copy: tick, mismatches, both lives, both positions, and the live boss's
bossnear object (Fatman / Vamp / Solidus / Harrier / Olga: who, since, free, state; RAYs: who per RAY)
plus the boss counters (calls, p2, switches, held).

With --p2near D: at --at seconds P2 is placed D units from the boss (on the line from the boss toward
P2's spot, at the higher player's y plus --ylift) and P1 is left where it is; at --back seconds after that,
P2 goes back to its spot. ls.place on the same lockstep tick on both copies; no test warp. With the RAYs
(bossnear "rays", one entry per RAY) P2 is placed near the RAY nearest to P2 (the first RAY if none has a
position); who 2 on any RAY counts as a switch to P2.

--quick (Fatman's bomb timer, a game over after about 50 s): --secs 32 --at 3 --back 17 (P2 placed at 3 s,
back at 20 s) and --p2near 2500 unless given; an explicit --secs / --at / --back / --p2near wins.

Checks (PASS / FAIL at the end): mismatches unchanged on both copies; the boss's who / since equal on both
copies whenever both samples are past the later 'since' (samples across a switch are skipped); the
"bossnear:" log lines of this run equal on both copies; boss calls rising; no player under --minlife of
its start life (stops early). With --want-p2: at least one switch to P2 seen (who 2 on both copies).
Usage: python3 -I boss_watch.py [--secs 90] [--every 2] [--p2near 2500 --at 10 --back 40] [--quick] [--want-p2]"""
import argparse
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy, log_since, log_size  # noqa: E402

BOSS_KEYS = ("olga", "fatman", "vamp", "solidus", "harrier")


def st(c):
    return c.mod.call("ls.state")


def fmt(v):
    return "(" + " ".join(f"{x:.0f}" for x in v) + ")" if v else "-"


def boss_of(bn):
    for k in BOSS_KEYS:
        if bn.get(k) is not None:
            return k, bn[k]
    if bn.get("rays"):
        return "ray", None
    return None, None


def counts(bn, name):
    for b in bn.get("bosses", []):
        if b.get("name") == name:
            return b
    return {}


def ray_near(rays, p2):
    """The RAY nearest to P2 (x/z), or the first RAY; None when there is none."""
    rs = [r for r in rays if r.get("pos")]
    if not rs:
        return rays[0] if rays else None
    if not p2:
        return rs[0]
    return min(rs, key=lambda r: math.hypot(r["pos"][0] - p2[0], r["pos"][2] - p2[2]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--secs", type=float, default=None)
    ap.add_argument("--every", type=float, default=2)
    ap.add_argument("--p2near", type=float, default=None)
    ap.add_argument("--at", type=float, default=None)
    ap.add_argument("--back", type=float, default=None)
    ap.add_argument("--ylift", type=float, default=150)
    ap.add_argument("--lead", type=int, default=120)
    ap.add_argument("--minlife", type=float, default=0.3)
    ap.add_argument("--want-p2", action="store_true")
    ap.add_argument("--edge", type=float, default=3000, help="RAYs: P2 and P1 go this far from the arena centre (the players' start midpoint), "
                    "P2 toward the RAY nearest to P2, P1 the other way (the RAYs sit outside the arena: placing P2 next to one drops it in the water)")
    ap.add_argument("--quick", action="store_true", help="Fatman's bomb timer: secs 32, P2 near at 3 s, back at 20 s")
    a = ap.parse_args()
    dflt = dict(secs=32, at=3, back=17, p2near=2500) if a.quick else dict(secs=90, at=10, back=40, p2near=0)
    for k, v in dflt.items():
        if getattr(a, k) is None: setattr(a, k, v)
    if a.quick:
        print(f"quick: secs {a.secs:.0f} p2near {a.p2near:.0f} at {a.at:.0f} back {a.back:.0f} (back at ~{a.at + a.back:.0f} s)", flush=True)
    H, G = Copy("game"), Copy("game2")
    logpos = [log_size(c.game) for c in (H, G)]
    s = [st(H), st(G)]
    mm0 = [x["mismatches"] for x in s]
    fails = []
    def fail(w):
        if w not in fails: fails.append(w)
        print("FAIL:", w, flush=True)
    for c, x in zip((H, G), s):
        bn = x.get("bossnear", {})
        print(f"{c.game}: area {x.get('area')} tick {x['tick']:.0f} active {x['active']} p2 {bool(x['p2'])} bossnear on {bn.get('on')} hooks {bn.get('hooks')}", flush=True)
    name, _ = boss_of(s[0].get("bossnear", {}))
    print("boss:", name, flush=True)
    if not name:
        fail("no live boss in the bossnear state")
    calls0 = counts(s[0].get("bossnear", {}), name or "").get("calls", 0)
    life0 = None
    seen_p2 = [False, False]
    spot2, spot1 = s[0]["p2"], s[0]["p1"]
    centre = ((spot1[0] + spot2[0]) / 2, (spot1[2] + spot2[2]) / 2)
    placed = back_done = False
    t0 = time.time(); skipped = 0
    while time.time() - t0 < a.secs:
        time.sleep(a.every)
        el = time.time() - t0
        s = [st(H), st(G)]
        rows = []
        objs = []
        bpos = None  # host: the boss position used for --p2near (a RAY: the one nearest to P2)
        for lbl, x in (("host", s[0]), ("guest", s[1])):
            bn = x.get("bossnear", {})
            k, o = boss_of(bn)
            c = counts(bn, k or "")
            life = bn.get("life", [-1, -1])
            if k == "ray":
                rs = bn.get("rays", [])
                desc = "rays " + " ".join(f"{r.get('who', 0):.0f}{'f' if r.get('free') else ''}" for r in rs)
                objs.append(None)
                if any(r.get("who") == 2 for r in rs): seen_p2[0 if lbl == "host" else 1] = True
                if lbl == "host":
                    rn = ray_near(rs, x.get("p2"))
                    if rn is not None:
                        bpos = rn.get("pos")
                        desc += f" | near P2: ray {rs.index(rn)} who {rn.get('who', 0):.0f} pos {fmt(bpos)}"
            elif o is not None:
                desc = f"{k} who {o.get('who', 0):.0f} since {o.get('since', 0):.0f} free {o.get('free')} state {o.get('state', o.get('step', o.get('think')))} pos {fmt(o.get('pos'))}"
                if "hold" in o:   # Fatman (fatsoft): the hold reason, the other player's run of better updates, brain words
                    desc += f" hold {o.get('hold')} adv {o.get('adv', 0):.0f} beh {o.get('beh', 0):.0f}/{o.get('phase', 0):.0f}/{o.get('mode', 0):.0f} act {o.get('action', 0):.0f} burst {o.get('burst', 0):.0f} mag {o.get('mag', 0):.0f}"
                objs.append(o)
                if o.get("who") == 2: seen_p2[0 if lbl == "host" else 1] = True
                if lbl == "host": bpos = o.get("pos")
            else:
                desc = "no live boss"; objs.append(None)
            rows.append(f"{lbl:5} t{x['tick']:.0f} mm {x['mismatches']:.0f} {x.get('area')} | {desc} | calls {c.get('calls', 0):.0f} p2 {c.get('p2', 0):.0f} "
                        f"sw {c.get('switches', 0):.0f} held {c.get('held', 0):.0f} | life {life} | p1 {fmt(x['p1'])} p2 {fmt(x['p2'])}")
        print(f"[{el:4.0f}s]\n" + "\n".join(rows), flush=True)
        o1, o2 = objs
        if o1 is not None and o2 is not None and (o1.get("who"), o1.get("since")) != (o2.get("who"), o2.get("since")):
            if max(o1.get("since", 0), o2.get("since", 0)) > min(s[0]["tick"], s[1]["tick"]): skipped += 1
            else: fail(f"target differs: host {o1.get('who')}/{o1.get('since')} guest {o2.get('who')}/{o2.get('since')}")
        lives = [x.get("bossnear", {}).get("life", [-1, -1]) for x in s]
        if life0 is None: life0 = lives[0]
        low = [lbl for k, lbl in ((0, "P1"), (1, "P2")) if life0[k] > 0 and any(0 <= lv[k] < a.minlife * life0[k] for lv in lives)]
        if low:
            print(f"stopping: {', '.join(low)} low life {lives}", flush=True); break
        if not s[0]["active"] or not s[1]["active"]:
            print("stopping: lockstep not active", flush=True); break
        if a.p2near and not placed and el >= a.at and bpos and name == "ray":
            B = bpos
            d = math.hypot(B[0] - centre[0], B[2] - centre[1]) or 1
            ux, uz = (B[0] - centre[0]) / d, (B[2] - centre[1]) / d
            T = int(max(s[0]["tick"], s[1]["tick"])) + a.lead
            for who, sg, spot in ((2, 1, spot2), (1, -1, spot1)):
                r = {"who": who, "x": centre[0] + sg * a.edge * ux, "y": spot[1] + a.ylift, "z": centre[1] + sg * a.edge * uz, "tick": T}
                print(f"placing P{who} at ({r['x']:.0f} {r['y']:.0f} {r['z']:.0f}), {a.edge:.0f} from the arena centre {'toward' if sg > 0 else 'away from'} "
                      f"the RAY at {fmt(B)} ({d:.0f} from the centre), tick {T}: host {H.mod.call('ls.place', r)} guest {G.mod.call('ls.place', r)}", flush=True)
            placed, tp = True, el
        elif a.p2near and not placed and el >= a.at and bpos:
            B, P = bpos, s[0]["p2"]
            d = math.hypot(P[0] - B[0], P[2] - B[2]) or 1
            N = (B[0] + (P[0] - B[0]) / d * a.p2near, B[2] + (P[2] - B[2]) / d * a.p2near)
            y = max(s[0]["p1"][1], s[0]["p2"][1]) + a.ylift
            T = int(max(s[0]["tick"], s[1]["tick"])) + a.lead
            r = {"who": 2, "x": N[0], "y": y, "z": N[1], "tick": T}
            print(f"placing P2 at ({N[0]:.0f} {y:.0f} {N[1]:.0f}), {a.p2near:.0f} from the {name or 'boss'} (was {d:.0f}), tick {T}: "
                  f"host {H.mod.call('ls.place', r)} guest {G.mod.call('ls.place', r)}", flush=True)
            placed, tp = True, el
        if placed and not back_done and el >= tp + a.back:
            T = int(max(s[0]["tick"], s[1]["tick"])) + a.lead
            for who, spot in ((2, spot2),) + (((1, spot1),) if name == "ray" else ()):
                r = {"who": who, "x": spot[0], "y": spot[1] + a.ylift, "z": spot[2], "tick": T}
                print(f"placing P{who} back at {fmt(spot)}, tick {T}: host {H.mod.call('ls.place', r)} guest {G.mod.call('ls.place', r)}", flush=True)
            back_done = True
    s = [st(H), st(G)]
    for lbl, x, m in (("host", s[0], mm0[0]), ("guest", s[1], mm0[1])):
        print(f"{lbl}: mismatches {m:.0f} -> {x['mismatches']:.0f}, desyncTick {x.get('desyncTick')}", flush=True)
        if x["mismatches"] > m: fail(f"{lbl} mismatches rose")
    calls1 = counts(s[0].get("bossnear", {}), name or "").get("calls", 0)
    if name and calls1 <= calls0: fail(f"{name} calls did not rise ({calls0} -> {calls1})")
    lines = []
    for c, p in zip((H, G), logpos):
        lines.append([l.split(" ", 1)[1] if " " in l else l for l in log_since(c.game, p).splitlines() if "bossnear:" in l and "first update" not in l])
    print(f"bossnear log lines: host {len(lines[0])} guest {len(lines[1])}", flush=True)
    for l in lines[0][:30]: print("  host:", l[:200])
    if lines[0] != lines[1]:
        fail("bossnear log lines differ between the copies")
        for l in lines[1][:30]: print("  guest:", l[:200])
    print(f"who 2 seen: host {seen_p2[0]} guest {seen_p2[1]}; samples across a switch skipped {skipped}", flush=True)
    if a.want_p2 and not all(seen_p2): fail("no switch to P2 on both copies")
    print("PASS" if not fails else "FAIL: " + "; ".join(fails), flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
