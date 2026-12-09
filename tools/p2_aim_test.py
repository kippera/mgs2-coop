#!/usr/bin/env python3
"""P2 first-person aim check (lockstep pair in gameplay): the guest's bot holds R1 (first person)
then R1+Square (aim) on controller 2; screenshots of the guest before/while aiming; afterwards
the lockstep mismatch count must be unchanged.
Usage: python3 -I p2_aim_test.py [tag]"""
import os
import sys
import time
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402


def ep(game, name):
    return endpoint_from_file(os.path.join(ROOT, game, "plugins", name))


def shot(r, name):
    bmp = os.path.join(bot.SHOTS, name + ".bmp")
    r.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
    os.remove(bmp)
    print("shot", bmp[:-4] + ".png", flush=True)


def main():
    tag = sys.argv[1] if len(sys.argv) > 1 else "aim"
    with Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as rb, \
         Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as ra, \
         Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as ma, \
         Bridge.connect(ep("game2", "mgs2coop_endpoint.json"), timeout_s=30) as mb:
        before = (ma.call("ls.state")["mismatches"], mb.call("ls.state")["mismatches"])
        rb.call("pad.raw", {"buttons": "0", "lx": 128, "ly": 0, "frames": 35, "wait": False})   # walk away from P1 first
        time.sleep(1.2)
        rb.call("pad.raw", {"buttons": "0", "lx": 128, "ly": 255, "frames": 4, "wait": False})  # turn back toward P1
        time.sleep(0.6)
        shot(rb, f"{tag}_guest_0_idle")
        rb.call("pad.raw", {"buttons": "8", "frames": 50, "wait": False})        # R1: first person
        time.sleep(0.6)
        shot(rb, f"{tag}_guest_1_fp")
        time.sleep(0.4)
        rb.call("pad.raw", {"buttons": "88", "frames": 90, "wait": False})       # R1 + Square: aim
        time.sleep(0.8)
        shot(rb, f"{tag}_guest_2_aim")
        shot(ra, f"{tag}_host_2_aim")
        time.sleep(1.5)
        rb.call("pad.raw", {"buttons": "8", "frames": 20, "wait": False})        # release Square (fires)
        time.sleep(1.0)
        shot(rb, f"{tag}_guest_3_after")
        shot(ra, f"{tag}_host_3_after")
        time.sleep(1.5)
        a, b = ma.call("ls.state"), mb.call("ls.state")
        print("mismatches new:", a["mismatches"] - before[0], b["mismatches"] - before[1])
        print("p2 state:", {k: v for k, v in mb.call("p2.state").items() if k in ("p1Health", "p2Health", "alive")})
    return 0


if __name__ == "__main__":
    sys.exit(main())
