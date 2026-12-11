#!/usr/bin/env python3
"""Hold-up watch (guardview / guardhold) on a running lockstep session (host = game, guest = game2,
both in gameplay). Prints once per second, for both copies, the ls.state "guards" hold-up counters
(holdStarts / holdEnds / holdHandovers / holdKept / holdAimPicks / holdOwners / nested), the
mismatch count and P2-targeted updates, plus one guard's hold-up fields read from the host
(W+0x334 action mask, 0x200 = held; W+0x3F4 mode; W+0x3F8 sub-state; W+0x400 timer; W+0x410 flags,
0x20 = seen unaimed; W+0x214 / W+0x218 distance and heading to its target; W+0x21A sight level).
At the end it compares the "guards: hold ..." log lines of the two copies (they must match).

Optionally a bot holds Square (aim with the equipped gun) on the host (P1) or guest (P2) pad for
the whole run; the player must already face the guards and have a gun equipped.

Usage: python3 -I holdup_watch.py [--secs 60] [--type 456FC0] [--index N] [--aim host|guest]
                                  [--logs-only]
  Without --type / --index the guard nearest P1 is watched."""
import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

BASE = 0x140000000
LISTS, STRIDE = 0x1674DA0, 0x78
GUARDS = {0x138AF0: 0x2B70, 0x1751A0: 0x27C0, 0x177450: 0x1BA0, 0x456FC0: 0x3560, 0x45A700: 0x3560,
          0x45F730: 0x3560, 0x460740: 0x3560, 0x4659C0: 0x3560, 0x46A540: 0x3560}
KEYS = ("holdStarts", "holdEnds", "holdHandovers", "holdKept", "holdAimPicks", "holdOwners", "nested")


def ep(game, name):
    return endpoint_from_file(os.path.join(bot.ROOT, game, "plugins", name))


def readabs(re_, addr, n):
    return bytes.fromhex(re_.call("re.readabs", {"addr": f"{addr:X}", "size": n})["hex"].replace(" ", ""))


def guards(re_):
    out = []
    hdr = BASE + LISTS + 6 * STRIDE
    p = struct.unpack("<Q", readabs(re_, hdr, 8))[0]
    seen = 0
    while p and p != hdr and seen < 2000:
        a = readabs(re_, p, 0x70)
        nxt, upd = struct.unpack_from("<QQ", a, 0)
        rva = upd - BASE if upd else 0
        if rva in GUARDS:
            out.append((rva, p, struct.unpack_from("<3f", a, 0x60)))
        p = nxt
        seen += 1
    return out


def hold_fields(re_, rva, actor):
    w = actor + GUARDS[rva]
    b = readabs(re_, w + 0x214, 0x210)   # W+0x214 .. W+0x424
    g = lambda off, fmt: struct.unpack_from(fmt, b, off - 0x214)[0]  # noqa: E731
    return (f"mask {g(0x334, '<I'):X} mode {g(0x3F4, '<i')} sub {g(0x3F8, '<i')} t {g(0x400, '<i')} "
            f"f410 {g(0x410, '<I'):X} dist {g(0x214, '<i')} head {g(0x218, '<h') & 0xFFF:03X} sight {g(0x21A, '<h')}")


def hold_lines(copy):
    try:
        txt = open(os.path.join(bot.ROOT, copy, "plugins", "mgs2coop.log"), errors="replace").read()
    except OSError:
        return None
    return [ln[ln.index("guards: hold "):] for ln in txt.splitlines() if "guards: hold " in ln]


def compare_logs():
    h, g = hold_lines("game"), hold_lines("game2")
    if h is None or g is None:
        print("hold log lines: a log is missing")
        return
    print(f"hold log lines: host {len(h)}, guest {len(g)}")
    for i in range(max(len(h), len(g))):
        a = h[i] if i < len(h) else "-"
        b = g[i] if i < len(g) else "-"
        if a != b:
            print(f"  first difference at line {i}:\n    host  {a}\n    guest {b}")
            return
    for ln in h[-10:]:
        print("  " + ln)
    print("  host and guest match")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--secs", type=float, default=60)
    ap.add_argument("--type", default="")
    ap.add_argument("--index", type=int, default=-1)
    ap.add_argument("--aim", choices=("host", "guest"), default=None)
    ap.add_argument("--logs-only", action="store_true")
    a = ap.parse_args()
    if a.logs_only:
        compare_logs()
        return
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as gre, \
            Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest:
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        if not (s1.get("active") and s2.get("active")):
            print("lockstep is not running on both copies")
            return
        for name, s in (("host", s1), ("guest", s2)):
            g = s["guards"]
            print(f"{name}: guardnear {g['near']} guardsquad {g['squad']} guardview {g.get('view')} guardhold {g.get('hold')}")
        gl = guards(hre)
        if not gl:
            print("no level-6 guards of the nine types in this area")
            return
        p1 = s1["p1"]
        pick = [x for x in gl if not a.type or x[0] == int(a.type, 16)]
        if not pick:
            print("no guard of that type")
            return
        if a.index >= 0:
            if a.index >= len(pick):
                print("no such guard")
                return
            rva, gp, gpos = pick[a.index]
        else:
            rva, gp, gpos = min(pick, key=lambda x: sum((x[2][k] - p1[k]) ** 2 for k in range(3)))
        print(f"watching guard {rva:06X} at {gp:012X} pos ({gpos[0]:.0f} {gpos[1]:.0f} {gpos[2]:.0f})")
        mm0 = (s1["mismatches"], s2["mismatches"])
        aim = hre if a.aim == "host" else gre if a.aim == "guest" else None
        t0 = time.time()
        while time.time() - t0 < a.secs:
            if aim:
                aim.call("pad.raw", {"buttons": "80", "frames": 75, "wait": False})   # Square held: aim
            time.sleep(1)
            for name, c in (("host", host), ("guest", guest)):
                s = c.call("ls.state")
                g = s["guards"]
                cnt = " ".join(f"{k[4:] if k.startswith('hold') else k} {g.get(k, 0):.0f}" for k in KEYS)
                print(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | p2 {g['p2']:.0f}/{g['calls']:.0f} | {cnt}")
            print(f"      guard {hold_fields(hre, rva, gp)}")
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
    compare_logs()


if __name__ == "__main__":
    main()
