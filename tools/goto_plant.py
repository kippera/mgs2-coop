#!/usr/bin/env python3
"""Bot: from a fresh start, load the newest save (top-right of the load list is where the game
puts the cursor; on the owner's copy that is slot 04, a Plant-start save at Strut A Roof) and wait
until the player is in the area. Loads only, never saves.
Usage: python3 -I goto_plant.py [--timeout 300]  (MGS2COOP_GAME=game2 for the second copy)"""
import argparse
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import goto_vr as G  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

LEFT = 0x8000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeout", type=int, default=300)
    a = ap.parse_args()
    t0 = time.time()
    ep = os.path.join(G.ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")
    with Bridge.connect(endpoint_from_file(ep, wait_s=150), wait_s=60, timeout_s=60) as g:
        if not G.to_main_menu(g, t0 + a.timeout):
            print("FAILED: never reached the main menu"); return 1
        time.sleep(1.0)
        G.press(g, G.CONFIRM, 3.0)          # LOAD GAME (default item) -> load list, cursor on the newest save
        G.press(g, G.CONFIRM, 2.5)          # that slot -> "Load?" with No selected
        G.press(g, LEFT, 0.6)               # Yes
        G.press(g, G.CONFIRM, 3.0)
        while time.time() - t0 < a.timeout:
            res, area, work = G.state(g)
            flags = int(G.read(g, "0167D734", 4)[::-1].hex(), 16)
            if res.startswith("r_plt") and work and not flags & 0x103:
                print(f"in gameplay after {time.time() - t0:.0f} s: resident {res}, area {area}, player work {work:X}")
                return 0
            time.sleep(1)
        print(f"FAILED: resident {G.state(g)}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
