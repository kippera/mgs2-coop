#!/usr/bin/env python3
"""After the Strut A stairs cutscene (w12b, P1 has control again; run after plant_stairs_route.py):
place both players inside the exit trap F2C63A (the door to the Strut A-F bridge, w23a) on the same
lockstep tick on both copies, let the exit gate run the exit, then in w23a place P2 in front of the
Cypher (chara #9B3FD5, update 0x3AADF0) and watch whether it notices P2.
Needs the place_player fix (ls.place recomputes the collision map); in w12b the door and the stairs
spot are both in map 0, so the first half also works without it.

What is read (host and guest, compared):
  ls.state: area, tick, active, p1/p2, p1FreeTicks, exitPending/exitWaits/exitRuns/exitP2Waiting,
            mismatches, guards.alertPhase (state block +0x11A), guards.p1Status/p2Status (bit 46 spotted)
  memory:   [[0x949330]+0xA7D] (the w12b exits' "armed" flag $HV0+A7D, INFERRED one byte);
            Cypher actor (actor lists 0x1674DA0, update == 0x3AADF0): position = its control at
            actor+0x130 (the update calls 0x730D0 on it), cone = actor+0x1160, cone flags actor+0x11AC
            (rewritten each update by 0x3A6910: 0x1 sees "the player" = P1's 0x16E9B00 in the cone with a
            clear ray, 0x40 the same but the ray blocked in a flagged area, 0x2 / 0x80 other targets,
            0x80000000 a Nikita missile), actor+0x11C8 == 1 skips the vision block (0x3AAE4B).
Usage: python3 -I plant_cypher_route.py [--y 1075] [--lead 60] [--secs 20] [--control]
  --control: afterwards place P1 on P2's spot too (positive check that the spot is in view: bit 0x1 and
             the alert should follow; this starts an alert)."""
import argparse
import os
import struct
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import bot  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

BASE = 0x140000000
LISTS, STRIDE, LEVELS = 0x1674DA0, 0x78, 12
CYPHER_UPD = 0x3AADF0
EXIT = "F2C63A"


def ep(game, name):
    return endpoint_from_file(os.path.join(bot.ROOT, game, "plugins", name))


def readabs(re_, addr, n):
    return bytes.fromhex(re_.call("re.readabs", {"addr": f"{addr:X}", "size": n})["hex"].replace(" ", ""))


def q(re_, addr):
    return struct.unpack("<Q", readabs(re_, addr, 8))[0]


def a7d(re_):
    hv = q(re_, BASE + 0x949330)
    return readabs(re_, hv + 0xA7D, 1)[0] if hv else None


def cyphers(re_):
    out = []
    for lvl in range(LEVELS):
        hdr = BASE + LISTS + lvl * STRIDE
        p, seen = q(re_, hdr), 0
        while p and p != hdr and seen < 2000:
            nxt, upd = struct.unpack("<QQ", readabs(re_, p, 16))
            if upd and upd - BASE == CYPHER_UPD:
                out.append(p)
            p, seen = nxt, seen + 1
    return out


def cypher_row(re_, p):
    pos = struct.unpack("<3f", readabs(re_, p + 0x130, 12))
    flags, = struct.unpack("<I", readabs(re_, p + 0x11AC, 4))
    off, = struct.unpack("<i", readabs(re_, p + 0x11C8, 4))
    return pos, flags, off


def fp(v):
    return "(" + " ".join(f"{x:.0f}" for x in v) + ")" if v else "-"


def both(host, guest):
    return host.call("ls.state"), guest.call("ls.state")


def place(host, guest, who, xyz, tick):
    req = {"who": who, "x": xyz[0], "y": xyz[1], "z": xyz[2], "tick": tick}
    print(f"  ls.place P{who} {fp(xyz)} tick {tick}: host {host.call('ls.place', req)} guest {guest.call('ls.place', req)}", flush=True)


