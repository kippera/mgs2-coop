#!/usr/bin/env python3
"""Radar per screen (radarscreens) and radar follows this screen's player (radarfollow), on a running
lockstep session (host = game, guest = game2, both in gameplay, e.g. after lobby_test.py --load).

Phases (default: all three in order):
  fp      the host's bot holds R1 (P1 first person, status bit 0x2: with radar type 2 the map hides),
          then the guest's bot holds R1 (P2 first person). Each time: both copies' radar flags
          (radar+0x79C; map bits 0x1000E), screenshots, mismatches.
  follow  ls.place P2 DIST units from P1 (along +x, P1's height) on the same lockstep tick on both
          copies; the host should show P2's dot (cyan, rgba 30D0D080 in memory order), the guest's map
          centred on P2 with P1's dot cyan; then the guest's bot walks P2 for 2 s (the guest's map
          scrolls). Screenshots before / after the walk.
  watch   print both copies' radar state once per second for SECS seconds (e.g. while a player gets
          into a locker by hand; --p1at X Z first places P1 there, at P1's height, on both copies).
Expect throughout: mismatches unchanged on both copies; on the guest p2Calls rising; rngKept counts
the radar marker draws whose RNG steps were put back (both copies the same).

Usage: python3 -I radar_test.py [fp|follow|watch ...] [--dist 3000] [--secs 20] [--p1at X Z] [--tag radar]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

R1 = 0x8
MAP_BITS = 0x1000E


def ep(game, name):
    return endpoint_from_file(os.path.join(bot.ROOT, game, "plugins", name))


def shot(re_, name):
    bmp = os.path.join(bot.SHOTS, name + ".bmp")
    re_.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
    os.remove(bmp)
    print("shot", bmp[:-4] + ".png", flush=True)


def row(name, c):
    s = c.call("ls.state")
    r = s.get("radar", {})
    f = int(r.get("flags", "0"), 16)
    dots = " ".join(f"{k} {'hidden' if d.get('hidden') else 'shown'} {d.get('rgba')}" for k, d in ((k, r.get(k)) for k in ("p1Dot", "p2Dot")) if d)
    print(f"{name:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | flags {r.get('flags')} map {'on' if f & MAP_BITS else 'off'} "
          f"(P1 {r.get('p1Flags')} P2 {r.get('p2Flags')}) | p2Calls {r.get('p2Calls', 0):.0f} differ {r.get('differ', 0):.0f} "
          f"kept {r.get('kept', 0):.0f} links {r.get('links', 0):.0f} drawLinks {r.get('drawLinks', 0):.0f} "
          f"sndSkipped {r.get('sndSkipped', 0):.0f} rngKept {r.get('rngKept', 0):.0f} | {dots}", flush=True)
    return s


def both(host, guest):
    return row("host", host), row("guest", guest)


def place(host, guest, who, x, y, z, lead=90):
    s1, s2 = host.call("ls.state"), guest.call("ls.state")
    tick = int(max(s1["tick"], s2["tick"])) + lead
    req = {"who": who, "x": x, "y": y, "z": z, "tick": tick}
    print(f"placing P{who} at ({x:.0f} {y:.0f} {z:.0f}) at tick {tick}:", host.call("ls.place", req), guest.call("ls.place", req))
    time.sleep(lead / 60 + 1.0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("phases", nargs="*", default=["fp", "follow", "watch"])
    ap.add_argument("--dist", type=float, default=3000)
    ap.add_argument("--secs", type=float, default=10)
    ap.add_argument("--p1at", type=float, nargs=2, default=None)
    ap.add_argument("--tag", default="radar")
    a = ap.parse_args()
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as gre, \
            Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest:
        s1, s2 = both(host, guest)
        if not (s1.get("active") and s2.get("active")):
            print("lockstep is not running on both copies")
            return 1
        if not s1.get("radar", {}).get("hooked"):
            print("radar hooks not installed (see the log line 'radar: update ...')")
        mm0 = (s1["mismatches"], s2["mismatches"])
        for ph in a.phases:
            print("==", ph, flush=True)
            if ph == "fp":
                for who, re_ in ((1, hre), (2, gre)):
                    re_.call("pad.raw", {"buttons": f"{R1:x}", "frames": 150, "wait": False})   # R1 held: first person
                    time.sleep(1.2)
                    both(host, guest)
                    shot(hre, f"{a.tag}_fp{who}_host")
                    shot(gre, f"{a.tag}_fp{who}_guest")
                    time.sleep(2.0)   # R1 released, map back (its sound plays on that screen only)
                    both(host, guest)
            elif ph == "follow":
                p1 = s1["p1"]
                place(host, guest, 2, p1[0] + a.dist, p1[1], p1[2])
                both(host, guest)
                shot(hre, f"{a.tag}_follow_host")
                shot(gre, f"{a.tag}_follow_guest")
                gre.call("pad.raw", {"buttons": "0", "lx": 128, "ly": 0, "frames": 120, "wait": False})   # P2 walks
                time.sleep(2.5)
                both(host, guest)
                shot(hre, f"{a.tag}_walk_host")
                shot(gre, f"{a.tag}_walk_guest")
            elif ph == "watch":
                if a.p1at:
                    p1 = host.call("ls.state")["p1"]
                    place(host, guest, 1, a.p1at[0], p1[1], a.p1at[1])
                t0 = time.time()
                while time.time() - t0 < a.secs:
                    both(host, guest)
                    time.sleep(1)
                shot(hre, f"{a.tag}_watch_host")
                shot(gre, f"{a.tag}_watch_guest")
        s1, s2 = host.call("ls.state"), guest.call("ls.state")
        print(f"mismatches host {mm0[0]:.0f} -> {s1['mismatches']:.0f}, guest {mm0[1]:.0f} -> {s2['mismatches']:.0f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
