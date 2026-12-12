#!/usr/bin/env python3
"""The look pickers on two copies on this PC (host "game" = P1, guest "game2" = P2). No test warp.
  panel   (both copies on the idle main menu, no session; uses the guest only) the P2 LOOK row's
          list: CONFIRM opens it, DOWN / UP to "gtk", CONFIRM picks it (list closed, panel still
          open); open again, DOWN x3, Esc: the pick is unchanged; open again, F8: panel and list
          closed, the main menu still idle (its driver words printed: they should not change). The guest's previous pick is put back.
  ingame  (a lobby session with lockstep running and P2 in play, modelswitch 2, e.g. after
          lobby_test.py --chapter plant --p2look dvr) the guest holds Select + R1: its list opens,
          the host's does not; the stick held left while it is open must not move P2; DOWN / UP to
          "tng", CONFIRM: both copies change P2 to tng on the same tick (the logs' "look: P2 -> tng
          at tick N" lines) and P2 is back after 32 ticks; then the chat command "/LOOK GTK"
          (keyboard); then lobby.pickLook twice at once: the second is refused on the guest. At the
          end lockstep mismatches must not have risen.
  heap    (as ingame, in one area, no warp, no ls.place) the look heap: every look twice in a row with
          re-picks of earlier looks in between (--only LABELS for a subset, --rounds N); after each
          switch the host holds R1 for 150 frames (first person, the per-copy camera write). Checks:
          the same "look: P2 -> X at tick N" and "look: X unloaded at tick N" lines in both logs, one
          unload per switch (none when P2 was P1's model), no "look budget" / "heap 2" refusal, heap 2
          free after each unload's heap pass the same on both copies (or a constant host - guest
          difference), no DESYNC; the free values per look worn are printed (INFO: a count that only
          falls as the same looks come round again is a leak; the game uses heap 2 too). Walk P2 into P1's view by hand (or with the guest's stick) first.
Close both copies after the run.
Usage: python3 -I look_test.py --panel | --ingame [--shots] | --heap [--rounds N] [--only a,b,c] [--shots]"""
import argparse
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from lobby_test import Copy  # noqa: E402

SELECT, R1, CONFIRM = 0x100, 0x08, 0x00980000
VK_RETURN, VK_ESCAPE, VK_F8, VK_SPACE = 0x0D, 0x1B, 0x77, 0x20
FAILS = []


def check(ok, what):
    print(f"{'PASS' if ok else 'FAIL'}: {what}", flush=True)
    if not ok: FAILS.append(what)
    return ok


def lp(c):
    return c.lobby().get("lookPicker", {})


def ls(c):
    return c.mod.call("ls.state")


def flat(p, q):
    return math.hypot(q[0] - p[0], q[2] - p[2]) if p and q else float("nan")


def raw(c, buttons, frames=4, lx=128, ly=128):
    c.re.call("pad.raw", {"buttons": f"{buttons:X}", "frames": frames, "lx": lx, "ly": ly, "wait": True})
    time.sleep(0.3)


def cursor_to(c, label, pad=True):
    """Move the open list's cursor to label (d-pad through pad.raw); True when it is there."""
    lines = lp(c).get("lines", [])
    if label not in lines: return False
    for _ in range(len(lines) + 2):
        st = lp(c)
        if st.get("label") == label: return True
        if pad: raw(c, 0x4000 if lines.index(label) > st.get("cur", 0) else 0x1000)
        else: c.key(0x28 if lines.index(label) > st.get("cur", 0) else 0x26)
    return lp(c).get("label") == label


def log_ticks(copy, label, since):
    txt = open(os.path.join(bot.ROOT, copy, "plugins", "mgs2coop.log"), errors="replace").read()[since:]
    return re.findall(r"look: P2 -> " + re.escape(label) + r" at tick (\d+)", txt)


def log_size(copy):
    return os.path.getsize(os.path.join(bot.ROOT, copy, "plugins", "mgs2coop.log"))


