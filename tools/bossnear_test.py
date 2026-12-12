#!/usr/bin/env python3
"""Boss Survival bosses target either player (coop.cpp "bosses target either player", setting
bossnear): Olga (fight 0, the 'boss' stage) switches her target to P2 and back. Runs on a lockstep
session already in Olga's fight with P2 built (host = game, guest = game2), e.g. after
lobby_test.py --chapter bossraiden --diff 0 --fight 0.

1. Reads Olga's position (ls.state bossnear.olga.pos) and both players' positions on the host. The far
   spot F is the current spot of the player farther from Olga (a floor point of the deck; the players
   spawn about 10800 from her); the near spot N is on the line from Olga toward F, --near units from her
   (turned by --angle degrees around her). Each player keeps its own current y.
2. Phase 1: P2 -> N, P1 -> F with ls.place on the same lockstep tick on both copies; waits up to --secs
   for Olga's target (bossnear.olga.who) to be 2 on both copies.
3. Phase 2: the placements swapped (P1 -> N, P2 -> F); waits for who == 1 on both copies.
Once per second it prints both copies' bossnear.olga (who, since, free, step, look, target, aim), the
Olga counters, both lives and the mismatch count. It stops early (FAIL "P2 low life" / "P1 low life")
when a life drops under --minlife times its value at the start, before a death ends the run.

PASS needs: the switch to P2 and back seen on both copies (who and the olga switches counter), who /
since equal on both copies at every sample (a sample taken across a switch tick is skipped), mismatches
unchanged on both copies, Olga's target / look class pointing into P2's objects (ctl2 / bones2 / cam2)
while she targets P2 and into P1's (ctl1 / bones1 / cam1) after the switch back, and the "bossnear:"
log lines of this run equal on both copies. No test warp (ls.warp) is used.
Usage: python3 -I bossnear_test.py [--near 1500] [--angle 0] [--lead 120] [--secs 40] [--minlife 0.35]"""
import argparse
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy, log_since, log_size  # noqa: E402

P2_CLASSES = ("ctl2", "bones2", "cam2")
P1_CLASSES = ("ctl1", "bones1", "cam1")


def st(c):
    return c.mod.call("ls.state")


def fmt(v):
    return "(" + " ".join(f"{x:.0f}" for x in v) + ")" if v else "-"


def hdist(a, b):
    return math.hypot(a[0] - b[0], a[2] - b[2])


def olga_counts(s):
    for b in s.get("bossnear", {}).get("bosses", []):
        if b.get("name") == "olga":
            return b
    return {}


