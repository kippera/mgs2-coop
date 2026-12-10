#!/usr/bin/env python3
"""Per-player item checks on two copies in a lobby session (lockstep running). For each test: give the
weapon/item on the same tick on both copies (ls.give; the reply must say queued; a model the area
lacks makes the give refused at the tick, a FAIL on the count), check the counts on both copies
(ls.inv), equip it (ls.equip on the same tick on both copies; --menu: through that player's menu with
the bot pad on its copy, which cannot reach gear in a sub-menu such as the NVG, Stinger or Nikita),
check the equipped ids, then record both copies' camera slots, P1/P2 equipped ids and life,
mismatches, and a screenshot of each copy (local/shots/items_<test>_<copy>.png).
Gear is given to P1 (who 1): the inventory rule (inv_mirror) gives it to P2 on the same tick; then P2
equips / checks / unequips it, then P1. The ration (a consumable) is given to one player only and must
not reach the other.
nikita: each player fires (Square) and steers alone, then both at once; diag.nikita must show each
missile with its own player's pad (P2: pad 1) and camera slot (P2: slot 1, adopted as P2's helper),
the other player's sticks must not turn it, and its own player's stick must; each player's index
([0x17DF7E8]: P1 0, P2 1) must not change, and once the missile is gone the player must not stay in
the steering state.
hfblade (Raiden only): the HF blade's models (hfb_mt, hfb_sub_mt, hfb_mineuchi_mt, hfb_mineuchi_sub_mt)
are not in the Plant's resident, and weapon 13 also needs its ctor in the weapon table ([0x97E798]),
which only the stage's blade plugin (0x519D30) writes: the Plant never runs it. First both copies must
agree on the plugin state (diag.gear "blade"); with ctor 0 a give of weapon 13 must be refused at the
tick ("blade plugin (0x519D30) not run") and the test stops as BLOCKED (a failed check: the blade cannot
be built there). With the ctor set: a give before the load must be refused at the tick (count unchanged);
both copies must read the set's files (ls.gearload dry:1), then ls.gearload switches the set "hfb" on
at one tick on both copies (diag.gear: all four models in each cache, "gear hfb: loaded into" in both
logs); then the usual give / equip for P2 then P1, each swinging once with Square: the blade actor
(work+0xB98) must exist on both copies and both copies must agree on both players' equipped ids, life
and blade; 0 mismatching ticks. The set is switched off at the end (what the area holds stays until
the next area change). The area-change reload (tick p2cv2tick of each epoch) is not covered: walk
through a door with the set on and check "gear hfb (model tick)" in both logs.
Usage: python3 -I items_test.py [--force] [--menu] TEST [TEST ...]   (nvg therm bdu ration stinger psg1 dmic nikita hfblade)
--force: give and equip gear even when its model is not loaded (ls.give / ls.equip force:1; the model
guard then skips the build: check the log for 'modelguard:').
--menu: equip through the player's menu (bot pad) instead of ls.equip."""
import os, re, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot
from lobby_test import Copy

H, G = Copy("game"), Copy("game2")
ROOT = bot.ROOT
L2, R2, R1, L1, SQUARE, UP = 0x1, 0x2, 0x8, 0x4, 0x80, 0x1000
FORCE = False
MENU = False
RESULTS = []

def check(what, ok, detail=""):
    RESULTS.append((what, ok))
    print(f"{'PASS' if ok else 'FAIL'}: {what} {detail}", flush=True)
    return ok

def p2_addr(copy):
    txt = open(os.path.join(ROOT, copy, "plugins", "mgs2coop.log"), errors="replace").read()
    m = re.findall(r"P2 spawn: ctor \S+ name \S+ model \S+ index \d+ -> actor ([0-9a-fA-F]+)", txt)
    return int(m[-1], 16) if m else 0

def ra(c, a, n): return bytes.fromhex(c.re.call("re.readabs", {"addr": "%X" % a, "size": n})["hex"].replace(" ", ""))
def rd(c, rva, n): return bytes.fromhex(c.re.call("re.read", {"rva": "%08X" % rva, "size": n})["hex"].replace(" ", ""))
def p1_work(c): return struct.unpack("<Q", rd(c, 0x17DF780, 8))[0]