def wait_free(host, guest, area, secs):
    t0 = time.time()
    while time.time() - t0 < secs:
        s1, s2 = both(host, guest)
        if (s1.get("area") == area and s2.get("area") == area and s1["active"] and s2["active"]
                and s1.get("p1FreeTicks", 0) >= 20 and s1.get("p2") and not s1.get("sceneHeld")):
            return s1, s2
        time.sleep(0.5)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--y", type=float, default=1075, help="standing height above a floor at 0 (live samples: floor + 1072..1099)")
    ap.add_argument("--lead", type=int, default=60)
    ap.add_argument("--secs", type=float, default=20)
    ap.add_argument("--control", action="store_true")
    a = ap.parse_args()
    with Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as host, \
            Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as guest, \
            Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as hre, \
            Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as gre:
        # 1. w12b after the stairs cutscene, both players free
        ok = wait_free(host, guest, "w12b", 60)
        if not ok:
            print("FAILED: not in w12b with lockstep on, P2 present and P1 free"); return 1
        s1, s2 = ok
        print(f"w12b: P1 {fp(s1['p1'])} P2 {fp(s1['p2'])} tick {s1['tick']:.0f}/{s2['tick']:.0f} "
              f"A7D host {a7d(hre)} guest {a7d(gre)} (1 = exits armed) mm {s1['mismatches']:.0f}/{s2['mismatches']:.0f}", flush=True)
        runs0 = s1["exitRuns"]
        # 2. both into the exit trap F2C63A (x [6125,7000) y [0,3000) z [-12000,-10250), w12b map 0)
        T = int(max(s1["tick"], s2["tick"])) + a.lead
        place(host, guest, 1, (6400.0, a.y, -11500.0), T)
        place(host, guest, 2, (6800.0, a.y, -11250.0), T)
        t0, area = time.time(), "w12b"
        while time.time() - t0 < 60:
            time.sleep(0.5)
            s1, s2 = both(host, guest)
            print(f"  t{s1['tick']:.0f} {s1.get('area')}/{s2.get('area')} P1 {fp(s1['p1'])} P2 {fp(s1['p2'])} "
                  f"exitPending {s1['exitPending']}/{s2['exitPending']} waits {s1['exitWaits']:.0f} runs {s1['exitRuns']:.0f}/{s2['exitRuns']:.0f} "
                  f"p2Waiting {s1['exitP2Waiting']} mm {s1['mismatches']:.0f}/{s2['mismatches']:.0f}", flush=True)
            if s1.get("area") != "w12b" and s1.get("area") == s2.get("area"):
                area = s1["area"]; break
            if s1["tick"] > T + 180 and s1["exitRuns"] == runs0 and not s1["exitPending"]:
                print(f"FAILED: no exit pending or run 3 s after the placement (A7D {a7d(hre)}; P1 y {s1['p1'][1]:.0f}: fell?)"); return 1
        if area == "w12b":
            print(f"FAILED: still in w12b (exitRuns {s1['exitRuns']:.0f}: the exit ran but the load did not? check A7D / $HV0+68)"); return 1
        print("area now", area, "(w23a expected; w23b when $HV0+68 >= 92)", flush=True)
        # 3. the bridge: wait for the walk-in, P2's spawn and any DEMO_CYPHER scene
        ok = wait_free(host, guest, area, 120)
        if not ok:
            print("FAILED: bridge never settled (both active, P2 present, P1 free 20 ticks)"); return 1
        s1, s2 = ok
        hc, gc = cyphers(hre), cyphers(gre)
        print(f"{area}: P1 {fp(s1['p1'])} P2 {fp(s1['p2'])} alert {s1['guards'].get('alertPhase')} cyphers host {len(hc)} guest {len(gc)}", flush=True)
        if not hc or len(hc) != len(gc):
            print("FAILED: no Cypher actor (update 0x3AADF0) or the copies differ"); return 1
        cpos, cfl, coff = cypher_row(hre, hc[0])
        print(f"  Cypher {hc[0]:012X} pos {fp(cpos)} flags {cfl:08X} visionOff {coff}", flush=True)
        # 4. P2 in front of it: it hovers beside the bridge (route z -4500) looking +z at the deck (y 0,
        # z +-875, boxes x [-12125,12125)) or, when low, under it at the lower walkway (y -4500, z 875..2875)
        cx = max(-11500.0, min(11500.0, cpos[0]))
        spot = (cx, a.y, -600.0) if cpos[1] >= -1000 else (max(-13500.0, min(11500.0, cpos[0])), -4500.0 + a.y, 1500.0)
        T = int(max(s1["tick"], s2["tick"])) + a.lead
        place(host, guest, 2, spot, T)
        alert0 = s1["guards"].get("alertPhase")
        seen1 = seen2 = 0
        t0 = time.time()
        while time.time() - t0 < a.secs:
            time.sleep(0.25)
            s1, s2 = both(host, guest)
            (hp, hf, _), (gp, gf, _) = cypher_row(hre, hc[0]), cypher_row(gre, gc[0])
            seen1 += hf & 1
            print(f"  t{s1['tick']:.0f}/{s2['tick']:.0f} Cypher {fp(hp)} flags {hf:08X}/{gf:08X} alert {s1['guards'].get('alertPhase')}/{s2['guards'].get('alertPhase')} "
                  f"st P1 {s1['guards']['p1Status']} P2 {s1['guards']['p2Status']} P2 {fp(s1['p2'])} mm {s1['mismatches']:.0f}/{s2['mismatches']:.0f}", flush=True)
        noticed = s1["guards"].get("alertPhase") != alert0 or seen1
        print(f"P2 in front of the Cypher: {'NOTICED' if noticed else 'not noticed'} (alert {alert0} -> {s1['guards'].get('alertPhase')}, "
              f"flag 0x1 samples {seen1}; expected today: not noticed, its vision 0x3A6910 reads only P1's globals)")
        if a.control:
            T = int(max(s1["tick"], s2["tick"])) + a.lead
            place(host, guest, 1, (spot[0] + 300, spot[1], spot[2]), T)
            t0 = time.time()
            while time.time() - t0 < 8:
                time.sleep(0.25)
                s1, _ = both(host, guest)
                hp, hf, _ = cypher_row(hre, hc[0])
                seen2 += hf & 1
                print(f"  control t{s1['tick']:.0f} flags {hf:08X} alert {s1['guards'].get('alertPhase')}", flush=True)
            print(f"control (P1 on the spot): {'seen' if seen2 or s1['guards'].get('alertPhase') != alert0 else 'NOT seen: the spot is out of view, the P2 result says nothing'}")
        s1, s2 = both(host, guest)
        print(f"mismatches host {s1['mismatches']:.0f} guest {s2['mismatches']:.0f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
