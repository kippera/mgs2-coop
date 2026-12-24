#!/usr/bin/env python3
"""End-to-end check of the co-op lobby on two copies on this PC, both on the idle main menu:
copy 1 opens the CO-OP panel (F8) and hosts, copy 2 opens it, switches to JOIN and connects to
127.0.0.1; copy 1 then starts NEW GAME -> PLANT (default options) and both should run the same
intro; both copies press start / confirm through it (a skip needs both players' votes) until the player
appears on both and lockstep runs. Prints the lobby and lockstep state at each stage and takes
screenshots (local/shots/lobbytest_*).
With --chapter bossraiden / bosssnake the host starts SPECIAL -> BOSS SURVIVAL -> FIGHT AS RAIDEN /
SNAKE at difficulty row --diff instead, and the run checks the Boss Survival start relay: the guest
started, both copies in the same first fight with the boss resident and GM_GameStatus bit 24, the same
world, difficulty ($SB_10), option bits and fight index, P2 spawned, then --ticks of lockstep with no
mismatch (exit codes 6..10, see boss_checks).
--fight N (boss chapters): before the boss menu, the host asks for the Boss Survival fight index
$V0_1512 N with the bridge's boss.fight. The 'boss' stage's script zeroes the GCL variables and the
index after the start (its proc A32546), so the mod puts N in later, on both copies at the first
fight's epoch start (coop.cpp boss_fight_override; the start relays it to the guest), before the world
check, which mixes the index in. The check here reads the index after that world check, once neither
copy has the override pending (ls.state boss.fightOvr -1, boss.fightOvrDone N). The first fight is
always Olga's (w00b) whatever N is: her stage card and loadout are fight 0's, N picks her results' slot
and the fight after her (N + 1), so N 0 is a plain Olga run. To reach fight N (1..7), start with
--fight N-1 and then run boss_reach.py --fight N (it defeats Olga through boss.kill). A retry after a
death reloads 'boss' and undoes the override. N 7 ends the run after Olga (the final results; no next fight) and N 6 takes
another fade branch: a warning is printed for them. The mod refuses boss.fight once the lobby
session's first epoch has run.
Usage: python3 -I lobby_test.py [--chapter tanker-plant|tanker|plant|bossraiden|bosssnake] [--diff 0|1|2] [--fight N] [--ticks N] [--load [--up N] [--area AREA]] [--p2look LABEL] [--p1look LABEL|area]"""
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
BOSS_CH = {"bossraiden": 0, "bosssnake": 1}   # boss menu rows: 0 FIGHT AS RAIDEN, 1 FIGHT AS SNAKE, 2 OPTIONS, 3 EXIT
BOSS_RESIDENT = {"bossraiden": "r_rai_b", "bosssnake": "r_sna_b"}
BOSS_SB10 = {0: 10, 1: 20, 2: 40}   # title proc 0B7FA4: difficulty row -> $SB_10 (state block +0x10)


def log_size(game):
    try: return os.path.getsize(os.path.join(ROOT, game, "plugins", "mgs2coop.log"))
    except OSError: return 0


def log_since(game, since):
    try:
        with open(os.path.join(ROOT, game, "plugins", "mgs2coop.log"), errors="replace") as f:
            f.seek(since); return f.read()
    except OSError: return ""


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

    def ready(self, t=6):
        """The MULTIPLAYER page is on screen and takes input (it draws its frame first)."""
        end = time.time() + t
        while time.time() < end:
            if self.lobby().get("ready"): return True
            time.sleep(0.05)
        print(f"{self.game}: the MULTIPLAYER page did not open", flush=True)
        return False

    def goto_row(self, row):
        self.ready()
        if row == 5 and self.lobby().get("page") == 0: row = 10   # the first page: HOST GAME
        for _ in range(16):
            if self.lobby()["row"] == row: return
            self.pad("DOWN")
        print(f"{self.game}: row {row} not reached: {self.lobby().get('rows')}", flush=True)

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
        if self.lobby().get("page") == 0:   # the host picks it in the lobby (waiting or connected); before that only the bridge does
            self.mod.call("lobby.pickP1Look", {"label": label}); return self.lobby().get("p1look") == label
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
        """0: the first MULTIPLAYER page (HOST GAME there); 1: its JOIN GAME page."""
        self.ready()
        pg = self.lobby().get("page")
        if mode == 1 and pg == 0: self.goto_row(11); self.key(0x0D)
        elif mode == 0 and pg == 1: self.goto_row(12); self.key(0x0D)

    def story(self):
        """The host's lobby on GAME : STORY."""
        self.ready()
        if self.lobby().get("versus"): self.goto_row(0); self.pad("RIGHT")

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