def test_panel(G, shots):
    lb = G.lobby()
    if not lb["idle"] or lb["state"] != 0:
        print("the guest copy is not on the idle main menu with no session"); return
    before = lb.get("p2look")
    if not lb["open"]: G.key(VK_F8)
    G.set_mode(1)
    G.goto_row(4)
    G.key(VK_RETURN)
    check(lp(G).get("open") and G.lobby()["open"], f"CONFIRM on P2 LOOK opened the list: {lp(G)}")
    check(cursor_to(G, "gtk"), "the cursor reached gtk")
    if shots: G.shot("look_panel_list")
    G.key(VK_RETURN)
    lb = G.lobby()
    check(lb.get("p2look") == "gtk" and not lb["lookPicker"].get("open") and lb["open"], f"picked gtk: p2look {lb.get('p2look')}, list {lb['lookPicker'].get('open')}, panel {lb['open']}")
    if shots: G.shot("look_panel_picked")
    G.key(VK_RETURN)
    for _ in range(3): raw(G, 0x4000)
    G.key(VK_ESCAPE)
    lb = G.lobby()
    check(lb.get("p2look") == "gtk" and not lb["lookPicker"].get("open") and lb["open"], f"Esc: pick kept ({lb.get('p2look')}), list closed, panel open {lb['open']}")
    drv = (lb.get("drv78"), lb.get("drv7C"))
    G.key(VK_RETURN)
    raw(G, 0x4000)
    G.key(VK_F8)
    time.sleep(0.5)
    lb = G.lobby()
    check(not lb["open"] and not lb["lookPicker"].get("open"), f"F8 closed the panel and the list (panel {lb['open']}, list {lb['lookPicker'].get('open')})")
    check(lb["idle"], f"the main menu is still idle; its driver +78/+7C {drv} -> {(lb.get('drv78'), lb.get('drv7C'))} (should not change; compare the shot)")
    if shots: G.shot("look_panel_closed")
    G.mod.call("lobby.pickLook", {"label": before if before is not None else ""})
    print(f"guest P2 LOOK put back to '{G.lobby().get('p2look')}'", flush=True)


def wait_both(H, G, label, limit=4.0):
    t0 = time.time()
    while time.time() - t0 < limit:
        if H.lobby().get("p2lookNow") == label and G.lobby().get("p2lookNow") == label: return True
        time.sleep(0.1)
    return False


def same_tick(label, sizes):
    t0 = time.time()   # the log line can land a moment after the switch shows in lobby state: poll up to 3 s
    while True:
        th, tg = log_ticks("game", label, sizes["game"]), log_ticks("game2", label, sizes["game2"])
        if (th and th == tg) or time.time() - t0 > 3.0: break
        time.sleep(0.2)
    return check(th and th == tg, f"both logs: P2 -> {label} at tick {th} (host) / {tg} (guest)")


