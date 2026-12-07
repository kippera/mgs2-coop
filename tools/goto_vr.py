#!/usr/bin/env python3
"""Bot: from a fresh start, drive the menus to VR Missions > Raiden > Sneaking > Level 01 and wait
until the player is in the level (state block area name "vs01a"). Loads the VR save, never saves.
Buttons go into the engine's raw pad report through mgs2coop_re.asi's pad parser hook (no window focus).
The front end reacts to which screen actor is alive (logos, movie, title, main menu), polled every 0.3 s.
Usage: python3 -I goto_vr.py [--timeout 240]"""
import argparse
import os
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import actors as A  # noqa: E402

STATE_BLOCK_PTR = "00949340"      # [ptr] -> persistent state block
AREA_OFF, RESIDENT_OFF = 0x2C, 0x1C
PLAYER_WORK = "017DF780"
CONFIRM, DOWN, LEFT, START = 0x00980000, 0x4000, 0x8000, 0x0800   # CONFIRM = the bits the keyboard's Enter produced


def read(g, rva, n):
    return bytes.fromhex(g.call("re.read", {"rva": rva, "size": n})["hex"].replace(" ", ""))


def state(g):
    p = int.from_bytes(read(g, STATE_BLOCK_PTR, 8), "little")
    blk = bytes.fromhex(g.call("re.readabs", {"addr": f"{p:X}", "size": 0x40})["hex"].replace(" ", ""))
    cstr = lambda o: blk[o:o + 16].split(b"\0")[0].decode("ascii", "replace")
    work = int.from_bytes(read(g, PLAYER_WORK, 8), "little")
    return cstr(RESIDENT_OFF), cstr(AREA_OFF), work


def press(g, buttons, wait):
    g.call("pad.raw", {"buttons": f"{buttons:X}", "frames": 6, "after": 6})
    time.sleep(wait)


# Screen actors (update callback RVAs, observed on this build; see NOTES.md "Front-end screens").
SCREENS = [("menu", 6, 0x0E6C00), ("title", 6, 0x0E6FB0), ("logos", 6, 0x0DB840), ("movie", 1, 0x081CB0)]


def screen(g):
    live = {(lvl, upd) for lvl, p, upd, die, fl, pr in A.actors(g)}
    for name, lvl, upd in SCREENS:
        if (lvl, upd) in live:
            return name
    return "other"


def to_main_menu(g, deadline):
    """Logos skip with CONFIRM, movies with START, the title opens the main menu with CONFIRM."""
    last = None
    while time.time() < deadline:
        sc = screen(g)
        if sc != last:
            print(f"  screen: {sc}", flush=True)
            last = sc
        if sc == "menu":
            return True
        if sc in ("logos", "title"):
            press(g, CONFIRM, 0.3)
        elif sc == "movie":
            press(g, START, 0.3)
        else:
            time.sleep(0.3)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--no-start", action="store_true", help="stop once the level exists behind the briefing; do not confirm it")
    a = ap.parse_args()
    t0 = time.time()
    with Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json"), wait_s=120),
                        wait_s=120, timeout_s=60) as g:
        if not to_main_menu(g, t0 + a.timeout):
            print("FAILED: never reached the main menu"); return 1
        time.sleep(1.0)
        for vk, wait in [(DOWN, 0.5), (DOWN, 0.5), (DOWN, 0.5), (CONFIRM, 4.0)]:   # LOAD GAME -> MISSIONS
            press(g, vk, wait)
        if state(g)[1] != "mselect":
            print(f"FAILED: expected the missions area 'mselect', got {state(g)[1]!r}; stopping before any load")
            return 1
        steps = [(CONFIRM, 3.0),                                    # "Load?" yes
                 (CONFIRM, 3.0), (LEFT, 1.0), (CONFIRM, 5.0),       # the VR save, then Yes
                 (CONFIRM, 2.5), (CONFIRM, 2.5), (CONFIRM, 2.5),    # Raiden, VR Missions, Sneaking Mode
                 (CONFIRM, 2.5), (CONFIRM, 10.0), (CONFIRM, 5.0)]   # Sneaking, Level 01, briefing
        if a.no_start:
            steps = steps[:-1]   # leave the briefing alone
        for vk, wait in steps:
            press(g, vk, wait)
        while time.time() - t0 < a.timeout:
            res, area, work = state(g)
            # The mission briefing is an overlay over the already-built level (area vs01a, player
            # present) with pad 0 input locked (flags 0x02); press confirm until input unlocks.
            if a.no_start and area == "vs01a" and work:
                print(f"level loaded after {time.time() - t0:.0f} s (briefing left for the plugin's autostart)")
                return 0
            flags = int(read(g, "0167D734", 4)[::-1].hex(), 16)   # pad 0 flags; 0x02 = input locked
            if area == "vs01a" and work and flags & 0x103:
                press(g, CONFIRM, 2.0)
                continue
            if area == "vs01a" and work:
                print(f"in gameplay after {time.time() - t0:.0f} s: resident {res}, area {area}, player work {work:X}")
                return 0
            time.sleep(1)
        res, area, work = state(g)
        print(f"FAILED: resident {res!r}, area {area!r}, player work {work:X}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
