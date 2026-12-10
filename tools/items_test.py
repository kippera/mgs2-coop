#!/usr/bin/env python3
"""Per-player item checks on two copies in a lobby session (lockstep running). For each test: give the
weapon/item on the same tick on both copies (ls.give; the reply must say queued; a model the area
lacks makes the give refused at the tick, a FAIL on the count), check the counts on both copies
(ls.inv), equip it through that player's menu (bot pad on its copy), check the equipped ids, then record both copies' camera slots, P1/P2 equipped
ids and life, mismatches, and a screenshot of each copy (local/shots/items_<test>_<copy>.png).
Gear is given to P1 (who 1): the inventory rule (inv_mirror) gives it to P2 on the same tick; then P2
equips / checks / unequips it, then P1. The ration (a consumable) is given to one player only and must
not reach the other.
Usage: python3 -I items_test.py [--force] TEST [TEST ...]   (nvg therm bdu ration stinger psg1 dmic nikita)
--force: give gear even when its model is not loaded (ls.give force:1; the model guard then skips the
build: check the log for 'modelguard:')."""
import os, re, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot
from lobby_test import Copy

H, G = Copy("game"), Copy("game2")
ROOT = bot.ROOT
L2, R2, R1, L1, SQUARE, UP = 0x1, 0x2, 0x8, 0x4, 0x80, 0x1000
FORCE = False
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
    return {"weapon": struct.unpack("<i", b[0xB90:0xB94])[0], "item": struct.unpack("<i", b[0xBB4:0xBB8])[0], "life": struct.unpack("<h", ra(c, w + 0x8D2, 2))[0]}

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

def pad(c, buttons, frames, lx=128, ly=128, wait=True, after=6):
    c.re.call("pad.raw", {"buttons": "%X" % buttons, "frames": frames, "lx": lx, "ly": ly, "wait": wait, "after": after})

def equip(who, kind, idn):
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
        report(f"{name} P{who} R1"); shot(f"{name}_p{who}_fp")
        time.sleep(1.5)
    return act

def nikita_fire(who):
    c = H if who == 1 else G
    pad(c, SQUARE, 8); time.sleep(1.0)   # fire
    report(f"nikita P{who} fired"); shot(f"nikita_p{who}_fired")
    pad(c, 0, 60, lx=255, wait=False); time.sleep(1.2)   # steer with that player's stick
    report(f"nikita P{who} steering"); shot(f"nikita_p{who}_steer")
    time.sleep(4); report(f"nikita P{who} after missile")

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

TESTS = {
    "nvg":     lambda: gear("nvg", "item", 12, 1),
    "therm":   lambda: gear("therm", "item", 13, 1),
    "bdu":     lambda: gear("bdu", "item", 6, 1, raiden_only=True),
    "ration":  ration,
    "stinger": lambda: gear("stinger", "weapon", 7, 20, first_person("stinger")),
    "psg1":    lambda: gear("psg1", "weapon", 4, 20, first_person("psg1")),
    "dmic":    lambda: gear("dmic", "weapon", 12, 1, first_person("dmic")),
    "nikita":  lambda: gear("nikita", "weapon", 6, 10, nikita_fire),
}

if __name__ == "__main__":
    args = sys.argv[1:]
    if "--force" in args: FORCE = True; args.remove("--force")
    for name in args:
        print(f"===== {name}", flush=True)
        try: TESTS[name]()
        except Exception as ex: check(f"{name} ran", False, f"ERROR {type(ex).__name__}: {ex}")
    bad = [w for w, ok in RESULTS if not ok]
    print(f"===== {len(RESULTS) - len(bad)}/{len(RESULTS)} checks passed" + (f"; failed: {bad}" if bad else ""), flush=True)
    if not RESULTS: print("===== FAIL: nothing was checked", flush=True)
    sys.exit(1 if bad or not RESULTS else 0)