def boss_menu_start(host, a):
    """Host (panel closed, idle main menu): SPECIAL -> BOSS SURVIVAL -> FIGHT AS RAIDEN / SNAKE -> difficulty.
    The main menu opens on LOAD GAME when a save exists (as the NEW GAME path assumes): UP is NEW GAME,
    DOWN x3 is SPECIAL (NEW GAME, LOAD GAME, OPTIONS, SPECIAL, MISSIONS, SNAKE TALES). SPECIAL opens on
    BASIC ACTIONS; BOSS SURVIVAL is 5 rows down (the title script's arg1 5). The boss menu opens on EXIT
    (ctor +0x8C = 3) and DOWN wraps to FIGHT AS RAIDEN, then FIGHT AS SNAKE. The difficulty list opens on
    row 1 (ctor +0xAC = 1): UP for 0, DOWN for 2."""
    ch = BOSS_CH[a.chapter]
    host.story(); host.goto_row(15)   # the lobby's BOSS SURVIVAL opens the boss menu itself
    host.shot("special_boss")
    host.pad("CONFIRM"); time.sleep(3)
    for _ in range(1 + ch): host.pad("DOWN")
    host.shot("boss_menu")
    host.pad("CONFIRM"); time.sleep(1.0)
    if a.diff == 0: host.pad("UP")
    elif a.diff == 2: host.pad("DOWN")
    host.shot("boss_diff")
    host.pad("CONFIRM")
    for _ in range(30):
        time.sleep(1)
        lb, st = host.lobby(), host.mod.call("ls.state")
        if lb["state"] == 4 or st.get("active"): return True
    print(f"FAILED: the host did not start Boss Survival (lobby state {host.lobby()['state']}, area {host.state().get('area')}); "
          "see the lobbytest_mainmenu_special / special_boss / boss_menu / boss_diff shots")
    return False


