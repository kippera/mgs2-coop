#!/usr/bin/env python3
"""Sound audition on two copies in a co-op session (lockstep running): plays MGS2 sound effects one by
one on both copies (bridge snd.play: through the host's lockstep input, so both start it on the same
tick) and shows each id and a guess of what it is as a toast on both screens. Pick the ids you like
for the quick-chat presets ("chatpreset up 0x58 FOLLOW ME" in mgs2coop_net.txt) or try one in game
with "/sound 58" in the chat box.
Usage: python3 -I sound_tour.py [--gap S] [--group voices|guards|ui|all] [ID ...]   (ids in hex)"""
import argparse
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402

VOICES = [(0x18, "player hurt grunt 1"), (0x19, "player hurt grunt 2"), (0x1A, "player death cry"),
          (0x47, "player fall grunt"), (0x50, "player 'freeze' hold-up line?"), (0x54, "player strain grunt"),
          (0x55, "player falling scream"), (0x56, "player voice (unknown)"), (0x87, "player voice (unknown)")]
GUARDS = [(i, "guard voice (area bank)") for i in range(0x100, 0x130)]
UI = [(0x53, "'!' alert stinger"), (0xCF, "warning beep"), (0x9F, "error / rejected"), (0x23, "card-key reject"),
      (0xFA, "menu confirm"), (0xE7, "node chime"), (0x16, "item obtained"), (0x14, "equip confirm"),
      (0x9E, "camera shot ok"), (0x5A, "codec close"), (0xF7, "menu cancel"), (0x0B, "inventory full"),
      (0x78, "radar jammed"), (0x58, "codec ring"), (0xF1, "'GO!'?"), (0xF0, "'READY!'?"), (0x5D, "codec call out"),
      (0x0E, "radar restored"), (0xF8, "cursor move"), (0xF9, "window open"), (0xFF, "window close"),
      (0xF3, "start/finish chime"), (0xF2, "save complete"), (0x5C, "codec static"), (0x60, "frequency tune"),
      (0x61, "portrait open"), (0x62, "portrait close"), (0x0D, "item appears"), (0x0C, "life recovery"),
      (0x37, "wall knock"), (0x7F, "locker knock"), (0x34, "punch hit"), (0x15, "item menu open")]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gap", type=float, default=3.0, help="seconds between sounds")
    ap.add_argument("--group", default="all", choices=["voices", "guards", "ui", "all"])
    ap.add_argument("ids", nargs="*")
    a = ap.parse_args()
    if a.ids:
        tour = [(int(x, 16), "") for x in a.ids]
    else:
        tour = {"voices": VOICES, "guards": GUARDS, "ui": UI, "all": VOICES + GUARDS + UI}[a.group]
    H, G = Copy("game"), Copy("game2")
    for n, (sid, what) in enumerate(tour, 1):
        label = f"SOUND {sid:03X} ({n}/{len(tour)}) {what.upper()}"[:44]
        for c in (H, G): c.mod.call("ui.toast", {"text": label})
        r = H.mod.call("snd.play", {"id": sid})
        print(f"{sid:03X}  {what}", flush=True)
        time.sleep(a.gap)
    st = H.mod.call("ls.state"), G.mod.call("ls.state")
    print("mismatches", [s["mismatches"] for s in st])


if __name__ == "__main__":
    sys.exit(main())
