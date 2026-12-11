#!/usr/bin/env python3
"""Guards see the nearer player (guardnear) and run to P2 in an alert (guardsquad), on a running
lockstep session (host = game, guest = game2, both in gameplay, e.g. after lobby_test.py --load).

Lists the level-6 guards on the host (the nine update types of coop.cpp kGuardTypes), picks one,
places WHO (default P2) DIST units from it with ls.place on the same lockstep tick on both copies,
then prints both copies' ls.state "guards" counters, the status words (bit 46 = spotted), the alert
phase, the squad record and the mismatch count once per second.

Usage: python3 -I guard_near_test.py [--list] [--type 456FC0] [--index 0] [--who 2] [--dist 1500]
                                     [--angle 0] [--lead 120] [--secs 20]
  --angle: degrees, rotating the direction guard -> other player (0 = between the guard and the other
  player, 180 = behind the guard). The guard's facing is not read: try a few angles."""
import argparse
import math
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
SPOTTED = 0x400000000000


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


def fmt_pos(v):
    return "(" + " ".join(f"{x:.0f}" for x in v) + ")" if v else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--type", default="")
    ap.add_argument("--index", type=int, default=0)
    ap.add_argument("--who", type=int, default=2)
    ap.add_argument("--dist", type=float, default=1500)
    ap.add_argument("--angle", type=float, default=0)
    ap.add_argument("--lead", type=int, default=120)
    ap.add_argument("--secs", type=float, default=20)
    a = ap.parse_args()
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest:
        gl = guards(hre)
        for rva, p, pos in gl:
            print(f"guard {rva:06X} at {p:012X} pos {fmt_pos(pos)}")
        if a.list or not gl:
            if not gl:
                print("no level-6 guards of the nine types in this area")
            return
        pick = [g for g in gl if not a.type or g[0] == int(a.type, 16)]
        if a.index >= len(pick):
            print("no such guard")
            return
        rva, gp, gpos = pick[a.index]
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        if not (s1.get("active") and s2.get("active")):
            print("lockstep is not running on both copies")
            return
        other = s1["p1"] if a.who == 2 else s1["p2"]
        dx, dz = other[0] - gpos[0], other[2] - gpos[2]
        base = math.atan2(dz, dx) if (dx or dz) else 0.0
        ang = base + math.radians(a.angle)
        x, y, z = gpos[0] + a.dist * math.cos(ang), gpos[1], gpos[2] + a.dist * math.sin(ang)
        tick = int(max(s1["tick"], s2["tick"])) + a.lead
        req = {"who": a.who, "x": x, "y": y, "z": z, "tick": tick}
        print(f"placing P{a.who} at {fmt_pos((x, y, z))} ({a.dist:.0f} from guard {rva:06X}; the other player is "
              f"{math.hypot(dx, dz):.0f} away) at tick {tick}")
        print("host", host.call("ls.place", req), "guest", guest.call("ls.place", req))
        mm0 = (s1["mismatches"], s2["mismatches"])
        t0 = time.time()
        idx = list(GUARDS).index(rva)
        last = None
        while time.time() - t0 < a.secs:
            time.sleep(1)
            row = []
            for name, c in (("host", host), ("guest", guest)):
                s = c.call("ls.state")
                g = s["guards"]
                t = g["types"][idx]
                row.append(g)
                print(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | {t['update']} calls {t['calls']:.0f} p2 {t['p2']:.0f} "
                      f"squad {t['squad']:.0f} | all {g['calls']:.0f}/{g['p2']:.0f} | alert {g.get('alertPhase', -1):.0f} "
                      f"| st P1 {g['p1Status']} P2 {g['p2Status']} | rec {g['squadOn']} upd {g['squadUpdates']:.0f} "
                      f"swaps {g['squadSwaps']:.0f} P1 {fmt_pos(g.get('squadP1Pos'))} P2 {fmt_pos(g.get('squadP2Pos'))} "
                      f"| p1 {fmt_pos(s['p1'])} p2 {fmt_pos(s['p2'])}")
            w30 = struct.unpack("<3f", readabs(hre, gp + GUARDS[rva] + 0x30, 12))
            print(f"      guard pos {fmt_pos(struct.unpack('<3f', readabs(hre, gp + 0x60, 12)))} W+0x30 {fmt_pos(w30)}")
            last = row
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
        if last:
            g = last[0]
            p1s, p2s = int(g["p1Status"], 16), int(g["p2Status"], 16)
            print(f"spotted bit: P1 {'set' if p1s & SPOTTED else 'clear'}, P2 {'set' if p2s & SPOTTED else 'clear'} (host)")


if __name__ == "__main__":
    main()
