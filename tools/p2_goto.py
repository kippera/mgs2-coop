#!/usr/bin/env python3
"""Steer a player (P2 by default, via the guest's bot) to a world x/z with closed-loop stick
control (two short probes learn how the stick maps to x/z under the current camera), while
printing the state/count of a door actor (L6, update 0x5C4B50) by name.
Usage: python3 -I p2_goto.py X Z [--door NAME] [--p1] [--steps N] [--back]
--back: after reaching the target, walk back to the start (checks the door closes)."""
import argparse
import os
import struct
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402
BASE = 0x140000000


def ep(game, name):
    return endpoint_from_file(os.path.join(ROOT, game, "plugins", name))


class Game:
    def __init__(self, re, mod):
        self.re, self.mod = re, mod

    def rd(self, rva, n):
        return bytes.fromhex(self.re.call("re.read", {"rva": f"{rva:08X}", "size": n})["hex"].replace(" ", ""))

    def ra(self, a, n):
        return bytes.fromhex(self.re.call("re.readabs", {"addr": f"{a:X}", "size": n})["hex"].replace(" ", ""))

    def door(self, name):
        p = struct.unpack("<Q", self.rd(0x1674DA0 + 6 * 0x78, 8))[0]
        while p:
            b = self.ra(p, 0xD0)
            if struct.unpack("<Q", b[8:16])[0] == BASE + 0x5C4B50 and (struct.unpack("<I", b[0xB8:0xBC])[0] & 0xFFFFFF) == name:
                return struct.unpack("<i", b[0xBC:0xC0])[0], struct.unpack("<i", b[0xC8:0xCC])[0], round(struct.unpack("<f", b[0xCC:0xD0])[0])
            p = struct.unpack("<Q", b[0:8])[0]
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("x", type=float); ap.add_argument("z", type=float)
    ap.add_argument("--door", default=""); ap.add_argument("--p1", action="store_true")
    ap.add_argument("--steps", type=int, default=40); ap.add_argument("--back", action="store_true")
    a = ap.parse_args()
    door = int(a.door, 16) if a.door else None
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as rh, \
         Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as rg, \
         Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as mh, \
         Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as mg:
        drv = rh if a.p1 else rg
        who = "p1" if a.p1 else "p2"
        host, guest = Game(rh, mh), Game(rg, mg)

        def pos():
            p = mh.call("ls.state")[who]
            return p[0], p[2]

        def push(lx, ly, f):
            drv.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": f, "wait": False})
            time.sleep(f / 60 + 0.3)

        def report(tag):
            d = (host.door(door), guest.door(door)) if door else None
            st = mh.call("ls.state")
            print(f"{tag}: {who} {[round(v) for v in st[who]]} door {d} mismatches {st['mismatches']}", flush=True)

        def goto(tx, tz):
            for step in range(a.steps):
                x, z = pos()
                if (tx - x) ** 2 + (tz - z) ** 2 < 250 ** 2:
                    return True
                a0 = pos(); push(255, 128, 10); b0 = pos(); push(128, 0, 10); c0 = pos()
                rx, rz = b0[0] - a0[0], b0[1] - a0[1]
                ux, uz = c0[0] - b0[0], c0[1] - b0[1]
                x, z = c0
                dx, dz = tx - x, tz - z
                det = rx * uz - rz * ux
                if abs(det) < 1e-3:
                    push(128, 0, 20)
                    continue
                s1 = (dx * uz - dz * ux) / det
                s2 = (rx * dz - rz * dx) / det
                n = max(abs(s1), abs(s2), 1e-6)
                lx, ly = int(128 + 127 * s1 / n), int(128 - 127 * s2 / n)
                dist = ((dx * dx + dz * dz) ** 0.5)
                push(max(0, min(255, lx)), max(0, min(255, ly)), int(min(45, max(8, dist / 60))))
                report(f"step {step}")
            return False

        start = pos()
        report("start")
        ok = goto(a.x, a.z)
        time.sleep(1.5)
        report("at target" if ok else "gave up")
        if a.back:
            goto(*start)
            time.sleep(2.0)
            report("back")
    return 0


if __name__ == "__main__":
    sys.exit(main())