def equipped(c, who):
    w = p1_work(c) if who == 1 else p2_addr(c.game)
    if not w: return None
    b = ra(c, w, 0xBC0)
    return {"weapon": struct.unpack("<i", b[0xB90:0xB94])[0], "item": struct.unpack("<i", b[0xBB4:0xBB8])[0], "life": struct.unpack("<h", ra(c, w + 0x8D2, 2))[0],
            "built": struct.unpack("<Q", b[0xB98:0xBA0])[0] != 0}   # a weapon actor exists (work+0xB98)

def inv(kind, idn):
    """ls.inv on both copies (they must agree): counts of that id and the equipped ids from the blocks."""
    a, b = (c.mod.call("ls.inv", {"kind": kind, "id": idn}) for c in (H, G))
    keys = ("p1", "p2", "p1Weapon", "p1Item", "p2Weapon", "p2Item")
    if any(a.get(k) != b.get(k) for k in keys):
        check(f"ls.inv {kind} {idn} same on both copies", False, f"host {a} guest {b}")
    return a

def owned(kind, n): return n is not None and (n != -1 if kind == "weapon" else n > 0)

def tick_both():
    return max(H.mod.call("ls.state")["tick"], G.mod.call("ls.state")["tick"])

def wait_tick(t, limit=10):
    end = time.time() + limit
    while time.time() < end:
        if min(H.mod.call("ls.state")["tick"], G.mod.call("ls.state")["tick"]) > t + 2: return True
        time.sleep(0.25)
    return False

def give(who, kind, idn, count):
    """Gives on the same tick on both copies; True when both queued it, the tick passed and the count
    reached that player (ls.inv). Whether the model is loaded is decided at the tick (the same on both
    copies), so a missing model in the reply is only a warning; a give dropped at the tick shows as an
    unchanged count and is a FAIL."""
    before = inv(kind, idn)
    t = tick_both() + 45
    rep = [c.mod.call("ls.give", {"who": who, "kind": kind, "id": idn, "count": count, "tick": t, "force": 1 if FORCE else 0}) for c in (H, G)]
    print(f"give P{who} {kind} {idn} x{count} at tick {t}: host {rep[0]} | guest {rep[1]}", flush=True)
    if rep[0].get("queued") != rep[1].get("queued"):
        check(f"give {kind} {idn}: same answer on both copies", False); return False
    if not rep[0].get("queued"):
        check(f"give {kind} {idn} queued", False, f"refused: {rep[0].get('reason')} (model {rep[0].get('model')})")
        return False
    for c, r in zip((H, G), rep):
        if str(r.get("model", "ok")).startswith("missing"):
            print(f"WARNING: give {kind} {idn}: {c.game} reports model {r.get('model')} (decided at tick {t})", flush=True)
    check(f"give {kind} {idn} queued", True, f"(model {rep[0].get('model')})")
    if not wait_tick(t): check(f"give {kind} {idn}: tick {t} reached", False); return False
    time.sleep(0.3)
    after = inv(kind, idn)
    return check(f"give {kind} {idn}: applied to P{who} at the tick", after.get(f"p{who}") == count,
                 f"(P{who} {before.get(f'p{who}')} -> {after.get(f'p{who}')}; a model missing at the tick refuses it, see the log)")

def pad(c, buttons, frames, lx=128, ly=128, wait=True, after=6, rx=128, ry=128):
    c.re.call("pad.raw", {"buttons": "%X" % buttons, "frames": frames, "lx": lx, "ly": ly, "rx": rx, "ry": ry, "wait": wait, "after": after})

def equip(who, kind, idn):
    return equip_menu(who, kind, idn) if MENU else equip_cmd(who, kind, idn)

