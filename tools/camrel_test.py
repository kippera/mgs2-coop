#!/usr/bin/env python3
"""camrel: P2's camera comes back after a trap camera whose off is a deferred timer (real session 3,
w01a: P2 left locker 95DF3B, trap 8BC638 switched P2's twin of F4F272 on, its timer off was blocked in
P2's pass, and slot 1 stayed on that shot until the area changed).

Needs a running lockstep session in w01a (the owner's 12-12 Tanker save; lobby_test.py --load). Players
are moved only with ls.place (same lockstep tick on both copies) and the guest's pad, never the warp.
Steps (as in the session): place P2 north of locker 95DF3B, steer P2 to it (p2_goto.py), press
Triangle (the door opens), walk in, press Triangle again to come out (the exit camera comes on), then
place P2 at the far side of the room
and watch slot 1's chosen camera.
PASS: after P2 leaves, slot 1's chosen camera is not F4F272 on both copies, mismatches unchanged.
With "camrel 0" (control) the old bug should show: slot 1 stays on F4F272.

Usage: python3 -I camrel_test.py [--start X Z] [--at X Z] [--stand X Z] [--far X Z] [--secs 6]"""
import argparse
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import locker_test as lt  # noqa: E402
HERE = os.path.dirname(os.path.abspath(__file__))
from bridge_client import Bridge  # noqa: E402

LOCKER = 0x95DF3B
LX, LZ = -4250, 2100        # chara #8AA572 #95DF3B ... -p -4250 0 2100 (w01a)
CAM = "F4F272"              # trap 8BC638's locker camera (eye -3795 1690 3648)


def chosen1(c):
    """Slot 1's chosen camera id (cam.slots: one "chosen" per slot, in slot order)."""
    import re
    ids = re.findall(r'"chosen": "([0-9A-F]{6})"', json.dumps(c.call("cam.slots")))
    return ids[1] if len(ids) > 1 else "?"


def p2s(c):
    s = c.call("p2.state")
    return {k: s.get(k) for k in ("camRelArms", "camRelOffs", "camRelNetOffs", "camRelCancels", "camHolds")}


