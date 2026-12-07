#!/usr/bin/env python3
"""Read the player globals, move the player with a held key, and show which int32/float fields of
the player work and the state block changed. Usage: python3 -I player_probe.py [VK] [hold_ms]"""
import os
import struct
import sys
import threading
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

EP = os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")


def q(g, rva):
    return struct.unpack("<Q", bytes.fromhex(g.call("re.read", {"rva": rva, "size": 8})["hex"].replace(" ", "")))[0]


def mem(g, addr, n):
    out = b""
    for off in range(0, n, 65536):
        out += bytes.fromhex(g.call("re.readabs", {"addr": f"{addr + off:X}", "size": min(65536, n - off)})["hex"].replace(" ", ""))
    return out


def changes(a, b, label):
    rows = []
    for i in range(0, min(len(a), len(b)) - 3, 4):
        x, y = a[i:i + 4], b[i:i + 4]
        if x != y:
            xi, yi = struct.unpack("<i", x)[0], struct.unpack("<i", y)[0]
            xf, yf = struct.unpack("<f", x)[0], struct.unpack("<f", y)[0]
            rows.append(f"  {label}+0x{i:04X}: int {xi} -> {yi}   float {xf:.3f} -> {yf:.3f}")
    return rows


def main():
    vk = int(sys.argv[1], 0) if len(sys.argv) > 1 else 0x25
    hold = int(sys.argv[2]) if len(sys.argv) > 2 else 700
    with Bridge.connect(endpoint_from_file(EP), timeout_s=60) as g:
        work = q(g, "017DF780")
        body = q(g, "01552090")
        lvb = q(g, "00949340")
        status = q(g, "01552098")
        print(f"player work {work:X}  body ptr {body:X}  state block {lvb:X}  player status {status:016X}")
        for r in ("017DF8D8", "017DF8E0", "017DF8E8"):
            print(f"  [{r}] = {q(g, r):X}")
        if not work:
            print("no player actor")
            return
        w0, s0 = mem(g, work, 0x14D0), mem(g, lvb, 0x200)
        with Bridge.connect(endpoint_from_file(EP), timeout_s=60) as g2:
            t = threading.Thread(target=lambda: g2.call("win.key", {"vk": vk, "holdMs": hold}))
            t.start(); t.join()
        time.sleep(0.5)
        w1, s1 = mem(g, work, 0x14D0), mem(g, lvb, 0x200)
        print("\n".join(changes(w0, w1, "work")[:80]))
        print("\n".join(changes(s0, s1, "state")[:40]))


if __name__ == "__main__":
    main()
