#!/usr/bin/env python3
"""Hold the left stick in each direction for N frames and print the player's position change.
Usage: python3 -I move_test.py [frames]"""
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import time
import bot

frames = int(sys.argv[1]) if len(sys.argv) > 1 else 20
with bot.connect() as g:
    for name, lx, ly in [("up", 128, 0), ("left", 0, 128), ("down", 128, 255), ("right", 255, 128)]:
        p0 = bot.game_state(g)["pos"]
        g.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": frames, "after": 20})
        p1 = bot.game_state(g)["pos"]
        print(f"{name:5}  dx {p1[0] - p0[0]:8.1f}  dy {p1[1] - p0[1]:8.1f}  dz {p1[2] - p0[2]:8.1f}   now {tuple(round(v) for v in p1)}")
        time.sleep(0.2)