def boss_checks(host, guest, a, logpos):
    """Both copies have a player. Exit codes: 7 not the same first fight / resident / boss flag,
    8 different worlds, 9 no P2, 10 different difficulty / options / fight index."""
    want_res = BOSS_RESIDENT[a.chapter]
    cs = (host, guest)
    ss = [c.state() for c in cs]
    for c, s in zip(cs, ss): print(f"{c.game}: area {s['area']} resident {s['resident']}", flush=True)
    if ss[0]["area"] != ss[1]["area"] or ss[0]["area"] in ("", "n_title"):
        print(f"FAILED: not the same first fight (host {ss[0]['area']}, guest {ss[1]['area']})"); return 7
    print(f"first fight area: {ss[0]['area']} (stage 'boss'; the plan expected 'boss' or 'w00b')", flush=True)
    if any(s["resident"] != want_res for s in ss):
        print(f"FAILED: resident {[s['resident'] for s in ss]}, expected {want_res}"); return 7
    # the boss flag is set from inside the map setup: give it a moment
    for _ in range(20):
        bs = [c.mod.call("ls.state").get("boss", {}) for c in cs]
        if all(b.get("statusBit") for b in bs): break
        time.sleep(0.5)
    for c, b in zip(cs, bs):
        print(f"{c.game}: boss {b}", flush=True)
    if not all(b.get("statusBit") for b in bs):
        print("FAILED: GM_GameStatus bit 24 (STATE_BOSS_SURVIVAL) not set on both"); return 7
    # the world check: the guest compares at its tick 0 (ls_guest_apply)
    for _ in range(40):
        gst = guest.mod.call("ls.state")
        if gst["world"] != "00000000" and gst["peerWorld"] != "00000000": break
        time.sleep(0.5)
    hst = host.mod.call("ls.state")
    print(f"world: guest {gst['world']} ({gst['area']}), host's {gst['peerWorld']} ({gst['peerArea']}); host {hst['world']}; off host {hst['off']} guest {gst['off']}", flush=True)
    if gst["world"] != gst["peerWorld"] or gst["off"] or hst["off"]:
        print("FAILED: the world check refused (Risk A: diff the blocks with tools/state_diff.py; Risk B: compare the fight index above)"); return 8
    # the fight index after the world check: a --fight override is put in at the epoch start, before the
    # world id (host: ls_epoch_begin, guest: ls_guest_apply); wait until neither copy still has it pending
    for _ in range(20 if a.fight is not None else 1):
        bs = [c.mod.call("ls.state").get("boss", {}) for c in cs]
        if all(b.get("fightOvr", -1) == -1 for b in bs): break
        time.sleep(0.5)
    if bs[0].get("sb10") != bs[1].get("sb10") or bs[0].get("sb10") != BOSS_SB10[a.diff]:
        print(f"FAILED: $SB_10 host {bs[0].get('sb10')} guest {bs[1].get('sb10')}, expected {BOSS_SB10[a.diff]} for --diff {a.diff}"); return 10
    if bs[0].get("opt") != bs[1].get("opt"):
        print(f"FAILED: option bits (blk+6 & 0x2EC) host {bs[0].get('opt'):04X} guest {bs[1].get('opt'):04X}"); return 10
    if bs[0].get("fight") != bs[1].get("fight"):
        print(f"FAILED: fight index $V0_1512 host {bs[0].get('fight')} guest {bs[1].get('fight')} (Risk B)"); return 10
    if a.fight is not None and bs[0].get("fight") != a.fight:
        print(f"FAILED: fight index $V0_1512 {bs[0].get('fight')} on both, --fight {a.fight} was set "
              f"(override pending host {bs[0].get('fightOvr')} guest {bs[1].get('fightOvr')}, put in host {bs[0].get('fightOvrDone')} guest {bs[1].get('fightOvrDone')}; "
              "see the 'boss: fight index' log lines)"); return 10
    if a.fight is not None and any(b.get("fightOvrDone") != a.fight for b in bs):
        print(f"FAILED: the --fight {a.fight} override was not put in on both (host {bs[0].get('fightOvrDone')}, guest {bs[1].get('fightOvrDone')})"); return 10
    print(f"fight index $V0_1512 {bs[0].get('fight')} on both; $V0 hash host {bs[0].get('v0hash')} guest {bs[1].get('v0hash')}"
          f"{'' if bs[0].get('v0hash') == bs[1].get('v0hash') else ' (differ: other GCL variables are not the same; watch the later fights)'}", flush=True)
    for c in cs: c.shot("bossstart")
    # P2: spawn tick 60, held through the stage card / scenes or until P1 has been free for 20 ticks (at most 900 more)
    t0, last = time.time(), 0
    while time.time() - t0 < a.p2wait:
        sts = [c.mod.call("ls.state") for c in cs]
        if all(st["p2"] for st in sts): break
        if time.time() - last > 5:
            last = time.time()
            print("  waiting for P2: " + "; ".join(f"{c.game} tick {st['tick']} active {st['active']} sceneHeld {st['sceneHeld']} entryHeld {st['entryHeld']} "
                                                  f"p1FreeTicks {st['p1FreeTicks']} held {st['held']} {st['holdReason']}" for c, st in zip(cs, sts)), flush=True)
        time.sleep(0.5)
    sts = [c.mod.call("ls.state") for c in cs]
    for c in cs: c.shot("p2spawn")
    if not all(st["p2"] for st in sts):
        print(f"FAILED: P2 not built on both after {a.p2wait:.0f} s (host {bool(sts[0]['p2'])}, guest {bool(sts[1]['p2'])})"); return 9
    print(f"P2 built on both at tick host {sts[0]['tick']} guest {sts[1]['tick']}", flush=True)
    for c in cs:
        for ln in log_since(c.game, logpos[c.game]).splitlines():
            if "P2 spawn: Boss Survival" in ln or "boss survival: " in ln or "lockstep: P2 spawn" in ln or "lockstep: REFUSED" in ln or "lockstep: world" in ln or "boss: fight index" in ln:
                print(f"{c.game} log: {ln.strip()}", flush=True)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--chapter", default="plant", choices=sorted(CHAPTER_ROW) + sorted(BOSS_CH))
    ap.add_argument("--diff", type=int, default=1, choices=(0, 1, 2), help="Boss Survival difficulty row (the list opens on row 1)")
    ap.add_argument("--fight", type=int, default=None, choices=range(8), metavar="0..7",
                    help="boss chapters: the fight index $V0_1512 for this start (bridge boss.fight on the host before the boss menu, "
                    "put in on both copies at the first fight's epoch start); the first stage is still Olga's ('boss'): "
                    "--fight N-1 then boss_reach.py --fight N reaches fight N, see the docstring")
    ap.add_argument("--p2wait", type=float, default=90, help="Boss Survival: seconds to wait for P2's spawn after both players exist")
    ap.add_argument("--connected", action="store_true", help="skip the connection steps")
    ap.add_argument("--ticks", type=int, default=600, help="lockstep ticks to watch after P2 spawns")
    ap.add_argument("--p2look", default="any", help="look label the guest picks in the P2 LOOK row's list (see the bridge's lobby.looks, e.g. dvr sna tng gtk; "
                    "empty: P1's look; random: the panel's RANDOM; any (default): this test picks one of the tested looks at random, for coverage)")
    ap.add_argument("--load", action="store_true", help="the host loads its newest save (LOAD GAME) instead of NEW GAME")
    ap.add_argument("--pick", action="store_true", help="with --load: stop on the open load list so a person picks the save")
    ap.add_argument("--up", type=int, default=0, help="with --load: press UP N times in the load list before the confirm (unverified direction; see the loadlist_cursor shot)")
    ap.add_argument("--area", default="", help="with --load: the area the host's save must load (e.g. w14a); fail otherwise")
    ap.add_argument("--p1look", default=None, help="P1 LOOK (TEST): the label the host picks in its P1 LOOK list (lobby.looks with p1; 'area': the area's model). "
                    "Default: leave the host's setting as it is")
    a = ap.parse_args()
    if a.p1look == "area": a.p1look = ""
    boss = a.chapter in BOSS_CH
    host, guest = Copy("game"), Copy("game2")
    logpos = {c.game: log_size(c.game) for c in (host, guest)}
    if a.p2look == "any":
        import random
        a.p2look = random.choice([lk["label"] for lk in guest.looks() if lk["tested"]])
        print(f"P2 look for this run (random): '{a.p2look}'", flush=True)
    for c in (host, guest):
        if not c.lobby()["idle"]:
            print(f"{c.game} is not on the idle main menu"); return 1
    if not a.connected:   # (--connected: the copies are in a session on the title already, the host's panel open, the menu on LOAD GAME: after a versus match)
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
    # host: NEW GAME / LOAD GAME / BOSS SURVIVAL from the lobby, chapter, then default options until the game starts
    if not host.lobby()["open"]: host.key(0x77)
    host.story()
    if a.load:   # the load list opens on the newest save (--up N: N presses of UP)
        host.goto_row(14); host.pad("CONFIRM"); time.sleep(4)
        if a.pick:
            host.shot("loadlist_pick"); print("load list open on the host: pick the save there", flush=True); return 0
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
    elif boss:
        if a.fight is not None:
            try:
                r = host.mod.call("boss.fight", {"n": a.fight})
            except Exception as e:   # an older build without the command, or lockstep running
                print(f"FAILED: boss.fight {a.fight} on the host: {e}"); return 1
            print(f"host fight index override {r.get('new')} asked for (boss.fight; $V0_1512 now {r.get('old')}): "
                  f"put in on both copies at the first fight's epoch start{'; the first stage is still Olga' if a.fight else ''}", flush=True)
            if a.fight == 7:
                print("WARNING: --fight 7 ends the Boss Survival run after Olga (final results, no next fight)", flush=True)
            elif a.fight == 6:
                print("WARNING: --fight 6 takes the Olga stage's other fade branch after her results", flush=True)
        if not boss_menu_start(host, a): return 1
    else:
        host.goto_row(13); host.pad("CONFIRM"); time.sleep(3)
        for _ in range(CHAPTER_ROW[a.chapter]): host.pad("DOWN")
        for i in range(8):
            host.pad("CONFIRM"); time.sleep(2)
            if host.lobby()["state"] == 4: break
    time.sleep(1)
    show("load" if a.load else "boss survival" if boss else "new game", (host, guest))
    # STARTING (state 4) is brief: the guest started if it reached it or its lockstep / area moved on
    started = False
    for _ in range(20):
        lb, st = guest.lobby(), guest.mod.call("ls.state")
        if lb["state"] == 4 or st.get("active") or guest.state().get("area") not in (None, "", "n_title"):
            started = True; break
        time.sleep(0.5)
    if not started:
        print("FAILED: the guest did not start"); return 6 if boss else 1
    if boss:
        time.sleep(1)
        hl, gl = log_since("game", logpos["game"]), log_since("game2", logpos["game2"])
        sent = [ln for ln in hl.splitlines() if "lobby: BOSS SURVIVAL (" in ln]
        got = [ln for ln in gl.splitlines() if "lobby: starting the host's BOSS SURVIVAL" in ln]
        print(f"host log: {sent[-1].strip() if sent else 'no BOSS SURVIVAL send line'}", flush=True)
        print(f"guest log: {got[-1].strip() if got else 'no BOSS SURVIVAL start line'}", flush=True)
        for ln in gl.splitlines():
            if "boss fight index" in ln or "fight index override" in ln: print(f"guest log: {ln.strip()}", flush=True)
        if not sent or not got:
            print("FAILED: the Boss Survival start was not sent / applied (see the lobby log lines)"); return 6
    time.sleep(3)
    for c in (host, guest): c.shot("intro")
    # advance the intro with the host's confirm presses until both have a player
    for i in range(120):
        s1, s2 = host.state(), guest.state()
        if s1["work"] != "0" and s2["work"] != "0": break
        if i % 10 == 0: print(f"intro {i}: host {s1['area']} guest {s2['area']}", flush=True)
        # Start skips cinematics, triangle a codec call, confirm advances its lines; a skip needs both players' votes (skipvote), so the guest presses too
        for b in ("START" if i % 2 == 0 else "CONFIRM", "TRIANGLE"):
            for c in (host, guest):   # no wait: during a load the pad parser stands still, which used to end this test
                try: c.re.call("pad.raw", {"buttons": f"{bot.padbits(b):X}", "frames": 8, "lx": 128, "ly": 128, "wait": False})
                except Exception as e: print(f"intro {i}: {c.game}: {e}", flush=True)
            time.sleep(0.6)
    print(f"in game: host {host.state()} guest {guest.state()}", flush=True)
    if boss:
        rc = boss_checks(host, guest, a, logpos)
        if rc: return rc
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
    if boss:
        for c, st in zip((host, guest), sts):
            b = st.get("boss", {})
            print(f"{c.game}: after the watch: epoch {st['epoch']} tick {st['tick']} desyncTick {st['desyncTick']} fight {b.get('fight')} p2 {'yes' if st['p2'] else 'no'}", flush=True)
        ok = ok and all(st["desyncTick"] == -1 and st["p2"] for st in sts)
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