def show(host, guest, tag):
    for n, c in (("host", host), ("guest", guest)):
        s = c.call("ls.state")
        print(f"  {tag} {n:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} slot cams {chosen1(c)[:160]} camrel {p2s(c)}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--start", type=float, nargs=2, default=(-3240, 4690))   # session 3: P2's approach
    ap.add_argument("--at", type=float, nargs=2, default=(-3323, 2632))      # where P2's action reached the locker
    ap.add_argument("--stand", type=float, nargs=2, default=(-3849, 2582))   # where the camera came on
    ap.add_argument("--far", type=float, nargs=2, default=(-8750, -5750))
    ap.add_argument("--secs", type=float, default=6)
    ap.add_argument("--stick", type=int, nargs=2, default=(0, 128))   # walk in: straight left on P2's screen (owner, watching)
    ap.add_argument("--frames", type=int, default=45)
    ap.add_argument("--enter", action="store_true")
    ap.add_argument("--p1at", type=float, nargs=2, default=None)   # P1 opens a locker there first (session 3: -1500 3950)
    ap.add_argument("--p1stick", type=int, nargs=2, default=(255, 128))   # P1 faces and walks into its locker: right on P1's screen (owner)   # walk into the locker before the second Triangle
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
        y = s1["p1"][1]
        ids = {LOCKER}
        lt.both(host, guest, ids)
        show(host, guest, "start")
        # As in real session 3: P2 walks to the locker from +z (facing it), presses Triangle there, then
        # stands at the spot where the camera came on. Steering with p2_goto.py (closed-loop stick).
        def goto(x, z):
            r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "p2_goto.py"), str(x), str(z)], capture_output=True, text=True, timeout=120)
            print("  goto", x, z, "->", (r.stdout.strip().splitlines() or ["?"])[-1][:160], flush=True)
        if a.p1at:   # session 3: P1 opened a locker near -1500 3950 and went in as P2 went into 95DF3B
            px, pz = a.p1at
            lt.place(host, guest, 1, px, y, pz)
            hre.call("pad.raw", {"buttons": "0", "lx": a.p1stick[0], "ly": a.p1stick[1], "frames": 12, "wait": True})   # face the locker (owner: push right)
            time.sleep(0.4)
            hre.call("pad.raw", {"buttons": f"{lt.TRIANGLE:X}", "lx": 128, "ly": 128, "frames": 8, "wait": True})   # opens 95DF3D (probe: state 202, P1 the requester)
            time.sleep(1.5)
            lt.both(host, guest, set())
        opened = False
        for sx, sz in [tuple(a.stand), (a.stand[0] - 200, a.stand[1]), (a.stand[0] + 200, a.stand[1]), (a.stand[0], a.stand[1] - 150)]:
            lt.place(host, guest, 2, sx, y, sz + 700)   # approach from +z, so P2 faces the locker (-z) as in the session
            goto(sx, sz)
            gre.call("pad.raw", {"buttons": f"{lt.TRIANGLE:X}", "frames": 8, "wait": False})
            time.sleep(1.5)
            h, g = lt.both(host, guest, ids)
            st = [e["state"] for e in g.get("lockers", {}).get("list", []) if int(e["id"]) == LOCKER]
            if st and int(str(st[0]), 16) & 0x202:   # door open (0x50001 closed, 0x50202 open in session 3)
                print(f"locker {LOCKER:06X} opened by P2 at {sx:.0f} {sz:.0f} (state {st[0]})", flush=True)
                opened = True
                break
            print(f"  not open at {sx:.0f} {sz:.0f} (state {st[0] if st else '?'})", flush=True)
        if not opened:
            print("FAIL: P2 could not open the locker")
            return 2
        # in, then out: the camera is the locker's exit camera (session 3: state 50202 when P2 came out)
        if a.enter or a.p1at:
            p1 = None
            if a.p1at:   # P1 walks into its locker at the same time (push right)
                hre.call("pad.raw", {"buttons": "0", "lx": a.p1stick[0], "ly": a.p1stick[1], "frames": a.frames, "wait": False})
            gre.call("pad.raw", {"buttons": "0", "lx": a.stick[0], "ly": a.stick[1], "frames": a.frames, "wait": False})   # walk in (screen-left here)
            time.sleep(a.frames / 60 + 1.5)
            lt.both(host, guest, ids)
        else:
            time.sleep(1.5)   # session 3: P2 stayed outside; a second Triangle at the open door gave state 50202 and the camera
        lt.both(host, guest, ids)
        gre.call("pad.raw", {"buttons": f"{lt.TRIANGLE:X}", "frames": 8, "wait": False})
        if a.p1at:
            hre.call("pad.raw", {"buttons": f"{lt.TRIANGLE:X}", "frames": 8, "wait": False})
        time.sleep(2.5)
        lt.both(host, guest, ids)
        time.sleep(2.0)   # the door opens; P2 stands in front of it (trap 8BC638's zone)
        lt.both(host, guest, ids)
        show(host, guest, "door")
        lt.shot(gre, "camrel_door_guest")
        lt.place(host, guest, 2, a.far[0], y, a.far[1])
        t0 = time.time()
        while time.time() - t0 < a.secs:
            show(host, guest, "left")
            time.sleep(1)
        lt.shot(gre, "camrel_left_guest")
        h, g = chosen1(host), chosen1(guest)
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        stuck = h == CAM or g == CAM
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
        ok = not stuck and s1["mismatches"] == mm0[0] and s2["mismatches"] == mm0[1]
        print("PASS" if ok else f"FAIL ({'slot 1 still on ' + CAM if stuck else 'mismatches rose'})")
        return 0 if ok else 3


if __name__ == "__main__":
    sys.exit(main())
