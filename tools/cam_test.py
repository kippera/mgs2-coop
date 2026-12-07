#!/usr/bin/env python3
"""Guest camera test (lockstep pair, guest with camfollow 1): the guest's view must follow P2 and
ignore P1. P2 moves, settle -> shot A; only P1 moves around, settle -> shot B (should match A);
P2 moves, settle -> shot C (should differ from B). Prints mean pixel differences and desync state.
Usage: python3 -I cam_test.py"""
import os
import sys
import time
import zlib
import struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import net_sync_test as t  # noqa: E402
import bot  # noqa: E402

SH = bot.SHOTS


def shot(g, name):
    bmp = os.path.join(SH, name + ".bmp")
    g.call("game.screenshot", {"path": bot.winpath(bmp)})
    bot.bmp_to_png(bmp, os.path.join(SH, name + ".png"), 0.5); os.remove(bmp)
    b = open(os.path.join(SH, name + ".png"), "rb").read(); i = 8; idat = b""
    while i < len(b):
        n = struct.unpack(">I", b[i:i + 4])[0]; tag = b[i + 4:i + 8]
        if tag == b"IDAT": idat += b[i + 8:i + 8 + n]
        i += 12 + n
    return zlib.decompress(idat)


def diff(a, b):
    return sum(abs(x - y) for x, y in zip(a, b)) / len(a)


def move(g, lx, ly, frames):
    g.call("pad.raw", {"buttons": "0", "lx": lx, "ly": ly, "frames": frames, "wait": False})
    time.sleep(frames / 60 + 0.4)


def main():
    with t.conn("game", "mgs2coop_re_endpoint.json") as host, t.conn("game2", "mgs2coop_re_endpoint.json") as guest, \
         t.conn("game", "mgs2coop_endpoint.json") as mh, t.conn("game2", "mgs2coop_endpoint.json") as mg:
        move(guest, 255, 128, 40); time.sleep(3); a = shot(guest, "ct_a")
        for lx, ly, f in [(128, 0, 60), (0, 128, 40), (128, 255, 60), (0, 128, 60)]:
            move(host, lx, ly, f)
        time.sleep(3); b = shot(guest, "ct_b")
        move(guest, 128, 255, 40); time.sleep(3); c = shot(guest, "ct_c")
        sh, sg = mh.call("ls.state"), mg.call("ls.state")
        dab, dbc = diff(a, b), diff(b, c)
        print(f"guest view: A->B (only P1 moved) {dab:.1f}   B->C (P2 moved) {dbc:.1f}")
        print(f"P1 host {[round(v) for v in sh['p1']]} guest {[round(v) for v in sg['p1']]}; P2 host {[round(v) for v in sh['p2']]} guest {[round(v) for v in sg['p2']]}")
        print(f"desync host {sh['desyncTick']:.0f} guest {sg['desyncTick']:.0f}, fingerprints checked {sg['fpChecked']:.0f}")
        ok = dab < 6 and dbc > 10 and sh["desyncTick"] < 0 and sg["desyncTick"] < 0
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
