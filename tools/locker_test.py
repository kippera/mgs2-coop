#!/usr/bin/env python3
"""P2 uses lockers (p2lockers), on a running lockstep session (host = game, guest = game2, both in
gameplay; the owner's w14a save: lobby_test.py --load --up 1). Players are moved only with ls.place
(the same lockstep tick on both copies) and the bots' pads, never the test warp.

Phases (default: find act in watch):
  find    ls.place P2 at points around the locker (--locker N, w14a: 0..2) until P2's pass forwards a
          locker action message (ls.state lockers.msgs rises on both copies): P2 stands in the
          locker's trap zone. Prints the spot (reuse it with --at X Z to skip the search).
  act     the guest's bot presses the action button (Triangle) for P2: the door should open
          (locker state bit 2) with P2 as the requester.
  in      the guest's bot pushes the stick (--stick LX LY, camera-relative: find it by trial) for
          --frames frames: P2 walks in and leans on the back wall; expect state 0x20200 set, occupant
          = P2's control name, P2's status 0x80, P1's not.
  out     the guest's bot presses the action button again: P2 leaves.
  p1      the same for P1 at another locker (--p1locker N, --p1at X Z, --p1stick LX LY) with the
          host's bot, on the same ticks as P2's (both players in lockers in the same second).
  watch   print both copies' locker state once per second for --secs seconds.
Expect throughout: mismatches unchanged on both copies; lockers.msgDrops may rise (other mesg
in P2's pass, dropped as before).

Usage: python3 -I locker_test.py [find|act|in|out|p1|watch ...] [--locker 0] [--at X Z] [--y Y]
       [--stick 128 0] [--frames 90] [--secs 10] [--tag locker]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

TRIANGLE = 0x10
# w14a (proc DE7054 / CALLPROC F19AA7): locker id, model position x z (floor y 0)
W14A = [(25863538, -50000, -42875), (42640754, -49000, -42875), (59417970, -48000, -42875)]
AROUND = [(0, 700), (0, -700), (700, 0), (-700, 0), (0, 1000), (0, -1000), (0, 400), (0, -400)]


def ep(game, name):
    return endpoint_from_file(os.path.join(bot.ROOT, game, "plugins", name))


def shot(re_, name):
    bmp = os.path.join(bot.SHOTS, name + ".bmp")
    re_.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
    os.remove(bmp)
    print("shot", bmp[:-4] + ".png", flush=True)


def row(name, c, ids):
    s = c.call("ls.state")
    lk = s.get("lockers", {})
    g = s.get("guards", {})
    st1, st2 = int(g.get("p1Status", "0"), 16), int(g.get("p2Status", "0"), 16)
    ls = " ".join(f"{e['id']:.0f}:{e['state']}/{e['occupant']}" for e in lk.get("list", []) if not ids or int(e["id"]) in ids)
    print(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | msgs {lk.get('msgs', 0):.0f} drops {lk.get('msgDrops', 0):.0f} "
          f"checks {lk.get('p2Checks', 0):.0f} hides {lk.get('p2Hides', 0):.0f} occ {lk.get('p2Occupants', 0):.0f} | "
          f"P1 {lk.get('p1Name')} in {lk.get('p1Locker', -1):.0f} st80 {st1 >> 7 & 1} | P2 {lk.get('p2Name')} in {lk.get('p2Locker', -1):.0f} "
          f"st80 {st2 >> 7 & 1} | {ls}", flush=True)
    return s


def both(host, guest, ids=()):
    return row("host", host, ids), row("guest", guest, ids)


def place(host, guest, who, x, y, z, lead=90):
    s1, s2 = host.call("ls.state"), guest.call("ls.state")
    tick = int(max(s1["tick"], s2["tick"])) + lead
    req = {"who": who, "x": x, "y": y, "z": z, "tick": tick}
    print(f"placing P{who} at ({x:.0f} {y:.0f} {z:.0f}) at tick {tick}:", host.call("ls.place", req), guest.call("ls.place", req))
    time.sleep(lead / 60 + 1.0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("phases", nargs="*", default=["find", "act", "in", "watch"])
    ap.add_argument("--locker", type=int, default=0)
    ap.add_argument("--at", type=float, nargs=2, default=None)
    ap.add_argument("--y", type=float, default=None)
    ap.add_argument("--stick", type=int, nargs=2, default=[128, 0])
    ap.add_argument("--frames", type=int, default=90)
    ap.add_argument("--p1locker", type=int, default=2)
    ap.add_argument("--p1at", type=float, nargs=2, default=None)
    ap.add_argument("--p1stick", type=int, nargs=2, default=[128, 0])
    ap.add_argument("--secs", type=float, default=10)
    ap.add_argument("--tag", default="locker")
    a = ap.parse_args()
    lid, lx, lz = W14A[a.locker]
    ids = {lid, W14A[a.p1locker][0]}
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as gre, \
            Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest:
        s1, s2 = both(host, guest, ids)
        if not (s1.get("active") and s2.get("active")):
            print("lockstep is not running on both copies")
            return 1
        if not s1.get("lockers", {}).get("hook") or not s1.get("lockers", {}).get("closeHook"):
            print("locker hooks not installed (see the log lines 'p2lockers: ...')")
        y = a.y if a.y is not None else s1["p1"][1]
        mm0 = (s1["mismatches"], s2["mismatches"])
        at = a.at
        for ph in a.phases:
            print("==", ph, flush=True)
            if ph == "find":
                if at:
                    place(host, guest, 2, at[0], y, at[1])
                    both(host, guest, ids)
                    continue
                for dx, dz in AROUND:
                    m0 = guest.call("ls.state")["lockers"]["msgs"]
                    place(host, guest, 2, lx + dx, y, lz + dz)
                    time.sleep(0.5)
                    h, g = both(host, guest, ids)
                    if g["lockers"]["msgs"] > m0:
                        at = (lx + dx, lz + dz)
                        print(f"P2 is in locker {lid}'s trap zone at {at[0]:.0f} {at[1]:.0f} (--at {at[0]:.0f} {at[1]:.0f})")
                        break
                else:
                    print("no locker message for P2 at any point tried (check the log for 'P2 pass block 3......')")
                shot(gre, f"{a.tag}_find_guest")
            elif ph in ("act", "out"):
                gre.call("pad.raw", {"buttons": f"{TRIANGLE:X}", "frames": 8, "wait": False})
                time.sleep(1.5)
                both(host, guest, ids)
                shot(gre, f"{a.tag}_{ph}_guest")
            elif ph == "in":
                gre.call("pad.raw", {"buttons": "0", "lx": a.stick[0], "ly": a.stick[1], "frames": a.frames, "wait": False})
                time.sleep(a.frames / 60 + 1.0)
                both(host, guest, ids)
                shot(hre, f"{a.tag}_in_host")
                shot(gre, f"{a.tag}_in_guest")
            elif ph == "p1":
                pid, px, pz = W14A[a.p1locker]
                p1at = a.p1at or (px, pz + 700)
                place(host, guest, 1, p1at[0], y, p1at[1])
                for re_ in (hre, gre):   # both players act and walk in on the same wall-clock second
                    re_.call("pad.raw", {"buttons": f"{TRIANGLE:X}", "frames": 8, "wait": False})
                time.sleep(1.5)
                hre.call("pad.raw", {"buttons": "0", "lx": a.p1stick[0], "ly": a.p1stick[1], "frames": a.frames, "wait": False})
                gre.call("pad.raw", {"buttons": "0", "lx": a.stick[0], "ly": a.stick[1], "frames": a.frames, "wait": False})
                time.sleep(a.frames / 60 + 1.0)
                both(host, guest, ids)
                shot(hre, f"{a.tag}_p1_host")
                shot(gre, f"{a.tag}_p1_guest")
            elif ph == "watch":
                t0 = time.time()
                while time.time() - t0 < a.secs:
                    both(host, guest, ids)
                    time.sleep(1)
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
