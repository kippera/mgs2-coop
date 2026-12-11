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
Before P2 fires alone, P2 walks away from P1 (at the spawn spot next to P1 the Nikita probe blocks
the shot) in short steps, stopping about 1200 units away with its last step pointing away from P1
(else a FAIL and P2 does not fire alone). Right after each shot the missile's course is read and, if
it closes on the other player, its own player steers it away; then the other player's sticks are
moved (P1: right stick only, so P1 does not walk into P2's missile). nikita and stinger first give
each player 5 rations and equip them (a missile hit is survived), unequipped at the end. Mismatches
in these explosion phases are a WARN, not a FAIL, when the guest's log has the tick-20 effect RNG
correction (a known heap-2 nondeterminism, NOTES "Nikita findings").
Then (also alone: nikmouse) the mouse throttle through lockstep (nikmouse): P1 fires, the host pokes
its mouse action (ls.mousepoke, a test aid on that copy only), then the guest; each poke must count
20 moved ticks for its own player on both copies (diag.nikita mouseTicks), the missile's
throttle word must react alike on both copies, and there must be no mismatching tick (the fingerprint
now hashes the missiles); then P2 fires and the guest pokes. --table pokes the PC action slot itself
(the game's own readers see it): a mismatch there points to the player's own first-person mouse
look (not covered; reported, not failed). Then (nikguard) a missile-reacting guard (types 456FC0 /
45A700) notices P2's missile: P2 is placed about 1000 units from it (angles 180 / 135 / 225, the next
one when the guard spots P2), fires, and both copies must show the guard watching it (W+0x3F4 7 /
W+0x3F8 0x56) and ls.state guards missileXchgs / missileWatchP2 > 0; SKIP when the area has no such
guard.
stinger: the Stinger is never fired with R1 held (first person hides its overlay): Square held locks,
its release fires. Each player alone (gear), then both: each holds Square (lock), P1 releases, P2
releases about 0.5 s later while P1's missile flies (before the fix P2's shot was dropped): diag.stinger
must show two missiles (P2's adopted, log "+5000 ... update 4A88E0"), both players' flying bit,
gate and count 1, one round less each (ls.inv); once both missiles are gone, all 0, P2's player
index 1, no mismatching tick; then P2 first. Locks: where the HUDs find a target, each player's lock
must stay its own while the other locks or fires (no target in the area: printed, not failed).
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
Usage: python3 -I items_test.py [--force] [--menu] [--table] TEST [TEST ...]
       (nvg therm bdu ration stinger psg1 dmic nikita hfblade; parts: nikmouse nikguard stingerfire)
--force: give and equip gear even when its model is not loaded (ls.give / ls.equip force:1; the model
guard then skips the build: check the log for 'modelguard:').
--menu: equip through the player's menu (bot pad) instead of ls.equip.
--table: nikmouse also pokes the PC action slot (ls.mousepoke table:1)."""
import math, os, re, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot
from lobby_test import Copy

H, G = Copy("game"), Copy("game2")
ROOT = bot.ROOT
L2, R2, R1, L1, SQUARE, UP = 0x1, 0x2, 0x8, 0x4, 0x80, 0x1000
FORCE = False
MENU = False
TABLE = False
RESULTS = []
WARNS = []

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

def rng_corrected():
    """The guest's log has the tick-20 effect RNG correction: in those runs load-queued work ran a frame
    apart around tick 0 and heap 2 is laid out differently, so an explosion's smoke can end a tick
    apart (NOTES "Nikita findings": known, not fixed)."""
    return bool(log_has(G.game, r"effect RNG at tick 20:"))

def check_mm(what, m0, explosive=False):
    """'no mismatching ticks' since m0. In phases with explosions (explosive: Nikita, Stinger) a run with
    the tick-20 effect RNG correction reports a mismatch as WARN (not counted as failed)."""
    m = mismatches()
    if m != m0 and explosive and rng_corrected():
        WARNS.append(what)
        print(f"WARN: {what} ({m0} -> {m}): known heap-2 nondeterminism (the guest log has the tick-20 effect RNG correction; NOTES Nikita findings)", flush=True)
        return True
    return check(what, m == m0, f"({m0} -> {m})")

def unequip(who, kind):
    equip(who, kind, 0)
    check_equipped(who, kind, 0, "unequip")

def gear(name, kind, idn, count, action=None, raiden_only=False, explosive=False):
    """Give to P1; the gain rule must give it to P2 on the same tick; then P2 equips / checks /
    unequips, then P1. action(who) runs with the gear equipped (first person, firing...). explosive:
    the action makes explosions (see check_mm)."""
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
    check_mm(f"{name}: no mismatching ticks", m0, explosive)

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

def positions():
    s = H.mod.call("ls.state"); return s.get("p1"), s.get("p2")

def dist_xz(a, b): return math.hypot(a[0] - b[0], a[2] - b[2]) if a and b else 0.0

def p2_step_away(want=1200, steps=12):
    """P2 walks away from P1 with the guest's stick (at the spawn spot next to P1 the Nikita probe
    blocks P2's shot), in short steps (8 frames each), stopping as soon as P2 is `want` units from P1:
    one 50-frame hold ran P2 into the dead end of the corridor, where it turned back to face P1, and
    its missile flew down the corridor into P1. Tries the four stick directions; a direction that
    ends nearer P1 is walked back. True only when P2 is far enough and its last step pointed away
    from P1 (Raiden faces the way he walks, so the missile leaves away from P1); otherwise a FAIL,
    and P2 does not fire alone."""
    p1, p2 = positions()
    if not (p1 and p2):
        return check("P2 stepped away from P1 before firing alone", False, f"(positions P1 {p1} P2 {p2})")
    away, last = False, None
    for lx, ly in ((128, 0), (128, 255), (0, 128), (255, 128)):
        p1, p2 = positions()
        d0 = dist_xz(p1, p2)
        n, first, walled = 0, 0.0, False
        for n in range(1, steps + 1):
            pad(G, 0, 8, lx=lx, ly=ly); time.sleep(0.2)
            p1, now = positions()
            if not (p1 and now): away = False; break   # a player gone: not away (the check fails)
            v = (now[0] - p2[0], now[2] - p2[2])   # this step
            u = (p1[0] - now[0], p1[2] - now[2])   # from P2 to P1
            stride = math.hypot(*v)
            first = first or stride
            # a step much shorter than this direction's first one ran into something (a wall, the
            # chain-link fence): the Nikita probe (1000 units ahead, 0x51D3F9) would block the shot
            walled = n > 1 and stride < 0.4 * first
            away = v[0] * u[0] + v[1] * u[1] < 0 and stride > 1.0 and not walled
            last, p2 = (tuple(round(x) for x in v), tuple(round(x) for x in u)), now
            if not away or dist_xz(p1, now) >= want: break
        d = dist_xz(p1, p2)
        print(f"P2 step away (stick {lx},{ly}): {n} steps, {d0:.0f} -> {d:.0f} from P1, last step {'away from' if away else 'not away from'} P1{' (walled: the step stalled)' if walled else ''}", flush=True)
        if away and d >= want: break
        if d < d0:   # ended nearer P1: back up the same number of steps
            for _ in range(n): pad(G, 0, 8, lx=255 - lx, ly=255 - ly); time.sleep(0.2)
    p1, p2 = positions()
    d = dist_xz(p1, p2)
    return check("P2 stepped away from P1 before firing alone (far enough, last step away from P1)", d >= want and away,
                 f"({d:.0f} from P1, last step {last[0] if last else None} vs P2->P1 {last[1] if last else None})")

def missile_pos(c, who): return nik(c).get(f"p{who}", {}).get("pos")

def steer_clear(who, c, rounds=4):
    """Right after the shot: the missile's course from two diag.nikita positions about 0.1 s apart; while
    it closes on the other player, its own player steers it away (its own sticks held to one side, 20
    frames: which stick the steering reads is not verified) and the course is read again. Printed (a
    WARNING when it still closes), not failed: the checks after show a missile that is gone."""
    o = 3 - who
    for k in range(rounds + 1):
        a = missile_pos(c, who); time.sleep(0.1); b = missile_pos(c, who)
        po = positions()[o - 1]
        if not (a and b and po):
            print(f"nikita P{who}: course not read (missile {a} -> {b}, P{o} {po})", flush=True); return
        da, db = dist_xz(a, po), dist_xz(b, po)
        closing = db < da
        print(f"nikita P{who}: missile {da:.0f} -> {db:.0f} from P{o} ({'closing' if closing else 'moving away'})", flush=True)
        if not closing: return
        if k == rounds: break
        pad(c, 0, 20, lx=255, rx=255)
    print(f"WARNING: nikita P{who}: the missile still closes on P{o} after {rounds} steering steps", flush=True)

def nikita_fire(who):
    c, other = (H, G) if who == 1 else (G, H)
    if who == 2 and not p2_step_away():
        print("nikita P2: not fired alone (P2 is not clear of P1 or not facing away from it)", flush=True); return
    before = nik_both(f"nikita P{who} before")
    # fire (Square): held = aim (launcher event 1), the release fires (event 2, the player's Nikita
    # action 0x51D160); P2's press goes in through the guest's pad (pad 1 in both copies)
    pad(c, SQUARE, 8); time.sleep(0.6)
    dh, dg = nik_both(f"nikita P{who} fired")
    if not nikita_checks(who, dh, dg, f"nikita P{who}"):
        report(f"nikita P{who} fired"); shot(f"nikita_p{who}_fired"); return
    o = 3 - who
    check(f"nikita P{who}: no missile appeared for P{o}", has_missile(before[0].get(f"p{o}", {})) or not has_missile(dh.get(f"p{o}", {})))
    # Its own player's steering first, right after the shot: P2's missile once hit a wall about 1.8 s
    # after launch, before the later steering checks ran (angles None, and P2's held stick then walked
    # P2). Left stick, then right stick (the steering reads pad +0x14/+0x15; which stick those bytes
    # are is not verified): one of them must turn the missile.
    a1 = angles(nik(c).get(f"p{who}", {}))
    pad(c, 0, 20, lx=255, ly=0); time.sleep(0.1)
    a2 = angles(nik(c).get(f"p{who}", {}))
    pad(c, 0, 20, rx=255, ry=0); time.sleep(0.1)
    a3 = angles(nik(c).get(f"p{who}", {}))
    report(f"nikita P{who} fired / steered", f"angles {a1} -> left {a2} -> right {a3}"); shot(f"nikita_p{who}_fired")
    if None in a1 or (None in a2 and None in a3):
        print(f"WARNING: nikita P{who}: steering not verified, the missile was gone (hit something) (angles {a1} -> {a2} -> {a3})", flush=True)
    else:
        check(f"nikita P{who}: P{who}'s stick steers the missile", a1 != a2 or (None not in a3 and a2 != a3), f"(left {a1} -> {a2}, right {a2} -> {a3})")
    # Then the missile is turned away from the other player if it flies at it (P2's missile, fired
    # down the corridor P1 stood in, once killed P1).
    steer_clear(who, c)
    # The other player's sticks must not steer this missile (both directions held). P1 uses its right
    # stick only: its left stick walked P1 about 185 units, into P2's missile's line. P2 (P1's
    # missile) uses both sticks.
    a0 = angles(nik(c).get(f"p{who}", {}))
    if o == 1: pad(other, 0, 10, rx=255, ry=0)
    else: pad(other, 0, 10, lx=200, ly=56, rx=255, ry=0)
    time.sleep(0.3)
    a1 = angles(nik(c).get(f"p{who}", {}))
    if None in a0 or None in a1:
        print(f"WARNING: nikita P{who}: P{o}'s sticks not verified, the missile was gone (hit something) ({a0} -> {a1})", flush=True)
    else:
        check(f"nikita P{who}: P{o}'s sticks do not steer P{who}'s missile", a0 == a1, f"({a0} -> {a1})")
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
    rations_on("nikita")
    try: nikita_phases()
    finally: rations_off("nikita")

def nikita_phases():
    gear("nikita", "weapon", 6, 10, nikita_fire, explosive=True)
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
    check_mm("nikita both: no mismatching ticks", m0, True)
    nikmouse()
    nikguard()

def both_ticks(): return min(H.mod.call("ls.state")["tick"], G.mod.call("ls.state")["tick"])

def poke(c, act=3, value=40, frames=20):
    """ls.mousepoke on one copy (a test aid, not agreed): its own player's mouse action `act` reads as
    `value` for the next `frames` captures; waits until both copies ran those ticks (+ the delay)."""
    r = c.mod.call("ls.mousepoke", {"act": act, "value": value, "frames": frames, "table": 1 if TABLE else 0})
    print(f"mousepoke on {c.game}: {r}", flush=True)
    if not r.get("active"): check(f"mousepoke on {c.game}: lockstep mouse throttle active (nikmouse)", False, f"({r})")
    end = r["tick"] + r.get("delay", 2) + frames + 8
    t0 = time.time()
    while both_ticks() <= end and time.time() - t0 < 10: time.sleep(0.1)
    return r

def speeds(who):
    """The missile's throttle word (diag.nikita speed, INFERRED) of player `who` on both copies."""
    return [nik(c).get(f"p{who}", {}).get("speed") for c in (H, G)]

def mouse_ticks(): return [nik(c).get("mouseTicks", [0, 0]) for c in (H, G)]

def nik_mouse_step(tag, who_missile, poker, k):
    """One poke on `poker` (k: 0 host / P1, 1 guest / P2) with player `who_missile`'s missile flying."""
    m0 = mismatches()
    s0, t0 = speeds(who_missile), mouse_ticks()
    poke(poker)
    s1, t1 = speeds(who_missile), mouse_ticks()
    print(f"{tag}: P{who_missile}'s throttle word host {s0[0]} -> {s1[0]}, guest {s0[1]} -> {s1[1]}; mouseTicks host {t0[0]} -> {t1[0]}, guest {t0[1]} -> {t1[1]}", flush=True)
    for cn, a, b in (("host", t0[0], t1[0]), ("guest", t0[1], t1[1])):
        check(f"{tag}: {cn} counted 20 moved ticks for P{k + 1}", b[k] - a[k] >= 20, f"({a[k]} -> {b[k]})")
        check(f"{tag}: {cn} counted none for P{2 - k}", b[1 - k] == a[1 - k], f"({a[1 - k]} -> {b[1 - k]}; a real mouse moved?)")
    ch = [x is not None and y is not None and x != y for x, y in zip(s0, s1)]
    check(f"{tag}: P{who_missile}'s throttle word reacted alike on both copies", ch[0] == ch[1], f"(changed host {ch[0]}, guest {ch[1]})")
    if not any(ch): print(f"WARNING: {tag}: the throttle word (missile +0x6A, INFERRED) did not change on either copy", flush=True)
    mm = mismatches() - m0
    if TABLE: print(f"{tag} (table poke): {mm} new mismatching ticks (a mismatch here points to the player's own mouse look, not covered)", flush=True)
    else: check_mm(f"{tag}: no mismatching ticks", m0, True)
    return ch

def nik_p2_press(tag):
    """P2 presses Square (20 frames held, then released) with the Nikita; P2's Nikita action state
    work+0xCA0 (diag.nikita nikState) and event word are read on both copies while held: 4 is the
    probe-blocked state (0x51D428), whose release does not fire. Returns the host's and guest's state."""
    pad(G, SQUARE, 20, wait=False); time.sleep(0.25)
    dh, dg = nik(H).get("p2", {}), nik(G).get("p2", {})
    held = (dh.get("nikState"), dg.get("nikState"))
    print(f"{tag}: P2 Nikita state while held host {held[0]} guest {held[1]}, event host {dh.get('event')} guest {dg.get('event')}", flush=True)
    time.sleep(0.75)   # released, then the missile builds
    return held

def nikmouse():
    """The Nikita mouse throttle goes through lockstep (nikmouse): each copy's poke moves only its own
    player's missile, on both copies alike."""
    st = nik(H)
    print(f"nikmouse: host nikmouse {st.get('nikmouse')} active {st.get('mouseActive')} term hook {st.get('termHooked')}", flush=True)
    if not check("nikmouse: throttle hook installed and nikmouse on", bool(st.get("termHooked")) and bool(st.get("nikmouse")), f"({st})"): return
    for who in (1, 2): equip(who, "weapon", 6)
    if not all([check_equipped(who, "weapon", 6, "nikmouse") for who in (1, 2)]): return
    # always: P2 may already be far from P1 but facing it (P1's shot in nikita walked P2 with lx 200 /
    # ly 56); p2_step_away stops after one step when that step is away and P2 is far enough
    p2_ok = p2_step_away()
    pad(H, SQUARE, 8); time.sleep(0.6)
    dh, dg = nik_both("nikmouse P1 fired")
    if not (has_missile(dh.get("p1", {})) and has_missile(dg.get("p1", {}))):
        check("nikmouse: P1's missile flies on both copies", False); return
    steer_clear(1, H)
    s0 = speeds(1); time.sleep(0.4); s1 = speeds(1)
    print(f"nikmouse: P1's throttle word with no input over 0.4 s: host {s0[0]} -> {s1[0]}, guest {s0[1]} -> {s1[1]}", flush=True)
    nik_mouse_step("nikmouse host poke (P1's missile)", 1, H, 0)
    ch = nik_mouse_step("nikmouse guest poke (P1's missile)", 1, G, 1)
    if any(ch): print("WARNING: nikmouse: P1's throttle word changed while only the guest poked (compare the no-input drift above)", flush=True)
    time.sleep(3)
    if not p2_ok:
        print("nikmouse: P2 not fired (P2 is not clear of P1 or not facing away from it)", flush=True)
    else:
        for attempt in (1, 2):
            held = nik_p2_press(f"nikmouse P2 press {attempt}")
            dh, dg = nik_both(f"nikmouse P2 fired ({attempt})")
            if has_missile(dh.get("p2", {})) and has_missile(dg.get("p2", {})): break
            blocked = 4 in held
            print(f"nikmouse: no P2 missile after press {attempt}; P2's Nikita state while held {held}"
                  f"{' (4: the probe 1000 units ahead hit something, 0x51D428)' if blocked else ''}", flush=True)
            if not blocked or attempt == 2: break
            if not p2_step_away(want=dist_xz(*positions()) + 800): break   # further on, another direction if this one is walled
        if has_missile(dh.get("p2", {})) and has_missile(dg.get("p2", {})):
            steer_clear(2, G)
            nik_mouse_step("nikmouse guest poke (P2's missile)", 2, G, 1)
        else:
            check("nikmouse: P2's missile flies on both copies", False, f"(P2's Nikita state while held {held})")
    time.sleep(4)
    for who in (2, 1): unequip(who, "weapon")

GUARDS = {0x456FC0: 0x3560, 0x45A700: 0x3560}   # the guard types that react to a missile (0x4777D0)
SPOTTED = 0x400000000000
LISTS, STRIDE, BASE = 0x1674DA0, 0x78, 0x140000000

def guard_list(c):
    """Level-6 actors running a missile-reacting guard update, in list order (the same on both copies)."""
    out, hdr = [], BASE + LISTS + 6 * STRIDE
    p, n = struct.unpack("<Q", ra(c, hdr, 8))[0], 0
    while p and p != hdr and n < 2000:
        a = ra(c, p, 0x70)
        nxt, upd = struct.unpack_from("<QQ", a, 0)
        if upd and upd - BASE in GUARDS: out.append((upd - BASE, p, struct.unpack_from("<3f", a, 0x60)))
        p, n = nxt, n + 1
    return out

def watch_state(c, g):
    w = g[1] + GUARDS[g[0]]
    return struct.unpack("<ii", ra(c, w + 0x3F4, 8))

def nikguard():
    """A guard of type 456FC0 / 45A700 notices P2's Nikita missile (guardmissile)."""
    gh, gg = guard_list(H), guard_list(G)
    print(f"nikguard: guards host {[(hex(r), [round(x) for x in pos]) for r, _, pos in gh]}", flush=True)
    if not gh:
        print("nikguard: SKIP (no guard of the types 456FC0 / 45A700 in this area)", flush=True); return
    if len(gh) != len(gg) or any(a[0] != b[0] for a, b in zip(gh, gg)):
        check("nikguard: both copies list the same guards", False, f"(host {len(gh)}, guest {len(gg)})"); return
    gs = H.mod.call("ls.state")["guards"]
    if not check("nikguard: guardnear and guardmissile on", gs.get("near") is True and gs.get("missile") is True, f"(near {gs.get('near')}, missile {gs.get('missile')})"): return
    m0 = mismatches()
    equip(2, "weapon", 6)
    if not check_equipped(2, "weapon", 6, "nikguard"): return
    x0, w0 = gs.get("missileXchgs", 0), gs.get("missileWatchP2", 0)
    seen = False
    for i, g in enumerate(gh):
        if watch_state(H, g) == (7, 0x56): continue   # already watching something
        for ang in (180, 135, 225):
            p1, _ = positions()
            gp = g[2]
            base = math.atan2(p1[2] - gp[2], p1[0] - gp[0]) if p1 else 0.0
            a = base + math.radians(ang)
            t = tick_both() + 60
            req = {"who": 2, "x": gp[0] + 1000 * math.cos(a), "y": gp[1], "z": gp[2] + 1000 * math.sin(a), "tick": t}
            print(f"nikguard: guard {i} {g[0]:06X} at {[round(x) for x in gp]}: P2 placed at angle {ang} ({[round(req[k]) for k in 'xyz']}) at tick {t}", flush=True)
            for c in (H, G): c.mod.call("ls.place", req)
            wait_tick(t); time.sleep(0.5)
            st = H.mod.call("ls.state")["guards"]
            if int(st["p2Status"], 16) & SPOTTED:
                print(f"nikguard: the guard spotted P2 (status {st['p2Status']}); next angle", flush=True); time.sleep(1); continue
            pad(G, SQUARE, 8)
            t0 = time.time()
            while time.time() - t0 < 6:
                time.sleep(0.25)
                ws = [watch_state(H, g), watch_state(G, gg[i])]
                if ws[0] == (7, 0x56) or ws[1] == (7, 0x56):
                    time.sleep(0.3); ws = [watch_state(H, g), watch_state(G, gg[i])]
                    print(f"nikguard: guard {i} W+0x3F4/0x3F8 host {ws[0]} guest {ws[1]}", flush=True)
                    check("nikguard: the guard watches P2's missile on both copies", ws[0] == ws[1] == (7, 0x56), f"(host {ws[0]}, guest {ws[1]})")
                    seen = True; break
            if seen: break
            print(f"nikguard: no reaction at angle {ang} (missile {nik(H).get('p2', {}).get('pos')})", flush=True)
            time.sleep(4)
        if seen: break
    if not seen:
        check("nikguard: a guard noticed P2's missile", False, "(no reaction at any angle: P2's facing may send the missile away; see the shots)")
    sh, sg = H.mod.call("ls.state")["guards"], G.mod.call("ls.state")["guards"]
    print(f"nikguard: host missileXchgs {sh.get('missileXchgs')} watchP2 {sh.get('missileWatchP2')} owners {sh.get('missileOwners')} cams {sh.get('camMissileHits')} | "
          f"guest missileXchgs {sg.get('missileXchgs')} watchP2 {sg.get('missileWatchP2')} owners {sg.get('missileOwners')} cams {sg.get('camMissileHits')}", flush=True)
    if seen:
        for cn, x in (("host", sh), ("guest", sg)):
            check(f"nikguard: {cn} exchanged P2's missile view into a guard update", x.get("missileXchgs", 0) > x0, f"({x0} -> {x.get('missileXchgs')})")
            check(f"nikguard: {cn} recorded a guard watching P2's missile", x.get("missileWatchP2", 0) > w0, f"({w0} -> {x.get('missileWatchP2')})")
    shot("nikguard"); time.sleep(4)
    unequip(2, "weapon")
    check_mm("nikguard: no mismatching ticks", m0, True)

def stg(c): return c.mod.call("diag.stinger")

def stg_both(tag):
    dh, dg = stg(H), stg(G)
    print(f"{tag}: diag.stinger host {dh}", flush=True)
    print(f"{tag}: diag.stinger guest {dg}", flush=True)
    return dh, dg

def stg_idle(tag):
    """Poll up to 10 s until no Stinger missile is left on either copy; then every per-player value is
    back to 0 and P2's player index is 1."""
    t0 = time.time()
    while time.time() - t0 < 10:
        dh, dg = stg(H), stg(G)
        if not dh.get("missiles") and not dg.get("missiles"): break
        time.sleep(0.5)
    time.sleep(1.5)   # the settling bit 0x200 (about 60 ticks)
    dh, dg = stg_both(f"{tag} after")
    for cn, d in (("host", dh), ("guest", dg)):
        check(f"{tag}: no missile left on the {cn}", not d.get("missiles"), f"({d.get('missiles')})")
        for who in (1, 2):
            p = d.get(f"p{who}", {})
            check(f"{tag}: P{who}'s bits / gate / count back to 0 on the {cn}", p.get("bits") == "0" and p.get("gate") == 0 and p.get("count") == 0, f"({p})")
        check(f"{tag}: P2's player index still 1 on the {cn}", d.get("p2", {}).get("playerIndex") == 1, f"({d.get('p2', {}).get('playerIndex')})")

def stg_watch(secs, tag):
    """Polls diag.stinger on both copies for `secs`: per copy, the most missiles at once, the distinct
    missiles seen (adopted or not), each player's highest count and whether its flying bit was seen."""
    seen = [{"most": 0, "actors": {}, "count": {1: 0, 2: 0}, "bit": {1: False, 2: False}} for _ in (H, G)]
    t0 = time.time()
    while time.time() - t0 < secs:
        for k, c in enumerate((H, G)):
            d, x = stg(c), seen[k]
            ms = d.get("missiles", [])
            x["most"] = max(x["most"], len(ms))
            for m in ms: x["actors"][m.get("actor")] = m.get("adopted")
            for w in (1, 2):
                p = d.get(f"p{w}", {})
                x["count"][w] = max(x["count"][w], p.get("count") or 0)
                x["bit"][w] |= (int(p.get("bits", "0"), 16) & 1) != 0
        time.sleep(0.03)
    for cn, x in zip(("host", "guest"), seen): print(f"{tag}: {cn} saw {x}", flush=True)
    return seen

def stinger_solo(who):
    """One player alone (the other has nothing equipped): hold Square (the HUD locks where it can), release
    (fires). Never R1: first person hides the Stinger's overlay."""
    c = H if who == 1 else G
    m0, n0 = mismatches(), inv("weapon", 7)
    pad(c, SQUARE, 40, wait=False); time.sleep(0.4)
    stg_both(f"stinger P{who} locking"); shot(f"stinger_p{who}_lock")
    seen = stg_watch(1.5, f"stinger P{who} fired")
    for cn, x in zip(("host", "guest"), seen):
        ad = list(x["actors"].values())
        check(f"stinger P{who}: its missile seen on the {cn}", len(ad) == 1, f"({x['actors']})")
        if ad: check(f"stinger P{who}: the missile {'is' if who == 2 else 'is not'} adopted on the {cn}", ad[0] is (who == 2))
        check(f"stinger P{who}: P{who}'s count / flying bit, not P{3 - who}'s, on the {cn}", x["count"][who] == 1 and x["count"][3 - who] == 0 and x["bit"][who] and not x["bit"][3 - who], f"({x['count']}, {x['bit']})")
    n1 = inv("weapon", 7)
    check(f"stinger P{who}: one round less for P{who} only", n1[f"p{who}"] == n0[f"p{who}"] - 1 and n1[f"p{3 - who}"] == n0[f"p{3 - who}"], f"({n0['p1']}/{n0['p2']} -> {n1['p1']}/{n1['p2']})")
    report(f"stinger P{who} fired")
    stg_idle(f"stinger P{who}")
    check_mm(f"stinger P{who}: no mismatching ticks", m0, True)

def locks(d): return {w: d.get(f"p{w}", {}).get("lock", "0") for w in (1, 2)}

def stinger_pair(first):
    """Both equipped: both hold Square (each HUD locks its own target, if the area has one), `first`
    releases, the other about 0.75 s later while the first missile flies (and settles: 0x200)."""
    second = 3 - first
    cf, cs = (H, G) if first == 1 else (G, H)
    tag = f"stinger both (P{first} first)"
    m0, n0 = mismatches(), inv("weapon", 7)
    pad(cs, SQUARE, 85, wait=False); pad(cf, SQUARE, 40, wait=False)
    time.sleep(0.45)
    lk = [locks(d) for d in stg_both(f"{tag} locking")]   # both hold
    seen = stg_watch(0.4, f"{tag} P{first} released")
    lf = [locks(d) for d in stg_both(f"{tag} P{first} fired, P{second} holds")]
    shot(f"stinger_both_p{first}_first_lock")
    seen2 = stg_watch(1.4, f"{tag} P{second} released")
    if any(v != "0" for l in lk + lf for v in l.values()):
        for cn, a, b in (("host", lk[0], lf[0]), ("guest", lk[1], lf[1])):
            check(f"{tag}: P{second}'s lock kept while P{first} fired on the {cn}", a[second] == "0" or b[second] == a[second], f"({a} -> {b})")
        has = [{w: v != "0" for w, v in l.items()} for l in lf]
        check(f"{tag}: both copies agree which players hold a lock", has[0] == has[1], f"({lf})")
    else:
        print(f"{tag}: no lock on either copy (no Stinger target in this area): lock checks left to a stage with targets", flush=True)
    for cn, a, b in zip(("host", "guest"), seen, seen2):
        acts = {**a["actors"], **b["actors"]}
        most = max(a["most"], b["most"])
        check(f"{tag}: both players' missiles seen on the {cn} (P2's adopted)", len(acts) == 2 and sorted(acts.values()) == [False, True], f"({acts})")
        check(f"{tag}: each player's count reached 1 on the {cn}", all(max(a["count"][w], b["count"][w]) == 1 for w in (1, 2)), f"({a['count']}, {b['count']})")
        if most < 2: print(f"WARNING: {tag}: on the {cn} the first missile was gone before the second flew (a wall close by?)", flush=True)
    n1 = inv("weapon", 7)
    check(f"{tag}: one round less for each player", n1["p1"] == n0["p1"] - 1 and n1["p2"] == n0["p2"] - 1, f"({n0['p1']}/{n0['p2']} -> {n1['p1']}/{n1['p2']})")
    report(f"{tag} fired"); shot(f"stinger_both_p{first}_first")
    stg_idle(tag)
    check_mm(f"{tag}: no mismatching ticks", m0, True)

def stingerfire():
    """Both players with the Stinger at once: P2 fires right after P1, then P1 right after P2."""
    hk = stg(H)
    check("stinger: adopt / lock hooks installed", hk.get("adoptHooked") is True and hk.get("lockHooked") is True, f"({hk.get('adoptHooked')}, {hk.get('lockHooked')})")
    if not owned("weapon", inv("weapon", 7).get("p2")) and not give(1, "weapon", 7, 20): return
    for who in (1, 2): equip(who, "weapon", 7)
    if not all([check_equipped(who, "weapon", 7, "stinger both") for who in (1, 2)]): return
    time.sleep(1.0)
    stinger_pair(1)
    stinger_pair(2)
    for c in (H, G):
        check(f"stinger: P2's missile adopted on {c.game} (log)", bool(log_has(c.game, r"P2 equip adopt: \+5000 actor \S+ update 4A88E0")))
    for who in (2, 1): unequip(who, "weapon")

def stinger():
    rations_on("stinger")
    try:
        gear("stinger", "weapon", 7, 20, stinger_solo, explosive=True)
        stingerfire()
    finally: rations_off("stinger")

def rations_on(tag):
    """Each player gets 5 rations (given to each: rations are not shared) and equips them, so a missile
    hit (facing is not controlled after ls.place in nikguard, nor in the Stinger phases) is survived:
    the equipped ration is used on lethal damage. The hit still knocks the player down and ends its
    missile."""
    for who in (1, 2):
        if give(who, "item", 1, 5):
            equip(who, "item", 1)
            check_equipped(who, "item", 1, f"{tag} ration")

def rations_off(tag):
    for who in (2, 1): unequip(who, "item")

def with_rations(tag, f):
    """The parts run alone (nikmouse, nikguard, stingerfire) get the rations too."""
    def run():
        rations_on(tag)
        try: f()
        finally: rations_off(tag)
    return run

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
    "stinger": stinger,   # never first_person (R1): it hides the Stinger's overlay (owner)
    "psg1":    lambda: gear("psg1", "weapon", 4, 20, first_person("psg1")),
    "dmic":    lambda: gear("dmic", "weapon", 12, 1, first_person("dmic")),
    "nikita":  nikita,
    "hfblade": hfblade,   # the models are loaded at run time (ls.gearload) where the resident lacks them
    # parts, to run again alone (nikita runs nikmouse and nikguard, stinger runs stingerfire)
    "nikmouse": with_rations("nikmouse", nikmouse), "nikguard": with_rations("nikguard", nikguard),
    "stingerfire": with_rations("stingerfire", stingerfire),
}

if __name__ == "__main__":
    args = sys.argv[1:]
    if "--force" in args: FORCE = True; args.remove("--force")
    if "--menu" in args: MENU = True; args.remove("--menu")
    if "--table" in args: TABLE = True; args.remove("--table")
    for name in args:
        print(f"===== {name}", flush=True)
        try: TESTS[name]()
        except Exception as ex: check(f"{name} ran", False, f"ERROR {type(ex).__name__}: {ex}")
    bad = [w for w, ok in RESULTS if not ok]
    print(f"===== {len(RESULTS) - len(bad)}/{len(RESULTS)} checks passed" + (f"; failed: {bad}" if bad else ""), flush=True)
    if WARNS: print(f"===== {len(WARNS)} WARN (mismatches in explosion phases of a run with the tick-20 effect RNG correction): {WARNS}", flush=True)
    if not RESULTS: print("===== FAIL: nothing was checked", flush=True)
    sys.exit(1 if bad or not RESULTS else 0)
