#!/usr/bin/env python3
"""List live actors per level: walk the 12 lists at 0x1674DA0 (next pointer at actor+0) and print
each actor's update/die callbacks as RVAs. Usage: python3 -I actors.py [--raw]"""
import os
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

BASE = 0x140000000
LISTS, STRIDE, LEVELS = 0x1674DA0, 0x78, 12


def readabs(g, addr, n):
    return bytes.fromhex(g.call("re.readabs", {"addr": f"{addr:X}", "size": n})["hex"].replace(" ", ""))


def actors(g):
    out = []
    for lvl in range(LEVELS):
        hdr = BASE + LISTS + lvl * STRIDE
        p = struct.unpack("<Q", readabs(g, hdr, 8))[0]
        seen = 0
        while p and p != hdr and seen < 2000:
            a = readabs(g, p, 0x38)
            nxt, upd, flags = struct.unpack_from("<QQI", a, 0)
            die = struct.unpack_from("<Q", a, 0x20)[0]
            prio = struct.unpack_from("<H", a, 0x30)[0]
            out.append((lvl, p, upd - BASE if upd else 0, die - BASE if die else 0, flags, prio))
            p = nxt
            seen += 1
    return out


def main():
    with Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")), timeout_s=60) as g:
        for lvl, p, upd, die, flags, prio in actors(g):
            print(f"L{lvl:<2} {p:012X} update {upd:08X} die {die:08X} flags {flags:08X} prio {prio}")


if __name__ == "__main__":
    main()