class Run:
    def __init__(self, host, guest, a):
        self.h, self.g, self.a = host, guest, a
        self.fails = []
        self.skipped = 0
        self.samples = 0
        self.life0 = None
        self.classes = {1: {"host": set(), "guest": set()}, 2: {"host": set(), "guest": set()}}

    def fail(self, why):
        if why not in self.fails:
            self.fails.append(why)
        print(f"FAIL: {why}", flush=True)

    def sample(self):
        """One sample of both copies; returns (host state, guest state) or None when Olga is gone."""
        s1, s2 = st(self.h), st(self.g)
        self.samples += 1
        rows = []
        for name, s in (("host", s1), ("guest", s2)):
            bn = s.get("bossnear", {})
            o = bn.get("olga")
            c = olga_counts(s)
            life = bn.get("life", [-1, -1])
            if o is None:
                rows.append(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | no live Olga | life {life}")
                continue
            if o.get("who") in (1, 2):
                self.classes[int(o["who"])][name].update((o.get("look"), o.get("target")))
            rows.append(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | who {o.get('who'):.0f} since {o.get('since'):.0f} "
                        f"free {o.get('free')} step {o.get('step')} look {o.get('look')} target {o.get('target')} aim {fmt(o.get('aim'))} "
                        f"| calls {c.get('calls', 0):.0f} p2 {c.get('p2', 0):.0f} sw {c.get('switches', 0):.0f} held {c.get('held', 0):.0f} "
                        f"| life {life} | p1 {fmt(s['p1'])} p2 {fmt(s['p2'])}")
        print("\n".join(rows), flush=True)
        o1, o2 = s1.get("bossnear", {}).get("olga"), s2.get("bossnear", {}).get("olga")
        if o1 is None or o2 is None:
            self.fail(f"no live Olga on {'the host' if o1 is None else 'the guest'}{' and the guest' if o1 is None and o2 is None else ''}")
            return None
        # who / since equal on both copies; the two answers come from different ticks, so a sample whose
        # later copy switched after the earlier copy's tick is skipped
        t1, t2 = s1["tick"], s2["tick"]
        if (o1["who"], o1["since"]) != (o2["who"], o2["since"]):
            if max(o1["since"], o2["since"]) > min(t1, t2):
                self.skipped += 1
            else:
                self.fail(f"Olga's target differs: host who {o1['who']:.0f} since {o1['since']:.0f} (t{t1:.0f}), "
                          f"guest who {o2['who']:.0f} since {o2['since']:.0f} (t{t2:.0f})")
        # lives: stop before a death (a death ends the run for both)
        lives = [s1.get("bossnear", {}).get("life", [-1, -1]), s2.get("bossnear", {}).get("life", [-1, -1])]
        if self.life0 is None:
            self.life0 = lives[0]
        for k, label in ((1, "P2"), (0, "P1")):
            l0 = self.life0[k]
            if l0 > 0 and any(0 <= lv[k] < self.a.minlife * l0 for lv in lives):
                self.fail(f"{label} low life ({[lv[k] for lv in lives]} of {l0} at the start)")
                return None
        return s1, s2

    def place(self, who_near, near, far, y, ynear):
        """who_near -> near (at height ynear), the other -> far (its own y), on the same tick on both copies."""
        s1, s2 = st(self.h), st(self.g)
        tick = int(max(s1["tick"], s2["tick"])) + self.a.lead
        who_far = 3 - who_near
        reqs = [{"who": who_near, "x": near[0], "y": ynear, "z": near[2], "tick": tick},
                {"who": who_far, "x": far[0], "y": y[who_far], "z": far[2], "tick": tick}]
        for r in reqs:
            print(f"placing P{r['who']} at ({r['x']:.0f} {r['y']:.0f} {r['z']:.0f}) at tick {tick}: host "
                  f"{self.h.mod.call('ls.place', r)} guest {self.g.mod.call('ls.place', r)}", flush=True)
        return tick

    def wait_who(self, want, sw0):
        """Waits up to --secs for who == want on both copies and the switch counter past sw0 on both."""
        t0 = time.time()
        while time.time() - t0 < self.a.secs:
            time.sleep(1)
            r = self.sample()
            if r is None:
                return False
            s1, s2 = r
            if all(s["bossnear"]["olga"]["who"] == want and olga_counts(s).get("switches", 0) > sw for s, sw in zip((s1, s2), sw0)):
                print(f"Olga targets P{want} on both copies (host since {s1['bossnear']['olga']['since']:.0f}, "
                      f"guest since {s2['bossnear']['olga']['since']:.0f})", flush=True)
                for _ in range(3):   # a few more samples while she fires at the new target
                    time.sleep(1)
                    if self.sample() is None:
                        return False
                return True
        self.fail(f"no switch to P{want} on both copies within {self.a.secs:.0f} s")
        return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ylift", type=float, default=150, help="the near spot's height: the higher player's y plus this")
    ap.add_argument("--near", type=float, default=1500, help="the near spot's distance from Olga")
    ap.add_argument("--angle", type=float, default=0, help="degrees the near spot is turned around Olga off the line toward the far spot")
    ap.add_argument("--lead", type=int, default=120, help="ticks ahead for ls.place")
    ap.add_argument("--secs", type=float, default=40, help="seconds to wait for each switch")
    ap.add_argument("--minlife", type=float, default=0.35, help="stop when a player's life is under this fraction of its start value")
    a = ap.parse_args()
    host, guest = Copy("game"), Copy("game2")
    logpos = {c.game: log_size(c.game) for c in (host, guest)}
    s1, s2 = st(host), st(guest)
    if not (s1.get("active") and s2.get("active")):
        print("FAIL: lockstep is not running on both copies"); return 1
    if not (s1.get("p2") and s2.get("p2")):
        print("FAIL: P2 is not built on both copies"); return 1
    for name, s in (("host", s1), ("guest", s2)):
        bn = s.get("bossnear")
        if bn is None:
            print(f"FAIL: {name}: ls.state has no bossnear (an older build)"); return 1
        if not bn.get("on") or not bn.get("hooks"):
            print(f"FAIL: {name}: bossnear on {bn.get('on')} hooks {bn.get('hooks')}"); return 1
        if "olga" not in bn:
            print(f"FAIL: {name}: no live Olga (area {s.get('area')}, fight {s.get('boss', {}).get('fight')})"); return 1
    mm0 = (s1["mismatches"], s2["mismatches"])
    sw_start = (olga_counts(s1).get("switches", 0), olga_counts(s2).get("switches", 0))
    O = s1["bossnear"]["olga"]["pos"]
    A, B = s1["p1"], s1["p2"]
    print(f"Olga {fmt(O)}; P1 {fmt(A)} ({hdist(A, O):.0f} from her), P2 {fmt(B)} ({hdist(B, O):.0f})", flush=True)
    F = A if hdist(A, O) >= hdist(B, O) else B
    dF = hdist(F, O)
    if dF < a.near + 2000 + 1500:   # Olga's margin is 2000: the far spot must be clearly farther
        print(f"FAIL: the farther player is only {dF:.0f} from Olga; walk away from her first (no warp)"); return 1
    ux, uz = (F[0] - O[0]) / dF, (F[2] - O[2]) / dF
    ang = math.radians(a.angle)
    nx, nz = ux * math.cos(ang) - uz * math.sin(ang), ux * math.sin(ang) + uz * math.cos(ang)
    N = (O[0] + a.near * nx, O[1], O[2] + a.near * nz)
    y = {1: A[1], 2: B[1]}
    ynear = max(A[1], B[1]) + a.ylift   # run 1: P2 placed at its own (lower) y 1500 from Olga fell through the deck; the higher of the two plus a lift
    print(f"near spot {fmt(N)} ({a.near:.0f} from Olga), far spot {fmt(F)} ({dF:.0f})", flush=True)
    run = Run(host, guest, a)
    if run.sample() is None:
        return report(run, host, guest, mm0, sw_start, logpos)
    # phase 1: P2 near, P1 far -> Olga switches to P2
    print("phase 1: P2 near Olga, P1 far", flush=True)
    run.place(2, N, F, y, ynear)
    o1, o2 = st(host), st(guest)
    sw = (olga_counts(o1).get("switches", 0), olga_counts(o2).get("switches", 0))
    if (o1["bossnear"].get("olga") or {}).get("who") == 2 and (o2["bossnear"].get("olga") or {}).get("who") == 2:
        print("Olga already targets P2: phase 1 waits only for who == 2", flush=True)
        sw = (sw[0] - 1, sw[1] - 1)
    ok = run.wait_who(2, sw)
    # phase 2: swapped -> Olga switches back to P1 (after her hold, at a decision point)
    if ok:
        print("phase 2: P1 near Olga, P2 far", flush=True)
        run.place(1, N, F, y, ynear)
        o1, o2 = st(host), st(guest)
        run.wait_who(1, (olga_counts(o1).get("switches", 0), olga_counts(o2).get("switches", 0)))
    return report(run, host, guest, mm0, sw_start, logpos)


def report(run, host, guest, mm0, sw_start, logpos):
    s1, s2 = st(host), st(guest)
    print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}", flush=True)
    if (s1["mismatches"], s2["mismatches"]) != mm0:
        run.fail("mismatches changed")
    sw = (olga_counts(s1).get("switches", 0) - sw_start[0], olga_counts(s2).get("switches", 0) - sw_start[1])
    print(f"Olga switches in this run: host {sw[0]:.0f}, guest {sw[1]:.0f}; samples {run.samples} ({run.skipped} across a switch tick)", flush=True)
    if sw[0] != sw[1]:
        run.fail(f"switch counts differ (host {sw[0]:.0f}, guest {sw[1]:.0f})")
    for who, want in ((2, P2_CLASSES), (1, P1_CLASSES)):
        for name in ("host", "guest"):
            seen = run.classes[who][name]
            print(f"{name}: look / target classes while she targeted P{who}: {sorted(x for x in seen if x)}", flush=True)
            if who == 2 and not seen & set(want):
                run.fail(f"{name}: no look / target into P2's objects while she targeted P2")
            if who == 1 and sw[0] >= 2 and not seen & set(want):
                run.fail(f"{name}: no look / target into P1's objects after the switch back")
    # the bossnear log lines of this run (sim values and ticks only) must be the same on both copies
    strip = re.compile(r"^\d\d:\d\d:\d\d\.\d{3} ")
    lines = {}
    for c in (host, guest):
        lines[c.game] = [strip.sub("", ln) for ln in log_since(c.game, logpos[c.game]).splitlines() if "bossnear:" in ln]
        for ln in lines[c.game][-8:]:
            print(f"{c.game} log: {ln}", flush=True)
    if lines["game"] != lines["game2"]:
        run.fail(f"the bossnear log lines differ (host {len(lines['game'])}, guest {len(lines['game2'])})")
    if sw[0] < 2 and not run.fails:
        run.fail(f"only {sw[0]:.0f} switch(es) seen, 2 expected (to P2 and back)")
    print("PASS" if not run.fails else "FAIL: " + "; ".join(run.fails), flush=True)
    return 0 if not run.fails else 2


if __name__ == "__main__":
    sys.exit(main())
