#!/usr/bin/env python3
"""Bot helper for mgs2coop_re.asi.

  bot.py shot NAME [--scale 0.5]     screenshot -> local/shots/NAME.png (downscaled)
  bot.py key VK [--hold MS]          one key press to the game window (VK: number or name)
  bot.py keys SEQ [--gap MS]         several presses: "RETURN DOWN DOWN RETURN"
  bot.py pad BUTTONS [--frames N]    hold pad bits (hex, or names: CONFIRM UP DOWN LEFT RIGHT) via the pad hook
  bot.py raw BUTTONS [--lx N --ly N] [--frames N] [--nowait]   inject into the raw pad report (sticks: 0..255, 128 centre)
  bot.py padstate | state
  bot.py frames | win
  bot.py snap NAME | diff A [B] [--max N]
"""
import argparse
import os
import struct
import sys
import time
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

SHOTS = os.path.join(ROOT, "local", "shots")
VK = {"RETURN": 0x0D, "ESCAPE": 0x1B, "SPACE": 0x20, "LEFT": 0x25, "UP": 0x26, "RIGHT": 0x27, "DOWN": 0x28,
      "TAB": 0x09, "BACK": 0x08, "SHIFT": 0x10, "CTRL": 0x11}


def connect():
    return Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json"), wait_s=90),
                          wait_s=60, timeout_s=60)


def winpath(p):
    return "Z:" + os.path.abspath(p).replace("/", "\\")


def bmp_to_png(src, dst, scale):
    b = open(src, "rb").read()
    off = struct.unpack_from("<I", b, 10)[0]
    w, h = struct.unpack_from("<ii", b, 18)
    top_down = h < 0
    h = abs(h)
    step = max(1, int(round(1 / scale)))
    ow, oh = w // step, h // step
    raw = bytearray()
    for oy in range(oh):
        y = oy * step if top_down else h - 1 - oy * step
        row = b[off + y * w * 4: off + (y + 1) * w * 4]
        raw.append(0)
        for ox in range(ow):
            i = ox * step * 4
            raw += bytes((row[i + 2], row[i + 1], row[i]))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)
    return ow, oh


PAD = {"CONFIRM": 0x00980000, "START": 0x0800, "TRIANGLE": 0x10, "SELECT": 0x100, "UP": 0x1000, "RIGHT": 0x2000, "DOWN": 0x4000, "LEFT": 0x8000}


def padbits(s):
    v = 0
    for part in s.split("+"):
        v |= PAD[part.upper()] if part.upper() in PAD else int(part, 16)
    return v


def game_state(g):
    """Resident and area names from the state block, the player work pointer and float position."""
    rd = lambda rva, n: bytes.fromhex(g.call("re.read", {"rva": rva, "size": n})["hex"].replace(" ", ""))
    ra = lambda addr, n: bytes.fromhex(g.call("re.readabs", {"addr": f"{addr:X}", "size": n})["hex"].replace(" ", ""))
    blk = ra(struct.unpack("<Q", rd("00949340", 8))[0], 0x40)
    cstr = lambda o: blk[o:o + 16].split(b"\0")[0].decode("ascii", "replace")
    work = struct.unpack("<Q", rd("017DF780", 8))[0]
    pos = struct.unpack("<3f", ra(work + 0x60, 12)) if work else None
    return {"resident": cstr(0x1C), "area": cstr(0x2C), "work": f"{work:X}", "pos": pos}


def vk(s):
    return VK[s.upper()] if s.upper() in VK else (ord(s.upper()) if len(s) == 1 else int(s, 0))


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("shot"); p.add_argument("name"); p.add_argument("--scale", type=float, default=0.5)
    p = sp.add_parser("key"); p.add_argument("vk"); p.add_argument("--hold", type=int, default=80)
    p = sp.add_parser("keys"); p.add_argument("seq"); p.add_argument("--gap", type=int, default=400); p.add_argument("--hold", type=int, default=80)
    p = sp.add_parser("pad"); p.add_argument("buttons"); p.add_argument("--frames", type=int, default=6)
    p = sp.add_parser("raw"); p.add_argument("buttons"); p.add_argument("--frames", type=int, default=6)
    p.add_argument("--lx", type=int, default=128); p.add_argument("--ly", type=int, default=128); p.add_argument("--nowait", action="store_true")
    sp.add_parser("padstate"); sp.add_parser("state")
    sp.add_parser("frames"); sp.add_parser("win")
    p = sp.add_parser("snap"); p.add_argument("name")
    p = sp.add_parser("diff"); p.add_argument("a"); p.add_argument("b", nargs="?", default=""); p.add_argument("--max", type=int, default=60)
    a = ap.parse_args()
    with connect() as g:
        if a.cmd == "shot":
            os.makedirs(SHOTS, exist_ok=True)
            bmp = os.path.join(SHOTS, a.name + ".bmp")
            info = g.call("game.screenshot", {"path": winpath(bmp)})["info"]
            w, h = bmp_to_png(bmp, os.path.join(SHOTS, a.name + ".png"), a.scale)
            os.remove(bmp)
            print(f"{SHOTS}/{a.name}.png ({w}x{h}; back buffer {info})")
        elif a.cmd == "key":
            g.call("win.key", {"vk": vk(a.vk), "holdMs": a.hold})
        elif a.cmd == "keys":
            for k in a.seq.split():
                g.call("win.key", {"vk": vk(k), "holdMs": a.hold})
                time.sleep(a.gap / 1000)
        elif a.cmd == "pad":
            g.call("pad.press", {"buttons": f"{padbits(a.buttons):X}", "frames": a.frames})
        elif a.cmd == "raw":
            g.call("pad.raw", {"buttons": f"{padbits(a.buttons):X}", "frames": a.frames, "lx": a.lx, "ly": a.ly, "wait": not a.nowait})
        elif a.cmd == "state":
            print(game_state(g))
        elif a.cmd == "padstate":
            print(g.call("pad.state"))
        elif a.cmd == "frames":
            print(g.call("game.frames"))
        elif a.cmd == "win":
            print(g.call("win.info"))
        elif a.cmd == "snap":
            print(g.call("re.snap", {"name": a.name}))
        elif a.cmd == "diff":
            r = g.call("re.diff", {"a": a.a, "b": a.b, "max": a.max})
            print(f"total {r['total']}")
            for c in r["changes"]:
                print(f"{c['rva']}  {c['a']} -> {c['b']}")


if __name__ == "__main__":
    main()
