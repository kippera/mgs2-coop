#!/usr/bin/env python3
"""fpvarms: P2's first-person arms come from P2's look model (drawing only, the guest's own setting).
Needs a running lockstep session in gameplay with a P2 look (e.g. lobby_test.py --load --up 1 --p2look gtk).
P2 gets the USP (weapon 2) and equips it, then the guest's bot holds R1 (first person) and R1+Square
(aim); for each fpvarms mode the guest's screen is shot: 0 stock arms, 1 look arms (fit on / off),
3 the body's own arms in its own pose, 4 the body with every object hidden (probe).
PASS: diag.fpvarms reports "on" while R1 is held in modes 1/3/4, the host's mismatches and the
guest's are unchanged (drawing only). The pictures are for a person to look at.
Usage: python3 -I fpvarms_test.py [--tag fpvarms] [--modes 0 1 1nofit 3 4]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import locker_test as lt  # noqa: E402
from bridge_client import Bridge  # noqa: E402

R1, SQUARE = 0x8, 0x80


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", default="fpvarms")
    ap.add_argument("--modes", nargs="*", default=["0", "1", "1nofit", "3", "4"])
    ap.add_argument("--hold", type=int, default=150)
    ap.add_argument("--weapon", type=int, default=1)   # M9
    ap.add_argument("--force", action="store_true")
    a = ap.parse_args()
    with Bridge.connect(lt.ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(lt.ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as gre, \
            Bridge.connect(lt.ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(lt.ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest:
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        if not (s1.get("active") and s2.get("active")):
            print("lockstep is not running on both copies")
            return 1
        mm0 = (s1["mismatches"], s2["mismatches"])
        t = int(max(s1["tick"], s2["tick"])) + 60
        for c in (host, guest):
            c.call("ls.give", {"who": 2, "kind": "weapon", "id": a.weapon, "count": 30, "tick": t})
        time.sleep(1.5)
        t = int(max(host.call("ls.state")["tick"], guest.call("ls.state")["tick"])) + 60
        rep = [c.call("ls.equip", {"who": 2, "kind": "weapon", "id": a.weapon, "tick": t, "force": 1 if a.force else 0}) for c in (host, guest)]
        print("equip:", rep, flush=True)
        time.sleep(2.0)
        ok = True
        for m in a.modes:
            # tokens: 0 / 1 / 3 / 4, 1nofit, 1s<percent> (arm size), "stock" (mode 1, proper-set looks keep the stock arms)
            fit, scale, allx = True, 0.9, True
            if m == "1nofit": mode, fit = 1, False
            elif m.startswith("1s"): mode, scale = 1, int(m[2:]) / 100
            elif m == "stock": mode, allx = 1, False
            else: mode = int(m)
            print("==", m, guest.call("diag.fpvarms", {"mode": mode, "fit": fit, "scale": scale, "all": allx}), flush=True)
            gre.call("pad.raw", {"buttons": f"{R1:X}", "lx": 128, "ly": 128, "frames": 40, "wait": True})   # first person first
            gre.call("pad.raw", {"buttons": f"{R1 | SQUARE:X}", "lx": 128, "ly": 128, "frames": a.hold, "wait": False})   # then aim (Square held in first person)
            time.sleep(1.5)
            st = guest.call("diag.fpvarms")
            print("  aim:", st, flush=True)
            lt.shot(gre, f"{a.tag}_{m}_aim")
            if mode in (1, 3, 4) and st.get("state") != "on":
                ok = False
                print(f"  FAIL: mode {m} not on while aiming", flush=True)
            time.sleep(a.hold / 60)
        lt.shot(hre, f"{a.tag}_host")
        guest.call("diag.fpvarms", {"mode": 1, "fit": True, "scale": 0.9, "all": False})
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
        ok = ok and s1["mismatches"] == mm0[0] and s2["mismatches"] == mm0[1]
        print("PASS" if ok else "FAIL")
        return 0 if ok else 3


if __name__ == "__main__":
    sys.exit(main())