def equip_cmd(who, kind, idn):
    """ls.equip on the same tick on both copies (what the menus' setters do; id 0 unequips). Ownership
    and the model are checked at the tick (unless --force): a refusal shows as an unchanged id."""
    t = tick_both() + 45
    rep = [c.mod.call("ls.equip", {"who": who, "kind": kind, "id": idn, "tick": t, "force": 1 if FORCE else 0}) for c in (H, G)]
    print(f"equip P{who} {kind} {idn} at tick {t}: host {rep[0]} | guest {rep[1]}", flush=True)
    if rep[0].get("queued") != rep[1].get("queued") or not rep[0].get("queued"):
        check(f"equip P{who} {kind} {idn} queued on both copies", False, f"(host {rep[0]}, guest {rep[1]})")
        return equipped(H if who == 1 else G, who)
    if not wait_tick(t): check(f"equip {kind} {idn}: tick {t} reached", False)
    time.sleep(0.5)   # the player's handler (0x526B00 / 0x526D10) rebuilds the actor in the next update
    return equipped(H if who == 1 else G, who)

def equip_menu(who, kind, idn):
    # One step per open/close: P2's choice is applied only after its menu closes (the menu stays
    # lent to P2 until it is idle), so the equipped id can only be checked with the menu closed.
    c = H if who == 1 else G
    menu = L2 if kind == "item" else R2
    for step in range(14):
        e = equipped(c, who)
        if e and e[kind] == idn: return e
        # the menu button stays held through the press (after=0: no released frames between the
        # steps); with it held, one up moves one item (owner)
        pad(c, menu, 30, after=0); pad(c, menu | UP, 6, after=0); pad(c, menu, 10, after=0); pad(c, 0, 12)
        time.sleep(1.2)
    e = equipped(c, who)
    print(f"equip: P{who} {kind} {idn} not reached after 14 steps (now {e})", flush=True)
    return e

def check_equipped(who, kind, idn, tag):
    """The equipped id in the player's work on both copies and in the state block (ls.inv)."""
    time.sleep(0.5)
    eh, eg = equipped(H, who), equipped(G, who)
    iv = inv(kind, idn)
    blk = iv.get(f"p{who}{'Weapon' if kind == 'weapon' else 'Item'}")
    ok = bool(eh and eg and eh[kind] == idn and eg[kind] == idn and blk == idn)
    return check(f"{tag}: P{who} {kind} {idn} equipped", ok, f"(host work {eh}, guest work {eg}, block {blk})")

def slots(c):
    v = c.mod.call("cam.slots"); return v["slot0"].get("chosen"), v["slot1"].get("chosen")

def shot(tag):
    for c in (H, G):
        bmp = os.path.join(bot.SHOTS, f"items_{tag}_{c.game}.bmp"); c.re.call("game.screenshot", {"path": bot.winpath(bmp)})
        bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5); os.remove(bmp)

def report(tag, extra=""):
    st, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    print(f"{tag}: P1 {equipped(H, 1)} P2(host) {equipped(H, 2)} P2(guest) {equipped(G, 2)} | slots host {slots(H)} guest {slots(G)} | "
          f"mismatches host {st['mismatches']} guest {sg['mismatches']} session {st.get('session')} {extra}", flush=True)

def item_prims(tag):
    """diag.itemprims on both copies: each player's item screen prims (flags), thermal filters and the
    thermal render word; P2's relabelled HUD layouts. The flags are what the game left (the per-screen
    changes are made only around each draw)."""
    for c in (H, G):
        try: print(f"{tag}: {c.game} item prims {c.mod.call('diag.itemprims')}", flush=True)
        except Exception as ex: print(f"{tag}: {c.game} diag.itemprims failed: {ex}", flush=True)

def mismatches(): return H.mod.call("ls.state")["mismatches"] + G.mod.call("ls.state")["mismatches"]

def unequip(who, kind):
    equip(who, kind, 0)
    check_equipped(who, kind, 0, "unequip")

