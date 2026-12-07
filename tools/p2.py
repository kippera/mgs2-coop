#!/usr/bin/env python3
"""Client for mgs2coop.asi's P2 experiment.
  p2.py spawn [--name player2] [--at X Y Z] [--diag N]
  p2.py state
  p2.py pad [BUTTONS] [--lx N --ly N] [--frames N]
  p2.py diagp1 [N]
Run with: python3 -I p2.py ..."""
import argparse
import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402


def connect():
    return Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_endpoint.json"), wait_s=90),
                          wait_s=60, timeout_s=30)


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("spawn"); p.add_argument("--name", default="player2"); p.add_argument("--at", nargs=3, type=float); p.add_argument("--diag", type=int, default=2)
    sp.add_parser("state"); sp.add_parser("net")
    p = sp.add_parser("pad"); p.add_argument("buttons", nargs="?", default="0"); p.add_argument("--lx", type=int, default=128)
    p.add_argument("--ly", type=int, default=128); p.add_argument("--frames", type=int, default=30)
    p = sp.add_parser("poke"); p.add_argument("off"); p.add_argument("u32")
    p = sp.add_parser("view"); p.add_argument("mode", type=int)
    p = sp.add_parser("shared"); p.add_argument("ticks", nargs="?", type=int, default=8)
    p = sp.add_parser("camwrap"); p.add_argument("level", type=int); p.add_argument("upd", nargs="?", default="0")
    sp.add_parser("camlist")
    p = sp.add_parser("w32"); p.add_argument("rva"); p.add_argument("u32")
    p = sp.add_parser("diagp1"); p.add_argument("n", nargs="?", type=int, default=1)
    a = ap.parse_args()
    with connect() as g:
        if a.cmd == "spawn":
            args = {"name": a.name, "diagUpdates": a.diag}
            if a.at:
                args.update(x=a.at[0], y=a.at[1], z=a.at[2])
            print(g.call("p2.spawn", args))
        elif a.cmd == "net":
            print(g.call("net.state"))
        elif a.cmd == "state":
            print(g.call("p2.state"))
        elif a.cmd == "pad":
            print(g.call("p2.pad", {"buttons": a.buttons, "lx": a.lx, "ly": a.ly, "frames": a.frames}))
        elif a.cmd == "poke":
            print(g.call("p2.poke", {"off": a.off, "u32": a.u32}))
        elif a.cmd == "view":
            print(g.call("p2.view", {"mode": a.mode}))
        elif a.cmd == "shared":
            print(g.call("diag.shared", {"ticks": a.ticks}))
        elif a.cmd == "camwrap":
            print(g.call("cam.wrap", {"level": a.level, "upd": a.upd}))
        elif a.cmd == "camlist":
            for x in g.call("cam.list"): print(x)
        elif a.cmd == "w32":
            print(g.call("mem.w32", {"rva": a.rva, "u32": a.u32}))
        elif a.cmd == "diagp1":
            print(g.call("diag.p1update", {"count": a.n}))


if __name__ == "__main__":
    main()
