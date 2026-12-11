#!/usr/bin/env python3
"""End-to-end check of the co-op lobby on two copies on this PC, both on the idle main menu:
copy 1 opens the CO-OP panel (F8) and hosts, copy 2 opens it, switches to JOIN and connects to
127.0.0.1; copy 1 then starts NEW GAME -> PLANT (default options) and both should run the same
intro; the host's confirm presses advance it (the guest's pad follows the host's) until the player
appears on both and lockstep runs. Prints the lobby and lockstep state at each stage and takes
screenshots (local/shots/lobbytest_*).
Usage: python3 -I lobby_test.py [--chapter tanker-plant|tanker|plant] [--ticks N] [--load [--up N] [--area AREA]] [--p2look LABEL] [--p1look LABEL|area]"""
import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

ROOT = bot.ROOT
CHAPTER_ROW = {"tanker-plant": 0, "tanker": 1, "plant": 2}


def ep(game, name):
    return endpoint_from_file(os.path.join(ROOT, game, "plugins", name))


class Copy:
    def __init__(self, game):
        self.game = game
        self.re = Bridge.connect(ep(game, "mgs2coop_re_endpoint.json"), timeout_s=30)
        self.mod = Bridge.connect(ep(game, "mgs2coop_endpoint.json"), timeout_s=30)

    def key(self, vk):
        self.re.call("win.key", {"vk": vk, "holdMs": 100})
        time.sleep(0.4)

    def pad(self, name, frames=4):
        self.re.call("pad.raw", {"buttons": f"{bot.padbits(name):X}", "frames": frames, "lx": 128, "ly": 128, "wait": True})
        time.sleep(0.4)

    def lobby(self):
        return self.mod.call("lobby.state")

    def goto_row(self, row):
        for _ in range(8):
            if self.lobby()["row"] == row: return
            self.pad("DOWN")

    def looks(self):
        return self.mod.call("lobby.looks")["looks"]

    def pick_look(self, label):
        """The P2 LOOK row's list: CONFIRM (Enter) opens it, UP / DOWN to the wanted line ("random", a
        label, "" = P1's look), Enter picks it. Returns True when the panel shows that pick."""
        if self.lobby().get("p2look") == label: return True
        self.goto_row(4)
        self.key(0x0D)
        lp = self.lobby().get("lookPicker", {})
        if not lp.get("open"):
            print(f"{self.game}: the look list did not open: {lp}", flush=True)
            return False
        lines = lp.get("lines", [])
        if label not in lines:
            print(f"{self.game}: '{label}' is not in the look list", flush=True)
            self.key(0x1B); return False
        for _ in range(len(lines) + 2):
            lp = self.lobby()["lookPicker"]
            if lp.get("label") == label: break
            want, cur = lines.index(label), lp.get("cur", 0)
            self.pad("DOWN" if want > cur else "UP")
        lp = self.lobby()["lookPicker"]
        if lp.get("label") != label:
            print(f"{self.game}: the list cursor is on '{lp.get('label')}', not '{label}'", flush=True)
            self.key(0x1B); return False
        self.key(0x0D)
        lb = self.lobby()
        if lb["lookPicker"].get("open") or not lb["open"]:
            print(f"{self.game}: after the pick the list is {'open' if lb['lookPicker'].get('open') else 'closed'}, the panel {'open' if lb['open'] else 'closed'}", flush=True)
            return False
        return lb.get("p2look") == label

    def pick_p1_look(self, label):
        """HOST mode: the same row is P1 LOOK (TEST); its list holds "" (AREA DEFAULT) and the P1 looks.
        CONFIRM (Enter) opens it, UP / DOWN to the label, Enter picks. True when the panel shows it."""
        if self.lobby().get("p1look") == label: return True
        self.goto_row(4)
        self.key(0x0D)
        lp = self.lobby().get("lookPicker", {})
        if not lp.get("open") or not lp.get("p1"):
            print(f"{self.game}: the P1 look list did not open: {lp}", flush=True)
            return False
        lines = lp.get("lines", [])
        if label not in lines:
            print(f"{self.game}: '{label}' is not in the P1 look list", flush=True)
            self.key(0x1B); return False
        for _ in range(len(lines) + 2):
            lp = self.lobby()["lookPicker"]
            if lp.get("label") == label: break
            want, cur = lines.index(label), lp.get("cur", 0)
            self.pad("DOWN" if want > cur else "UP")
        if self.lobby()["lookPicker"].get("label") != label:
            print(f"{self.game}: the P1 list cursor is on '{self.lobby()['lookPicker'].get('label')}', not '{label}'", flush=True)
            self.key(0x1B); return False
        self.key(0x0D)
        lb = self.lobby()
        return not lb["lookPicker"].get("open") and lb["open"] and lb.get("p1look") == label

    def set_mode(self, mode):
        if self.lobby()["mode"] != mode:
            self.goto_row(0); self.pad("RIGHT")

    def type_ip(self, ip):   # the IP row, keyboard: clear the field, then digits and dots
        self.goto_row(2)
        for _ in range(16): self.key(0x08)
        for ch in ip: self.key(0xBE if ch == "." else ord(ch))

    def state(self):
        return bot.game_state(self.re)

    def shot(self, tag):
        bmp = os.path.join(bot.SHOTS, f"lobbytest_{tag}_{self.game}.bmp")
        self.re.call("game.screenshot", {"path": bot.winpath(bmp)})
        bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
        os.remove(bmp)