def gear(name, kind, idn, count, action=None, raiden_only=False):
    """Give to P1; the gain rule must give it to P2 on the same tick; then P2 equips / checks /
    unequips, then P1. action(who) runs with the gear equipped (first person, firing...)."""
    m0 = mismatches()
    before = inv(kind, idn)
    if raiden_only and before.get("set") != "Raiden":
        print(f"{name}: SKIP (Raiden only; the active set is {before.get('set')})", flush=True); return
    if not give(1, kind, idn, count): return
    after = inv(kind, idn)
    check(f"{name}: P1 owns it", owned(kind, after["p1"]), f"(P1 {before['p1']} -> {after['p1']})")
    check(f"{name}: P2 got it on the same tick (gain rule)", owned(kind, after.get("p2")), f"(P2 {before.get('p2')} -> {after.get('p2')})")
    for who in (2, 1):
        e = equip(who, kind, idn)
        if check_equipped(who, kind, idn, name):
            report(f"{name} P{who} equipped")
            item_prims(f"{name} P{who} equipped")
            if action: action(who)
            shot(f"{name}_p{who}")
        time.sleep(1.0)
        unequip(who, kind)
        report(f"{name} P{who} after")
    check(f"{name}: no mismatching ticks", mismatches() == m0, f"({m0} -> {mismatches()})")

def first_person(name):
    def act(who):
        c = H if who == 1 else G
        pad(c, R1, 120, wait=False); time.sleep(1.2)   # first person held (should be forced anyway)
        report(f"{name} P{who} R1"); item_prims(f"{name} P{who} R1"); shot(f"{name}_p{who}_fp")
        time.sleep(1.5)
    return act

def nik(c):
    """diag.nikita on one copy: {'p1': {...}, 'p2': {...}}; a player without a missile has missile 0000..."""
    return c.mod.call("diag.nikita")

def has_missile(d): return bool(d) and d.get("index") is not None

def nik_both(tag):
    dh, dg = nik(H), nik(G)
    print(f"{tag}: diag.nikita host {dh}", flush=True)
    print(f"{tag}: diag.nikita guest {dg}", flush=True)
    return dh, dg

def angles(d): return (d.get("yaw"), d.get("pitch"))

def nikita_checks(who, dh, dg, tag):
    """The missile of player `who`: on both copies, with that player's pad and camera slot (P2: pad 1
    0x167D738, slot 1, adopted as P2's helper, index 0 for P2's swapped state slot)."""
    ok = True
    for c, d in (("host", dh), ("guest", dg)):
        m = d.get(f"p{who}", {})
        ok &= check(f"{tag}: P{who}'s missile exists on the {c}", has_missile(m), f"({m})")
        if not has_missile(m): continue
        want_pad, want_slot = ("167D710", 0) if who == 1 else ("167D738", 1)
        check(f"{tag}: P{who}'s missile reads pad {want_pad} on the {c}", m.get("pad") == want_pad, f"(pad {m.get('pad')})")
        check(f"{tag}: P{who}'s missile camera in slot {want_slot} on the {c}", m.get("camSlot") == want_slot, f"(slot {m.get('camSlot')})")
        check(f"{tag}: P{who}'s missile index 0 on the {c}", m.get("index") == 0, f"(index {m.get('index')})")
        check(f"{tag}: P{who}'s state slot says flying on the {c}", m.get("state7E4") in (1, 2), f"(state {m.get('state7E4')})")
        check(f"{tag}: P{who}'s player index still {who - 1} on the {c}", m.get("playerIndex") == who - 1, f"(index {m.get('playerIndex')})")
        if who == 2:
            check(f"{tag}: P2's missile adopted (runs with P2's globals) on the {c}", m.get("adopted") is True)
            check(f"{tag}: P2's missile camera not chosen by P1's slot 0 on the {c}", m.get("chosenBySlot0") is not True)
    return ok