def test_ingame(H, G, shots):
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        if not (st.get("session") and st.get("active") and st.get("p2")):
            print(f"{n}: not in a lobby session with lockstep running and P2 in play"); return
    if G.lobby().get("modelswitch") != 2:
        print(f"modelswitch is {G.lobby().get('modelswitch')}, not 2 (the host's config)"); return
    mm0 = {n: ls(c)["mismatches"] for n, c in (("host", H), ("guest", G))}
    # open: hold Select, press R1
    raw(G, SELECT | R1, frames=6)
    check(lp(G).get("open") and lp(G).get("ingame"), f"Select + R1 opened the guest's list: {lp(G)}")
    check(not lp(H).get("open"), "the host's list stays closed")
    if shots: G.shot("look_ingame_list")
    p_h, p_g = ls(H)["p2"], ls(G)["p2"]
    raw(G, 0, frames=60, lx=0)   # stick left for a second: input is neutral while the list is open
    check(flat(p_h, ls(H)["p2"]) < 5 and flat(p_g, ls(G)["p2"]) < 5, f"P2 did not move while the list was open ({flat(p_h, ls(H)['p2']):.1f} / {flat(p_g, ls(G)['p2']):.1f})")
    sizes = {"game": log_size("game"), "game2": log_size("game2")}
    check(cursor_to(G, "tng"), "the cursor reached tng")
    raw(G, CONFIRM)
    check(not lp(G).get("open"), "CONFIRM closed the list")
    check(wait_both(H, G, "tng"), f"both copies: P2 is tng ({H.lobby().get('p2lookNow')} / {G.lobby().get('p2lookNow')})")
    same_tick("tng", sizes)
    time.sleep(1.5)
    check(ls(H).get("p2") and ls(G).get("p2"), "P2 is back on both copies")
    if shots: H.shot("look_ingame_tng"); G.shot("look_ingame_tng")
    # keyboard: the chat command
    time.sleep(3.0)   # P2 settles (120 updates)
    k = int(G.mod.call("chat.state").get("key", 0))
    if check(k != 0, f"guest chat key {k:02X}"):
        sizes = {"game": log_size("game"), "game2": log_size("game2")}
        G.key(k)
        for ch in "/LOOK GTK": G.key(VK_SPACE if ch == " " else 0xBF if ch == "/" else ord(ch))
        G.key(VK_RETURN)
        check(wait_both(H, G, "gtk", 6.0), f"/LOOK GTK: P2 is gtk on both ({H.lobby().get('p2lookNow')} / {G.lobby().get('p2lookNow')})")
        same_tick("gtk", sizes)
        if shots: H.shot("look_ingame_gtk"); G.shot("look_ingame_gtk")
    time.sleep(3.0)
    r1 = G.mod.call("lobby.pickLook", {"label": "dvr"})
    r2 = G.mod.call("lobby.pickLook", {"label": "sna"})
    check(r1.get("queued") and not r2.get("queued"), f"a second pick at once is refused on the guest: {r1} / {r2}")
    check(wait_both(H, G, "dvr"), "P2 is dvr on both")
    time.sleep(1.0)
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        check(st["mismatches"] == mm0[n] and st.get("active"), f"{n}: lockstep mismatches {mm0[n]:.0f} -> {st['mismatches']:.0f}, still active {st.get('active')}")
        pk = lp(c)
        print(f"{n}: picks {pk.get('picks')} applied {pk.get('applied')} refused {pk.get('refused')}", flush=True)


def cache_keys(c):
    """The resource cache 0x167E270 (0x200 slots of 0x18): each slot's key & 0x1FFFFFFF (0 = empty)."""
    t = b"".join(bytes.fromhex(c.re.call("re.readabs", {"addr": f"{0x140000000 + 0x167E270 + o:X}", "size": 0x600})["hex"].replace(" ", ""))
                 for o in range(0, 0x3000, 0x600))
    return [int.from_bytes(t[i * 0x18:i * 0x18 + 4], "little") & 0x1FFFFFFF for i in range(0x200)]


def look_keys(txt, labels):
    """The private cache keys of the looks in labels, from their "prepared" lines: kms 0x0A|S, cv2 0x02|S,
    accessories 0x0A|slot, the helmet pieces 0x0A|key (registered only when the area lacks them)."""
    keys = set()
    for lab, s in re.findall(r"model (\w+): prepared from \S+ \(key [0-9A-F]+ -> slot ([0-9A-F]+)", txt):
        if lab in labels: keys |= {0x0A000000 | int(s, 16), 0x02000000 | int(s, 16)}
    for lab, s in re.findall(r"model (\w+): accessory \d+ [0-9A-F]+ from \S+ \(slot ([0-9A-F]+)", txt):
        if lab in labels: keys.add(0x0A000000 | int(s, 16))
    for lab, fo, fc in re.findall(r"model (\w+): helmet pieces ([0-9A-F]+) -> -?\d+, ([0-9A-F]+) -> -?\d+", txt):
        if lab in labels: keys |= {0x0A000000 | int(fo, 16), 0x0A000000 | int(fc, 16)}
    return keys


