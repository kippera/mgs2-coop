#!/usr/bin/env python3
"""Zone camera check for P2 vs P1 (lockstep pair in gameplay, owner's w14a save): P2 walks right,
P2's chosen camera (director slot 1) is read; P2 walks back; then P1 walks right the same way and
P1's chosen camera (slot 0) is read. P2 should get the camera P1 gets at the same spot, and the
default camera again after walking back.
Usage: python3 -I p2_zone_cam_test.py [frames]"""
import os
import struct
import sys
import time
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402


def ep(game, name):
    return endpoint_from_file(os.path.join(ROOT, game, "plugins", name))


def rd(r, rva, n):
    return bytes.fromhex(r.call("re.read", {"rva": f"{rva:08X}", "size": n})["hex"].replace(" ", ""))


def ra(r, addr, n):
    return bytes.fromhex(r.call("re.readabs", {"addr": f"{addr:X}", "size": n})["hex"].replace(" ", ""))


def chosen(r, slot):
    d = struct.unpack("<Q", rd(r, 0x1540C40, 8))[0]
    c = struct.unpack("<Q", ra(r, d + 0x40 + slot * 0xBD0 + 0xBB0, 8))[0]
    return f"{struct.unpack('<I', ra(r, c + 0x9C, 4))[0] & 0xFFFFFF:06X}" if c else "none"


def shot(r, name):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import bot
    bmp = os.path.join(bot.SHOTS, name + ".bmp")
    r.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
    os.remove(bmp)


def walk(r, lx, frames):
    r.call("pad.raw", {"buttons": "0", "lx": lx, "ly": 128, "frames": frames, "wait": False})
    time.sleep(frames / 60 + 0.8)


def main():
    frames = int(sys.argv[1]) if len(sys.argv) > 1 else 40
    with Bridge.connect(ep("game", "mgs2coop_re_endpoint.json"), timeout_s=30) as rh, \
         Bridge.connect(ep("game2", "mgs2coop_re_endpoint.json"), timeout_s=30) as rg, \
         Bridge.connect(ep("game", "mgs2coop_endpoint.json"), timeout_s=30) as mh:
        st = lambda: mh.call("ls.state")
        print("start  P1 cam", chosen(rh, 0), "P2 cam", chosen(rh, 1), "P1", [round(v) for v in st()["p1"]], "P2", [round(v) for v in st()["p2"]])
        walk(rg, 255, frames)
        shot(rg, "zc_guest_1_right"); shot(rh, "zc_host_1_right")
        print("P2 right  P2 cam", chosen(rh, 1), "(guest", chosen(rg, 1) + ")", "P2", [round(v) for v in st()["p2"]])
        walk(rg, 0, frames)
        print("P2 back   P2 cam", chosen(rh, 1), "(guest", chosen(rg, 1) + ")", "P2", [round(v) for v in st()["p2"]])
        walk(rh, 255, frames)
        print("P1 right  P1 cam", chosen(rh, 0), "P1", [round(v) for v in st()["p1"]])
        walk(rh, 0, frames)
        print("P1 back   P1 cam", chosen(rh, 0), "P1", [round(v) for v in st()["p1"]])
        print("mismatches", st()["mismatches"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