def nikita_fire(who):
    c, other = (H, G) if who == 1 else (G, H)
    before = nik_both(f"nikita P{who} before")
    # fire (Square): held = aim (launcher event 1), the release fires (event 2, the player's Nikita
    # action 0x51D160); P2's press goes in through the guest's pad (pad 1 in both copies)
    pad(c, SQUARE, 8); time.sleep(1.0)
    dh, dg = nik_both(f"nikita P{who} fired")
    report(f"nikita P{who} fired"); shot(f"nikita_p{who}_fired")
    if not nikita_checks(who, dh, dg, f"nikita P{who}"): return
    o = 3 - who
    check(f"nikita P{who}: no missile appeared for P{o}", has_missile(before[0].get(f"p{o}", {})) or not has_missile(dh.get(f"p{o}", {})))
    # The other player's sticks must not steer this missile (both sticks, both directions held).
    a0 = angles(nik(c)[f"p{who}"])
    pad(other, 0, 40, lx=255, ly=0, rx=255, ry=0); time.sleep(0.3)
    a1 = angles(nik(c)[f"p{who}"])
    check(f"nikita P{who}: P{o}'s sticks do not steer P{who}'s missile", a0 == a1, f"({a0} -> {a1})")
    # Its own player's left stick, then right stick (the steering reads pad +0x14/+0x15; which stick
    # those bytes are is not verified): one of them must turn the missile.
    pad(c, 0, 40, lx=255, ly=0); time.sleep(0.3)
    a2 = angles(nik(c)[f"p{who}"])
    report(f"nikita P{who} steering left stick", f"angles {a1} -> {a2}"); shot(f"nikita_p{who}_steer")
    pad(c, 0, 40, rx=255, ry=0); time.sleep(0.3)
    a3 = angles(nik(c)[f"p{who}"])
    report(f"nikita P{who} steering right stick", f"angles {a2} -> {a3}")
    check(f"nikita P{who}: P{who}'s stick steers the missile", a1 != a2 or a2 != a3, f"(left {a1} -> {a2}, right {a2} -> {a3})")
    time.sleep(4)
    dh, dg = nik_both(f"nikita P{who} after missile"); report(f"nikita P{who} after missile")
    for cn, d in (("host", dh), ("guest", dg)):
        p = d.get(f"p{who}", {})
        check(f"nikita P{who}: player index still {who - 1} after the missile on the {cn}", p.get("playerIndex") == who - 1, f"(index {p.get('playerIndex')})")
        if not has_missile(p):   # the missile is gone: the player left the steering state (+0xCA0 6)
            check(f"nikita P{who}: P{who} stopped steering after the missile on the {cn}", p.get("nikState") != 6, f"(state {p.get('nikState')})")

def log_has(copy, pattern):
    txt = open(os.path.join(ROOT, copy, "plugins", "mgs2coop.log"), errors="replace").read()
    return re.findall(pattern, txt)

def nikita():
    """P2 then P1 fire and steer alone (gear), then both at once: two missiles, each with its own
    player's camera slot and pad."""
    for c in (H, G):
        m = log_has(c.game, r"nikita: P2 launcher / missile hooks (\d+)/(\d+)")
        check(f"nikita hooks installed on {c.game}", bool(m) and m[-1][0] == m[-1][1], f"({m[-1] if m else 'no log line'})")
    gear("nikita", "weapon", 6, 10, nikita_fire)
    for c in (H, G):
        check(f"nikita: P2's missile adopted on {c.game} (log)", bool(log_has(c.game, r"P2 equip adopt: \+3000 actor \S+ update 4EA050")))
    m0 = mismatches()
    for who in (1, 2): equip(who, "weapon", 6)
    if not all([check_equipped(who, "weapon", 6, "nikita both") for who in (1, 2)]): return
    pad(H, SQUARE, 8, wait=False); pad(G, SQUARE, 8); time.sleep(1.0)
    dh, dg = nik_both("nikita both fired")
    report("nikita both fired"); shot("nikita_both")
    nikita_checks(1, dh, dg, "nikita both"); nikita_checks(2, dh, dg, "nikita both")
    pad(H, 0, 40, lx=0, rx=0, wait=False); pad(G, 0, 40, lx=255, rx=255); time.sleep(0.3)
    nik_both("nikita both steering"); report("nikita both steering"); shot("nikita_both_steer")
    time.sleep(4); nik_both("nikita both after")
    for who in (2, 1): unequip(who, "weapon")
    check("nikita both: no mismatching ticks", mismatches() == m0, f"({m0} -> {mismatches()})")