def log_since(copy, since):
    return open(os.path.join(bot.ROOT, copy, "plugins", "mgs2coop.log"), errors="replace").read()[since:]


def pick_ingame(G, lab, limit=20.0):
    """The guest picks lab in game, retrying while a change is under way / P2 is settling."""
    t0 = time.time()
    while time.time() - t0 < limit:
        r = G.mod.call("lobby.pickLook", {"label": lab})
        if r.get("queued"): return True, r
        if r.get("why") not in ("LOOK: A CHANGE IS UNDER WAY", "LOOK: WAIT A MOMENT", "LOOK: PLAYER 2 IS NOT IN PLAY"): return False, r
        time.sleep(0.5)
    return False, r


def test_heap(H, G, shots, rounds, only):
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        if not (st.get("session") and st.get("active") and st.get("p2")):
            print(f"{n}: not in a lobby session with lockstep running and P2 in play"); return
    if G.lobby().get("modelswitch") != 2:
        print(f"modelswitch is {G.lobby().get('modelswitch')}, not 2 (the host's config)"); return
    labels = [e["label"] for e in G.mod.call("lobby.looks")["looks"] if e["label"]]
    if only: labels = [l for l in labels if l in only]
    seq = []
    for r in range(rounds):
        for i, lab in enumerate(labels):
            seq.append(lab)
            if i % 5 == 4 and i >= 5: seq.append(labels[i - 5])   # a re-pick of an earlier look
    seq.append("")   # back to P1's model: the last look is unloaded too
    mm0 = {n: ls(c)["mismatches"] for n, c in (("host", H), ("guest", G))}
    sizes = {"game": log_size("game"), "game2": log_size("game2")}
    cache0 = {n: cache_keys(c) for n, c in (("host", H), ("guest", G))}
    worn = [H.lobby().get("p2lookNow")]
    for lab in seq:
        if lab == worn[-1]: continue
        ok, r = pick_ingame(G, lab)
        if not check(ok, f"pick {lab or 'P1'} queued: {r}"): continue
        if not check(wait_both(H, G, lab, 8.0), f"both copies: P2 is {lab or 'P1'} ({H.lobby().get('p2lookNow')} / {G.lobby().get('p2lookNow')})"): continue
        worn.append(lab)
        t0 = time.time()
        while time.time() - t0 < 6 and not (ls(H).get("p2") and ls(G).get("p2")): time.sleep(0.2)
        time.sleep(2.5)   # P2 settles (120 updates) before the next pick
        H.re.call("pad.raw", {"buttons": "8", "lx": 128, "ly": 128, "frames": 150, "wait": False})
        time.sleep(1.4)
        if shots: H.shot(f"heap_{lab or 'p1'}_fpv"); G.shot(f"heap_{lab or 'p1'}_p2")
        time.sleep(1.2)
    th, tg = log_since("game", sizes["game"]), log_since("game2", sizes["game2"])
    for what, rx in (("switch", r"look: P2 -> (\w*) at tick (\d+)"), ("unload", r"look: (\w+) unloaded at tick (\d+)")):
        a, b = re.findall(rx, th), re.findall(rx, tg)
        check(a == b and a, f"{what} lines the same in both logs ({len(a)} host, {len(b)} guest)")
    unl = re.findall(r"look: (\w+) unloaded at tick", th)
    want = [w for w in worn[:-1] if w]   # every look worn before the last switch, in order
    check(unl == want, f"one unload per switch, of the look worn before it: {len(unl)} unloads, {len(want)} expected")
    for n, txt in (("host", th), ("guest", tg)):
        bad = re.findall(r"look: \S+ refused at tick \d+: (.*(?:budget|heap 2|resource cache).*)", txt)
        check(not bad, f"{n}: no budget / heap 2 / resource cache refusal ({bad[:3]})")
        check("DESYNC" not in txt, f"{n}: no DESYNC in the log")
        check("heap differs between copies" not in txt, f"{n}: no failed heap 2 allocation / registration")
    fa = [int(x) for x in re.findall(r"look heap: after the unload's heap pass at epoch \d+ tick \d+: heap 2 free (\d+)", th)]
    fb = [int(x) for x in re.findall(r"look heap: after the unload's heap pass at epoch \d+ tick \d+: heap 2 free (\d+)", tg)]
    d = {a - b for a, b in zip(fa, fb)}
    # the resource cache's empty count after each unload: the same on both copies at the same tick
    rx = r"look heap: after the unload's heap pass at epoch (\d+) tick (\d+): .*cache empty (\d+)"
    ca, cb = re.findall(rx, th), re.findall(rx, tg)
    check(ca and ca == cb, f"resource cache empty count after each unload the same on both copies ({len(ca)} host / {len(cb)} guest; "
                           f"first difference {next(((x, y) for x, y in zip(ca, cb) if x != y), None)})")
    if ca: print(f"INFO: resource cache empty (host) first / min / last after an unload: {ca[0][2]} / {min(int(x[2]) for x in ca)} / {ca[-1][2]}", flush=True)
    # the table itself: the unloaded looks' keys are gone (real deletion, no tombstones), and the empty
    # count is back to the start's plus the keys of the looks that were loaded at the start and unloaded
    priv = look_keys(log_since("game", 0), set(unl))
    cache1 = {n: cache_keys(c) for n, c in (("host", H), ("guest", G))}
    for n in ("host", "guest"):
        k0, k1 = cache0[n], cache1[n]
        left = sorted(f"{k:08X}" for k in k1 if k and k in priv)
        check(not left, f"{n}: no unloaded look's key left in the resource cache ({left[:4]})")
        e0, e1, gone = k0.count(0), k1.count(0), sum(1 for k in k0 if k and k in priv)
        check(e1 == e0 + gone, f"{n}: resource cache empty {e0} -> {e1}, expected {e0} + {gone} (the start look's keys)")
    print(f"INFO: resource cache tables slot for slot the same on both copies: start {cache0['host'] == cache0['guest']}, end {cache1['host'] == cache1['guest']}", flush=True)
    check(fa and len(fa) == len(fb) and len(d) == 1, f"heap 2 free after each unload: {len(fa)} host / {len(fb)} guest values, host - guest {sorted(d)[:4]}")
    # INFO, not a check: the game itself also uses heap 2, so a change can be the game's. A free count
    # that only falls while the same looks come round again points at a leak.
    after = [worn[i + 1] for i in range(len(worn) - 1) if worn[i]]   # the look worn when each unload ran
    by_look = {}
    for lab, f in zip(after, fa): by_look.setdefault(lab or "p1", []).append(f)
    for lab, v in by_look.items():
        if len(v) > 1: print(f"INFO: heap 2 free (host) after unloads while wearing {lab}: {v}", flush=True)
    if fa: print(f"INFO: heap 2 free (host) first / min / last after an unload: {fa[0]} / {min(fa)} / {fa[-1]}", flush=True)
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        check(st["mismatches"] == mm0[n] and st.get("active"), f"{n}: lockstep mismatches {mm0[n]:.0f} -> {st['mismatches']:.0f}, still active {st.get('active')}")


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--panel", action="store_true")
    g.add_argument("--ingame", action="store_true")
    g.add_argument("--heap", action="store_true")
    ap.add_argument("--shots", action="store_true", help="screenshots (local/shots/lobbytest_look_*)")
    ap.add_argument("--rounds", type=int, default=2, help="--heap: passes over the looks")
    ap.add_argument("--only", default="", help="--heap: comma-separated labels")
    a = ap.parse_args()
    if a.panel: test_panel(Copy("game2"), a.shots)
    elif a.heap: test_heap(Copy("game"), Copy("game2"), a.shots, a.rounds, [x for x in a.only.split(",") if x])
    else: test_ingame(Copy("game"), Copy("game2"), a.shots)
    print("ALL PASSED" if not FAILS else f"{len(FAILS)} FAILED", flush=True)
    return 0 if not FAILS else 1


if __name__ == "__main__":
    sys.exit(main())
