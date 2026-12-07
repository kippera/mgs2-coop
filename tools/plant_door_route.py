#!/usr/bin/env python3
"""Drive player 1 from the Strut A roof start (owner's Plant save) through the doorway to area
w12b: up the lane, along the top walkway, past the cage, crouch and crawl under the cage's back
fence, through the forced codec call, then down-left through the doorway. Stick directions are
camera-relative and were found by trial on this save; the route only works from the save's start.
Usage: python3 -I plant_door_route.py   (MGS2COOP_GAME selects the copy whose bot drives P1)"""
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402

CROSS, CONFIRM = 0x40, 0x00980000
ROUTE = [(128, 0, 60), (128, 0, 60), (0, 255, 20), (0, 200, 30), (0, 200, 40), (0, 200, 40), (0, 255, 40),
         (0, 128, 45), "crouch", (128, 0, 90), (128, 0, 120), (128, 0, 120), "stand", (0, 128, 50), "codec",
         (128, 255, 60), (0, 128, 40), (128, 255, 90)]


def main():
    with bot.connect() as g:
        flags = lambda: int(g.call("pad.state")["pad0_flags"], 16)
        for step in ROUTE:
            if step in ("crouch", "stand"):
                g.call("pad.raw", {"buttons": f"{CROSS:X}", "frames": 8})
                time.sleep(1.2)
            elif step == "codec":
                time.sleep(2.0)
                for _ in range(40):
                    if not flags() & 0x103:
                        break
                    g.call("pad.raw", {"buttons": f"{CONFIRM:X}", "frames": 6})
                    time.sleep(0.8)
            else:
                lx, ly, frames = step
                g.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": frames, "wait": False})
                time.sleep(frames / 60 + 0.6)
            s = bot.game_state(g)
            print(step, s["area"], [round(v) for v in s["pos"]] if s["pos"] else None, flush=True)
            if s["area"] != "w12a":
                print("area changed to", s["area"]); return 0
        for _ in range(10):
            if bot.game_state(g)["area"] != "w12a":
                print("area changed to", bot.game_state(g)["area"]); return 0
            time.sleep(1)
        print("FAILED: still in w12a"); return 1


if __name__ == "__main__":
    sys.exit(main())
