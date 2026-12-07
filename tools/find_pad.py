#!/usr/bin/env python3
"""Find where held keys land in .data: snapshots without input (noise), then a snapshot while a
key is held; report dwords that changed only during the hold.
Usage: python3 -I find_pad.py [VK ...]   (default: RETURN)"""
import os
import sys
import threading
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

EP = os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")


def conn():
    return Bridge.connect(endpoint_from_file(EP), timeout_s=60)


def changed(g, a, b):
    r = g.call("re.diff", {"a": a, "b": b, "max": 200000})
    return {c["rva"]: (c["a"], c["b"]) for c in r["changes"]}


def main():
    vks = [int(v, 0) for v in sys.argv[1:]] or [0x0D]
    with conn() as g:
        noise = set()
        g.call("re.snap", {"name": "n0"})
        for i in range(4):
            time.sleep(0.25)
            g.call("re.snap", {"name": f"n{i + 1}"})
            noise |= set(changed(g, "n0", f"n{i + 1}"))
        for vk in vks:
            g.call("re.snap", {"name": "base"})
            with conn() as g2:
                t = threading.Thread(target=lambda: g2.call("win.key", {"vk": vk, "holdMs": 1200}))
                t.start()
                time.sleep(0.6)
                g.call("re.snap", {"name": "held"})
                t.join()
            time.sleep(0.6)
            g.call("re.snap", {"name": "after"})
            held = changed(g, "base", "held")
            after = changed(g, "held", "after")
            hits = [(r, v) for r, v in sorted(held.items()) if r not in noise and r in after]
            print(f"vk 0x{vk:02X}: {len(held)} changed while held, {len(hits)} changed back after release and are not noise")
            for r, (a, b) in hits[:40]:
                print(f"  {r}  {a} -> {b} -> {after[r][1]}")


if __name__ == "__main__":
    main()