def ration():
    """A consumable: given to one player, it must not reach the other."""
    m0 = mismatches()
    for who in (2, 1):
        other = 3 - who
        before = inv("item", 1)
        if not give(who, "item", 1, 2): return
        after = inv("item", 1)
        check(f"ration: P{who} has 2", after[f"p{who}"] == 2, f"(P{who} {before.get(f'p{who}')} -> {after.get(f'p{who}')})")
        check(f"ration: not given to P{other}", after.get(f"p{other}") == before.get(f"p{other}"), f"(P{other} {before.get(f'p{other}')} -> {after.get(f'p{other}')})")
        equip(who, "item", 1)
        if check_equipped(who, "item", 1, "ration"):
            report(f"ration P{who} equipped")
            if who == 2:   # P2 only: lethal damage, the equipped ration should be used (P2's count drops, P1's does not)
                t = tick_both() + 45
                for c in (H, G): c.mod.call("ls.kill", {"who": 2, "tick": t})
                wait_tick(t); time.sleep(2)
                k = inv("item", 1)
                report("ration after lethal damage to P2", f"(rations P1 {k['p1']} P2 {k.get('p2')})")
                check("ration: P1's count unchanged by P2's use", k["p1"] == after["p1"], f"({after['p1']} -> {k['p1']})")
            shot(f"ration_p{who}")
        unequip(who, "item")
    check("ration: no mismatching ticks", mismatches() == m0, f"({m0} -> {mismatches()})")

def gear_state(c, name="hfb"): return c.mod.call("diag.gear").get(name, {})

def gearload(on, name="hfb"):
    """ls.gearload on the same tick on both copies; on: only after both copies read the files (dry:1)."""
    if on:
        dry = [c.mod.call("ls.gearload", {"set": name, "dry": 1}) for c in (H, G)]
        if not check(f"gear {name}: files read on both copies", all(r.get("prepared") for r in dry), f"(host {dry[0]}, guest {dry[1]})"): return False
    t = tick_both() + 45
    rep = [c.mod.call("ls.gearload", {"set": name, "on": 1 if on else 0, "tick": t}) for c in (H, G)]
    print(f"gearload {name} on {on} at tick {t}: host {rep[0]} | guest {rep[1]}", flush=True)
    if not check(f"gear {name} {'on' if on else 'off'} queued on both copies", all(r.get("queued") for r in rep)): return False
    if not wait_tick(t): check(f"gear {name}: tick {t} reached", False); return False
    time.sleep(0.3)
    return True

def blade_swing(who):
    """The blade actor exists for that player on both copies; one Square swing on its own pad; then both
    copies must agree on both players (equipped ids, life, weapon actor present)."""
    c = H if who == 1 else G
    e = [equipped(x, who) for x in (H, G)]
    check(f"hfblade P{who}: blade built on both copies", all(x and x.get("built") for x in e), f"(host {e[0]}, guest {e[1]})")
    m0 = mismatches()
    pad(c, SQUARE, 8); time.sleep(1.5)
    report(f"hfblade P{who} swing"); shot(f"hfblade_p{who}_swing")
    for w in (1, 2):   # life is left to the mismatch count (the copies are read a few ticks apart)
        a, b = equipped(H, w), equipped(G, w)
        same = bool(a and b) and all(a[k] == b[k] for k in ("weapon", "item", "built"))
        check(f"hfblade P{who} swing: both copies agree on P{w}", same, f"(host {a}, guest {b})")
    check(f"hfblade P{who} swing: no mismatching ticks", mismatches() == m0, f"({m0} -> {mismatches()})")

