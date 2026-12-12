#!/usr/bin/env python3
"""Reach Boss Survival fight N (1..7) for a live test: on a lockstep session already in Olga's fight with
P2 built (host = game, guest = game2), started with lobby_test.py --chapter bossraiden|bosssnake --fight N-1
(lobby_test.py --fight N-1, then this script with --fight N; the 'boss' stage
resets the index at the start, and the mod puts the asked-for N-1 in on both copies at Olga's epoch start,
coop.cpp boss_fight_override, so the first stage is Olga's whatever N is), Olga is defeated through the mod's test command boss.kill (her own damage apply 0x2769F0, so the game's
script clears the fight: proc E5EE1F -> 23877F, the results screen, 586FED: $V0_1512 + 1, the stage card,
B0EA7F: the next area's load; see coop.cpp "boss.kill"), then the results screen is pressed through and
the script waits until both copies are in fight N's area with P2 built.

1. Checks: lockstep active and P2 built on both copies, a live Olga on both (ls.state bossnear.olga), and
   the fight index $V0_1512 (ls.state boss.fight) N-1 on both (586FED loads fight index + 1); the failure
   message shows boss.fightOvr (the override still pending) and boss.fightOvrDone (the one put in, -1 none).
2. boss.kill {check, tick, epoch} on both copies (nothing queued), then boss.kill {tick, epoch} on both with
   the same tick (the larger current tick + --lead) and epoch; on a refusal after the first queue,
   boss.kill {cancel} on every copy. Then waits until both report the kill (bossnear.kill.last
   "olga killed ..."; the two results must be equal).
3. Presses CONFIRM on the host (P1's pad, which the results screen reads; lockstep runs it on both copies)
   and, unless --host-only, on the guest too (P2's pad, its own player) every --gap seconds while the
   copies are still in Olga's area, after --settle seconds for the defeat and the fade. After the area
   changed: while a copy has no player yet (an intro or the stage card), START / CONFIRM alternately on
   the host only, as lobby_test.py's intro loop (between epochs the guest's pad follows the host's).
4. Waits until both copies report fight N's area (1 w03b, 2 w20c, 3 w25a, 4 w31c, 5 w44a, 6 w46a,
   7 w61a) and P2 is built on both (--p2wait seconds), lockstep active.
PASS: both in the area with P2 built, lockstep active, desyncTick -1 and mismatches not above their start
values on either copy. No test warp (ls.warp) is used.
Usage: python3 -I boss_reach.py --fight N [--lead 120] [--settle 4] [--gap 1.5] [--timeout 240] [--p2wait 120] [--host-only]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy, log_since, log_size  # noqa: E402

AREAS = {1: "w03b", 2: "w20c", 3: "w25a", 4: "w31c", 5: "w44a", 6: "w46a", 7: "w61a"}


def st(c):
    return c.mod.call("ls.state")


def area_work(c):
    s = c.state()
    return s.get("area", ""), s.get("work", "0")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fight", type=int, required=True, choices=range(1, 8), metavar="1..7", help="the fight to reach (its index $V0_1512)")
    ap.add_argument("--lead", type=int, default=120, help="ticks ahead for boss.kill")
    ap.add_argument("--settle", type=float, default=4, help="seconds after the kill before the first CONFIRM")
    ap.add_argument("--gap", type=float, default=1.5, help="seconds between presses")
    ap.add_argument("--timeout", type=float, default=240, help="seconds to reach the fight's area")
    ap.add_argument("--p2wait", type=float, default=120, help="seconds to wait for P2 in the new area")
    ap.add_argument("--host-only", action="store_true", help="press the results screen on the host only")
    a = ap.parse_args()
    want = AREAS[a.fight]
    host, guest = Copy("game"), Copy("game2")
    cs = (host, guest)
    logpos = {c.game: log_size(c.game) for c in cs}
    ss = [st(c) for c in cs]
    if not all(s.get("active") for s in ss):
        print("FAIL: lockstep is not running on both copies"); return 1
    if not all(s.get("p2") for s in ss):
        print("FAIL: P2 is not built on both copies"); return 1
    for c, s in zip(cs, ss):
        bn = s.get("bossnear")
        if bn is None or "kill" not in bn:
            print(f"FAIL: {c.game}: ls.state has no bossnear.kill (an older build)"); return 1
        if "olga" not in bn:
            print(f"FAIL: {c.game}: no live Olga (area {area_work(c)[0]}, fight {s.get('boss', {}).get('fight')}); start with lobby_test.py --fight {a.fight - 1}"); return 1
    fights = [s.get("boss", {}).get("fight") for s in ss]
    if fights[0] != fights[1] or fights[0] != a.fight - 1:
        bs = [s.get("boss", {}) for s in ss]
        print(f"FAIL: fight index $V0_1512 host {fights[0]} guest {fights[1]}; Olga's results load fight index + 1, so {a.fight - 1} is needed "
              f"(lobby_test.py --fight {a.fight - 1}; override pending host {bs[0].get('fightOvr')} guest {bs[1].get('fightOvr')}, "
              f"put in host {bs[0].get('fightOvrDone')} guest {bs[1].get('fightOvrDone')})"); return 1
    start_area = [area_work(c)[0] for c in cs]
    if start_area[0] != start_area[1]:
        print(f"FAIL: the copies are in different areas ({start_area})"); return 1
    mm0 = [s["mismatches"] for s in ss]
    print(f"in {start_area[0]} (fight index {fights[0]}), Olga hp host {ss[0]['bossnear']['olga'].get('hp')} guest {ss[1]['bossnear']['olga'].get('hp')}; "
          f"mismatches host {mm0[0]:.0f} guest {mm0[1]:.0f}", flush=True)

    # 2. boss.kill on both copies at the same tick of the same epoch: first a check on both (nothing queued),
    # then the request; any refusal after the first queue cancels it on every copy (one copy alone killing
    # Olga loads the next fight on that copy only)
    epochs = [s.get("epoch") for s in ss]
    if epochs[0] != epochs[1]:
        print(f"FAIL: the copies are in different epochs ({epochs})"); return 1
    epoch = int(epochs[0])
    tick = int(max(s["tick"] for s in ss)) + a.lead
    req = {"tick": tick, "epoch": epoch}
    for c in cs:
        try:
            r = c.mod.call("boss.kill", dict(req, check=True))
        except Exception as e:   # the bridge's error (no lockstep, another epoch, a passed tick, no live boss, an unsupported boss)
            print(f"FAIL: {c.game}: boss.kill check refused: {e}"); return 1
        print(f"{c.game}: boss.kill check {r}", flush=True)
    try:
        for c in cs:
            r = c.mod.call("boss.kill", req)
            print(f"{c.game}: boss.kill {r}", flush=True)
    except Exception as e:
        print(f"FAIL: {c.game}: boss.kill refused: {e}; cancelling on every copy", flush=True)
        for q in cs:
            try:
                print(f"{q.game}: boss.kill cancel {q.mod.call('boss.kill', {'cancel': True})}", flush=True)
            except Exception as e2:
                print(f"{q.game}: boss.kill cancel failed: {e2} (restart the session before another test)", flush=True)
        return 1
    t0, res = time.time(), [None, None]
    while time.time() - t0 < 30:
        time.sleep(0.5)
        for i, c in enumerate(cs):
            s = st(c)
            k = s.get("bossnear", {}).get("kill", {})
            if res[i] is None and not k.get("pending") and s.get("epoch") == ss[i].get("epoch") and s["tick"] >= tick and k.get("last"):
                res[i] = k["last"]
        if all(res): break
    for c, r in zip(cs, res):
        print(f"{c.game}: kill result: {r}", flush=True)
    if not all(r and r.startswith("olga killed") for r in res):
        print("FAIL: Olga was not killed on both copies (see 'test: boss.kill' in mgs2coop.log)"); return 2
    if res[0] != res[1]:
        print("FAIL: the kill results differ between the copies (a late request or a desync)"); return 2

    # 3. results screen, stage card, the next area's load
    time.sleep(a.settle)
    t0, last_print, i = time.time(), 0, 0
    aw = [area_work(c) for c in cs]
    while time.time() - t0 < a.timeout:
        aw = [area_work(c) for c in cs]
        if all(x[0] == want and x[1] != "0" for x in aw): break
        if time.time() - last_print > 5:
            last_print = time.time()
            print(f"  {time.time() - t0:.0f} s: host {aw[0]} guest {aw[1]}", flush=True)
        if all(x[0] == start_area[0] for x in aw):   # still in Olga's area: the results screen
            host.pad("CONFIRM")
            if not a.host_only: guest.pad("CONFIRM")
        elif any(x[1] == "0" for x in aw):           # loading / stage card / intro: the host only
            host.pad("START" if i % 2 == 0 else "CONFIRM"); i += 1
        time.sleep(a.gap)
    for c, x in zip(cs, aw):
        print(f"{c.game}: area {x[0]} player {'yes' if x[1] != '0' else 'no'}", flush=True)
    if not all(x[0] == want for x in aw):
        for c in cs: c.shot(f"bossreach_{a.fight}_fail")
        print(f"FAIL: not both in {want} after {a.timeout:.0f} s (host {aw[0][0]}, guest {aw[1][0]}); see the bossreach shots"); return 3

    # 4. P2 in the new fight
    t0, last_print = time.time(), 0
    while time.time() - t0 < a.p2wait:
        ss = [st(c) for c in cs]
        if all(s.get("p2") and s.get("active") for s in ss): break
        if time.time() - last_print > 5:
            last_print = time.time()
            print("  waiting for P2: " + "; ".join(f"{c.game} tick {s['tick']} active {s['active']} sceneHeld {s.get('sceneHeld')} entryHeld {s.get('entryHeld')} "
                                                  f"p1FreeTicks {s.get('p1FreeTicks')} held {s.get('held')} {s.get('holdReason')}" for c, s in zip(cs, ss)), flush=True)
        time.sleep(1)
    ss = [st(c) for c in cs]
    for c in cs: c.shot(f"bossreach_{a.fight}")
    fails = []
    for c, s, m0 in zip(cs, ss, mm0):
        b = s.get("boss", {})
        print(f"{c.game}: area {area_work(c)[0]} fight {b.get('fight')} epoch {s['epoch']} tick {s['tick']} active {s['active']} "
              f"p2 {'yes' if s['p2'] else 'no'} desyncTick {s['desyncTick']} mismatches {m0:.0f} -> {s['mismatches']:.0f}", flush=True)
        if not s.get("active"): fails.append(f"{c.game}: lockstep not active")
        if not s.get("p2"): fails.append(f"{c.game}: P2 not built")
        if s.get("desyncTick", -1) != -1: fails.append(f"{c.game}: desync at tick {s['desyncTick']}")
        if s["mismatches"] > m0: fails.append(f"{c.game}: mismatches {m0:.0f} -> {s['mismatches']:.0f}")
        if b.get("fight") != a.fight: fails.append(f"{c.game}: fight index {b.get('fight')}, expected {a.fight}")
    for c in cs:
        for ln in log_since(c.game, logpos[c.game]).splitlines():
            if "boss.kill" in ln or "boss survival: " in ln or "P2 spawn: Boss Survival" in ln or "lockstep: REFUSED" in ln:
                print(f"{c.game} log: {ln.strip()}", flush=True)
    print("PASS" if not fails else "FAIL: " + "; ".join(fails), flush=True)
    return 0 if not fails else 4


if __name__ == "__main__":
    sys.exit(main())
