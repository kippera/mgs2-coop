#!/usr/bin/env python3
"""Sharing checks on a running lockstep session (both copies in game, P2 spawned; a quiet spot such as the
Strut A roof w12c):
  drop     P1 gets 3 rations, equips them, opens the item menu (L2 held) and presses Triangle: the drop is
           made once the menu is idle again (ls.state itemdrop.made + 1, P1's rations 3 -> 2) and the
           pickup goes to P2 (P2's rations +1), never back to P1. Then the same for SOCOM ammo from the
           weapon menu (P1 SOCOM 30 -> 18, P2 +12). 0 new mismatches.
  supp     P1 gets the SOCOM and its suppressor (item 29; the ownership rule gives both to P2), P1 equips
           both: P1's suppressor is used up (attached), P2 keeps its own (no "P2 loses gear item 29");
           then P2 equips both and its own is used up too (attached for P2). 0 new mismatches.
  boxrev   P1 gets a cardboard box (item 16, mirrored to P2), P2 equips it, P1 is downed (ls.kill) and P2
           revives P1 while wearing the box (revive_test's hold check).
Usage: python3 -I share_test.py [--tests drop,supp,boxrev]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import items_test as it  # noqa: E402
import revive_test as rt  # noqa: E402

H, G = it.H, it.G
L2, R2, TRI = 0x1, 0x2, 0x10


def mm():
    return it.mismatches()


def state(c, key):
    return c.mod.call("ls.state").get(key, {})


def log_tail(c, since):
    p = os.path.join(it.bot.ROOT, c.game, "plugins", "mgs2coop.log")
    with open(p, errors="replace") as f:
        f.seek(since)
        return f.read()


def log_size(c):
    return os.path.getsize(os.path.join(it.bot.ROOT, c.game, "plugins", "mgs2coop.log"))


def menu_drop(c, menu):
    """Open the menu (held), Triangle once while it is open, release; the drop is made after it closes."""
    it.pad(c, menu, 40, after=0)            # held past the open count (12)
    it.pad(c, menu | TRI, 4, after=0)       # Triangle press edge with the menu open
    it.pad(c, menu, 10, after=0)
    it.pad(c, 0, 20)
    time.sleep(1.5)


def landing():
    """where the last drop lies now: its pickup's position (+0x260), from the host's log line and memory"""
    import re, struct
    ls = [l for l in log_tail(H, 0).split("\n") if "itemdrop: P" in l and "(pickup " in l]
    m = re.search(r"\(pickup ([0-9a-fA-F]+)", ls[-1])
    b = bytes.fromhex(H.re.call("re.readabs", {"addr": f"{int(m[1], 16) + 0x260:X}", "size": 12})["hex"].replace(" ", ""))
    return struct.unpack("<3f", b)


def test_drop():
    m0 = mm()
    if not it.give(1, "item", 1, 3): return
    e = it.equip_cmd(1, "item", 1)
    print(f"P1 equipped {e}", flush=True)
    d0 = state(H, "itemdrop"); r0 = it.inv("item", 1)
    menu_drop(H, L2)
    d1 = state(H, "itemdrop"); dg = state(G, "itemdrop"); r1 = dict(it.inv("item", 1), p2=r0.get("p2"))   # P2's baseline from before the drop (it may already have taken it)
    print(f"itemdrop host {d1} guest {dg}; rations {r0} -> {r1}", flush=True)
    it.check("ration drop made on both copies", d1.get("made", 0) == d0.get("made", 0) + 1 and dg.get("made") == d1.get("made"), f"(host {d1}, guest {dg})")
    it.check("P1's rations 3 -> 2", r1.get("p1") == 2, f"({r0.get('p1')} -> {r1.get('p1')})")
    # P2 stands 450 from P1; the toss goes where P1 faces. Wait for the pickup, else bring P2 to where it landed.
    t0 = time.time(); r2 = r1
    while time.time() - t0 < 6:
        r2 = it.inv("item", 1)
        if r2.get("p2") != r1.get("p2"): break
        time.sleep(0.5)
    if r2.get("p2") == r1.get("p2"):
        p = it.positions()
        q = landing(); print(f"no pickup yet (positions {p}): P2 placed where it landed {q}", flush=True)
        T = it.tick_both() + 45
        for c in (H, G): print(c.mod.call("ls.place", {"who": 2, "x": q[0], "y": p[0][1], "z": q[2], "tick": T}))
        it.wait_tick(T); time.sleep(2.0)
        r2 = it.inv("item", 1)
    it.check("P2 took the dropped ration (+1)", r2.get("p2") == (r1.get("p2") or 0) + 1, f"(P2 {r1.get('p2')} -> {r2.get('p2')}, P1 {r2.get('p1')})")
    it.check("P1 did not take its own drop back", r2.get("p1") == 2, f"(P1 {r2.get('p1')})")
    it.shot("drop_ration")
    # SOCOM ammo from the weapon menu
    if not it.give(1, "weapon", 3, 30): return
    it.equip_cmd(1, "weapon", 3)
    a0 = it.inv("weapon", 3)
    menu_drop(H, R2)
    a1 = dict(it.inv("weapon", 3), p2=a0.get("p2"))
    print(f"SOCOM ammo {a0} -> {a1}", flush=True)
    it.check("P1's SOCOM ammo 30 -> 18", a1.get("p1") == 18, f"({a0.get('p1')} -> {a1.get('p1')})")
    t0 = time.time(); a2 = a1
    while time.time() - t0 < 6:
        a2 = it.inv("weapon", 3)
        if a2.get("p2") != a1.get("p2"): break
        time.sleep(0.5)
    if a2.get("p2") == a1.get("p2"):
        p = it.positions()
        q = landing(); T = it.tick_both() + 45
        for c in (H, G): c.mod.call("ls.place", {"who": 2, "x": q[0], "y": p[0][1], "z": q[2], "tick": T})
        it.wait_tick(T); time.sleep(2.0)
        a2 = it.inv("weapon", 3)
    it.check("P2 took the dropped SOCOM ammo (+12)", a2.get("p2") == (a1.get("p2") or 0) + 12, f"(P2 {a1.get('p2')} -> {a2.get('p2')})")
    it.shot("drop_socom")
    it.check("drop: no new mismatches", mm() == m0, f"({m0} -> {mm()})")


def test_supp():
    m0 = mm(); lp = {c.game: log_size(c) for c in (H, G)}
    if not it.give(1, "weapon", 3, 30): return
    if not it.give(1, "item", 29, 1): return
    s0 = it.inv("item", 29)
    print(f"suppressor counts after the give {s0}", flush=True)
    it.check("P2 got its own suppressor (ownership rule)", s0.get("p2") == 1, f"({s0})")
    it.equip_cmd(1, "weapon", 3); it.equip_cmd(1, "item", 29)
    time.sleep(2.0)
    s1 = it.inv("item", 29)
    print(f"after P1's attach {s1}", flush=True)
    it.check("P1's suppressor used up (attached)", s1.get("p1") == 0, f"({s1})")
    it.check("P2 keeps its suppressor after P1's attach", s1.get("p2") == 1, f"({s1})")
    lost = [c.game for c in (H, G) if "P2 loses gear item 29" in log_tail(c, lp[c.game])]
    it.check("no 'P2 loses gear item 29'", not lost, f"({lost})")
    it.shot("supp_p1")
    it.equip_cmd(2, "weapon", 3); it.equip_cmd(2, "item", 29)
    time.sleep(2.0)
    s2 = it.inv("item", 29)
    print(f"after P2's attach {s2}", flush=True)
    it.check("P2's suppressor used up (attached for P2)", s2.get("p2") == 0, f"({s2})")
    it.shot("supp_p2")
    it.check("supp: no new mismatches", mm() == m0, f"({m0} -> {mm()})")


def test_boxrev():
    if not it.give(1, "item", 16, 1): return
    e = it.equip_cmd(2, "item", 16)
    print(f"P2 equipped {e}", flush=True)
    it.check("P2 wears the box", bool(e) and e.get("item") == 16, f"({e})")
    a = argparse.Namespace(lead=120, offset=150.0, partial=0.0)
    logpos = {c.game: log_size(c) for c in (H, G)}
    m0 = {c.game: c.mod.call("ls.state")["mismatches"] for c in (H, G)}
    try:
        rt.run_hold((H, G), 1, a, m0, logpos)
        it.check("P2 in a box revived P1", True)
    except Exception as ex:   # rt.Fail / rt.Setup
        it.check("P2 in a box revived P1", False, f"({type(ex).__name__}: {ex})")
    it.equip_cmd(2, "item", 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tests", default="drop,supp,boxrev")
    a = ap.parse_args()
    for t in a.tests.split(","):
        print(f"== {t}", flush=True)
        {"drop": test_drop, "supp": test_supp, "boxrev": test_boxrev}[t]()
    bad = [w for w, ok in it.RESULTS if not ok]
    print(f"{len(it.RESULTS) - len(bad)} passed, {len(bad)} failed" + (": " + "; ".join(bad) if bad else ""), flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