def hfblade():
    m0 = mismatches()
    iv = inv("weapon", 13)
    if iv.get("set") != "Raiden":
        print(f"hfblade: SKIP (Raiden only; the active set is {iv.get('set')})", flush=True); return
    bl = [c.mod.call("diag.gear").get("blade", {}) for c in (H, G)]
    print(f"hfblade: blade plugin host {bl[0]} | guest {bl[1]}", flush=True)
    check("hfblade: both copies agree on the blade plugin's ctor slot", bl[0].get("ctor") == bl[1].get("ctor"), f"(host {bl[0]}, guest {bl[1]})")
    if not bl[0].get("ctor") or not bl[1].get("ctor"):
        # no ctor in the weapon table entry 13: the builder would commit weapon 13 with no actor, so the
        # gear is refused (gear_missing_model) whatever models are loaded; nothing can be built here
        if not owned("weapon", iv.get("p1")) and not FORCE:
            t = tick_both() + 45
            for c in (H, G): c.mod.call("ls.give", {"who": 1, "kind": "weapon", "id": 13, "count": 1, "tick": t})
            wait_tick(t); time.sleep(0.3)
            k = inv("weapon", 13)
            check("hfblade: give refused without the blade plugin", k["p1"] == iv["p1"], f"(P1 {iv['p1']} -> {k['p1']})")
            for c in (H, G):
                check(f"hfblade: {c.game} logged the plugin refusal", bool(log_has(c.game, r"give: refused \(who 1, weapon 13\): blade plugin \(0x519D30\) not run")))
        check("hfblade: BLOCKED (the blade plugin 0x519D30 has not run in this stage: weapon table entry 13 is empty, no blade can be built)", False)
        return
    st = [gear_state(c) for c in (H, G)]
    print(f"hfblade: diag.gear host {st[0]} | guest {st[1]}", flush=True)
    check("hfblade: both caches agree before the load", st[0].get("present") == st[1].get("present"), f"(host {st[0].get('present')}, guest {st[1].get('present')})")
    if st[0].get("all"):
        print("hfblade: this area already has the HF blade's models (no load needed)", flush=True)
    else:
        if not owned("weapon", iv.get("p1")) and not FORCE:   # the missing model refuses the give at the tick
            t = tick_both() + 45
            for c in (H, G): c.mod.call("ls.give", {"who": 1, "kind": "weapon", "id": 13, "count": 1, "tick": t})
            wait_tick(t); time.sleep(0.3)
            k = inv("weapon", 13)
            check("hfblade: give refused before the load", k["p1"] == iv["p1"], f"(P1 {iv['p1']} -> {k['p1']})")
            for c in (H, G):
                check(f"hfblade: {c.game} logged the refusal", bool(log_has(c.game, r"give: refused \(who 1, weapon 13\): model hfb\w* [0-9A-F]+ not loaded")))
        if not gearload(True): return
        st = [gear_state(c) for c in (H, G)]
        print(f"hfblade: diag.gear after the load host {st[0]} | guest {st[1]}", flush=True)
        for c, x in zip((H, G), st):
            check(f"hfblade: all four models in the {c.game} cache", x.get("all") is True and x.get("on") is True, f"({x})")
            check(f"hfblade: {c.game} logged the load", bool(log_has(c.game, r"gear hfb: loaded into \w+")))
    gear("hfblade", "weapon", 13, 1, blade_swing, raiden_only=True)
    if gear_state(H).get("on") or gear_state(G).get("on"): gearload(False)
    check("hfblade: no mismatching ticks", mismatches() == m0, f"({m0} -> {mismatches()})")

TESTS = {
    # goggles: equipped with ls.equip (the NVG sits in a sub-menu); the shots show the overlay and the
    # screen filter, which belong on the wearer's screen only (P2's: the guest, right)
    "nvg":     lambda: gear("nvg", "item", 12, 1, first_person("nvg")),
    "therm":   lambda: gear("therm", "item", 13, 1, first_person("therm")),
    "bdu":     lambda: gear("bdu", "item", 6, 1, raiden_only=True),
    "ration":  ration,
    "stinger": lambda: gear("stinger", "weapon", 7, 20, first_person("stinger")),
    "psg1":    lambda: gear("psg1", "weapon", 4, 20, first_person("psg1")),
    "dmic":    lambda: gear("dmic", "weapon", 12, 1, first_person("dmic")),
    "nikita":  nikita,
    "hfblade": hfblade,   # the models are loaded at run time (ls.gearload) where the resident lacks them
}

if __name__ == "__main__":
    args = sys.argv[1:]
    if "--force" in args: FORCE = True; args.remove("--force")
    if "--menu" in args: MENU = True; args.remove("--menu")
    for name in args:
        print(f"===== {name}", flush=True)
        try: TESTS[name]()
        except Exception as ex: check(f"{name} ran", False, f"ERROR {type(ex).__name__}: {ex}")
    bad = [w for w, ok in RESULTS if not ok]
    print(f"===== {len(RESULTS) - len(bad)}/{len(RESULTS)} checks passed" + (f"; failed: {bad}" if bad else ""), flush=True)
    if not RESULTS: print("===== FAIL: nothing was checked", flush=True)
    sys.exit(1 if bad or not RESULTS else 0)