def show(tag, copies):
    for c in copies:
        lb = c.lobby()
        print(f"{tag} {c.game}: lobby state {lb['state']} role {lb['role']} open {lb['open']} msg '{lb['msg']}'", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--chapter", default="plant", choices=sorted(CHAPTER_ROW))
    ap.add_argument("--ticks", type=int, default=600, help="lockstep ticks to watch after P2 spawns")
    ap.add_argument("--p2look", default="any", help="look label the guest picks in the P2 LOOK row's list (see the bridge's lobby.looks, e.g. dvr sna tng gtk; "
                    "empty: P1's look; random: the panel's RANDOM; any (default): this test picks one of the tested looks at random, for coverage)")
    ap.add_argument("--load", action="store_true", help="the host loads its newest save (LOAD GAME) instead of NEW GAME")
    ap.add_argument("--up", type=int, default=0, help="with --load: press UP N times in the load list before the confirm (unverified direction; see the loadlist_cursor shot)")
    ap.add_argument("--area", default="", help="with --load: the area the host's save must load (e.g. w14a); fail otherwise")
    ap.add_argument("--p1look", default=None, help="P1 LOOK (TEST): the label the host picks in its P1 LOOK list (lobby.looks with p1; 'area': the area's model). "
                    "Default: leave the host's setting as it is")
    a = ap.parse_args()
    if a.p1look == "area": a.p1look = ""
    host, guest = Copy("game"), Copy("game2")
    if a.p2look == "any":
        import random
        a.p2look = random.choice([lk["label"] for lk in guest.looks() if lk["tested"]])
        print(f"P2 look for this run (random): '{a.p2look}'", flush=True)
    for c in (host, guest):
        if not c.lobby()["idle"]:
            print(f"{c.game} is not on the idle main menu"); return 1
    # host: open the panel, go to the last row (HOST GAME), confirm
    host.key(0x77); host.set_mode(0)
    if a.p1look is not None:
        if not host.pick_p1_look(a.p1look):
            print(f"FAILED: P1 look (host has '{host.lobby().get('p1look')}')"); return 1
        print(f"host P1 look '{host.lobby().get('p1look')}'", flush=True)
    host.goto_row(5)
    host.key(0x0D)
    # guest: open the panel, MODE -> JOIN, type the host's address, last row (JOIN GAME), confirm
    guest.key(0x77); guest.set_mode(1)
    if guest.lobby()["ip"] != "127.0.0.1": guest.type_ip("127.0.0.1")   # the field keeps its value
    typed = guest.lobby()["ip"]
    print(f"guest typed ip '{typed}'", flush=True)
    if typed != "127.0.0.1":
        print("FAILED: IP entry"); return 1
    # P2 LOOK row: pick the wanted look in its list (always checked: the guest remembers its last pick)
    guest.pick_look(a.p2look)
    print(f"guest P2 look '{guest.lobby().get('p2look')}'", flush=True)
    if guest.lobby().get("p2look") != a.p2look:
        print("FAILED: P2 look"); return 1
    guest.goto_row(5)
    guest.key(0x0D)
    for _ in range(20):
        if host.lobby()["state"] == 3 and guest.lobby()["state"] == 3: break
        time.sleep(0.5)
    show("handshake", (host, guest))
    for c in (host, guest): c.shot("connected")
    if host.lobby()["state"] != 3 or guest.lobby()["state"] != 3:
        print("FAILED: not connected"); return 1
    # host: close the panel, NEW GAME, chapter, then default options until the game starts
    host.key(0x77)
    if a.load:   # the menu opens on LOAD GAME when a save exists; the load list opens on the newest save (--up N: N presses of UP)
        host.pad("CONFIRM"); time.sleep(3)
        # unverified: assumes older saves are UP from the newest (goto_plant.py: the list is a grid,
        # the cursor starts top-right); the screenshot shows which slot the cursor is on
        for _ in range(max(0, a.up)): host.pad("UP"); time.sleep(0.4)
        if a.up: host.shot("loadlist_cursor")
        host.pad("CONFIRM"); time.sleep(2.5)   # that slot -> "Load?" with No selected
        host.pad("LEFT"); time.sleep(0.6)       # Yes
        host.pad("CONFIRM")
        for i in range(30):
            time.sleep(1)
            if host.lobby()["state"] == 4: break
            if i == 2: print(f"loading: host '{host.lobby()['msg']}' guest '{guest.lobby()['msg']}'", flush=True)
    else:
        host.pad("UP")   # NEW GAME is the top row
        host.pad("CONFIRM"); time.sleep(1.5)
        for _ in range(CHAPTER_ROW[a.chapter]): host.pad("DOWN")
        for i in range(8):
            host.pad("CONFIRM"); time.sleep(2)
            if host.lobby()["state"] == 4: break
    time.sleep(1)
    show("load" if a.load else "new game", (host, guest))
    # STARTING (state 4) is brief: the guest started if it reached it or its lockstep / area moved on
    started = False
    for _ in range(20):
        lb, st = guest.lobby(), guest.mod.call("ls.state")
        if lb["state"] == 4 or st.get("active") or guest.state().get("area") not in (None, "", "n_title"):
            started = True; break
        time.sleep(0.5)
    if not started:
        print("FAILED: the guest did not start"); return 1
    time.sleep(3)
    for c in (host, guest): c.shot("intro")
    # advance the intro with the host's confirm presses until both have a player
    for i in range(120):
        s1, s2 = host.state(), guest.state()
        if s1["work"] != "0" and s2["work"] != "0": break
        if i % 10 == 0: print(f"intro {i}: host {s1['area']} guest {s2['area']}", flush=True)
        host.pad("START" if i % 2 == 0 else "CONFIRM"); time.sleep(0.8)   # Start skips cinematics, confirm advances the codec
    print(f"in game: host {host.state()} guest {guest.state()}", flush=True)
    # the host's area only: on a refused world check the guest reaches it after the F8 reload
    if a.area and host.state().get("area") != a.area:
        print(f"FAILED: the host loaded {host.state().get('area')}, expected {a.area}"); return 3
    end = time.time() + 6 + a.ticks / 60
    while time.time() < end: time.sleep(1)
    for c in (host, guest):
        st = c.mod.call("ls.state")
        print(f"{c.game}: lockstep {st['role']} active {st['active']} tick {st['tick']} mismatches {st['mismatches']} "
              f"p1 {[round(v) for v in st['p1']]} p2 {[round(v) for v in (st['p2'] or [])]}", flush=True)
        c.shot("play")
    sts = [c.mod.call("ls.state") for c in (host, guest)]
    ok = all(st["active"] and st["tick"] > 0 and st["mismatches"] == 0 for st in sts)
    lbs = [c.lobby() for c in (host, guest)]
    for c, lb in zip((host, guest), lbs):
        print(f"{c.game}: P1 look setting '{lb.get('p1look')}' built with '{lb.get('p1lookOn')}' (tag {lb.get('p1lookTag')})", flush=True)
    if a.p1look is not None and any(lb.get("p1lookOn") != a.p1look for lb in lbs):
        print(f"FAILED: P1 look not '{a.p1look}' on both copies (a refusal: see the 'P1 look' log lines)"); return 4
    # P1's close-up body (script chara 0x547370: update 0x547010 and the level-3 actor 0x547300) is not
    # built while P1 wears a look (hooked_closeup_ctor), so its camera-dependent [0x15520A0] bit 0x40 stays clear.
    from actors import BASE, actors, readabs
    closeup_bad = []
    for c, lb in zip((host, guest), lbs):
        cu = sum(1 for x in actors(c.re) if x[2] in (0x547010, 0x547300))
        f = struct.unpack("<I", readabs(c.re, BASE + 0x15520A0, 4))[0]
        print(f"{c.game}: close-up body actors (0x547010 / 0x547300) {cu}, [0x15520A0] {f:08X}", flush=True)
        if lb.get("p1lookOn") and (cu or f & 0x40): closeup_bad.append(c.game)
    if closeup_bad:
        print(f"FAILED: P1 wears a look but the close-up body is built or bit 0x40 is set on {closeup_bad}"); return 5
    print("PASS" if ok else "FAILED: lockstep not running" if not all(st["active"] for st in sts) else "MISMATCHES")
    return 0 if ok else 2


if __name__ == "__main__":
    sys.exit(main())
