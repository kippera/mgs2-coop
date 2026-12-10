#!/usr/bin/env python3
"""Lobby-session rules on two copies on this PC (stage 2 steps 5-8). Both copies must be in game in a
lobby session with lockstep running (e.g. right after lobby_test.py --load). Most scenarios END the
session: start a fresh session (restart both copies, lobby_test.py --load) before the next one.
Scenarios (one per run):
  status     STATUS heartbeat both ways, nothing ends (peerStatus age < 1 s, statusRx rising)
  stalebye   the guest sends a BYE with a wrong nonce: the host ignores it (staleRx +1, session on)
  notice     3 s outage on both: notice / reason NO SIGNAL / countdown while held, toast after
  silence    25 s outage on both: both end at about 20 s with NO SIGNAL
  silence1   25 s outage on the host's sends only: the guest ends (NO SIGNAL), its BYE ends the host (PEER LEFT)
  stuck      stuck limit set to --stuck ms on both, ls.stall on the guest: both end with NO PROGRESS
             (the second one may end on the first one's BYE: PEER LEFT)
  loading    ls.stall {atEpoch} on the guest, then cross an area change by hand: the host's notice
             reason is PEER LOADING while the guest stalls
  leave      session.leave on the guest: the host ends with PEER LEFT in under 1 s, P2 is removed
  crash      session.crash on the guest (no BYE, its port closed): the host ends with CLOSED after
             about 3 s if Wine reports the refusal on the connected socket, else NO SIGNAL after 20 s
  menu       the guest holds L2 (item menu, lent to P2): the host's menuNotice names PLAYER 2
  banner     3 s outage on both, banner on (session.banner): during the hold a screenshot of each copy
             (RE bridge game.screenshot, taken at the banner's own Present) must show the band: its top
             row amber (150,115,40) across the width, text pixels on it; then a burst right after the
             hold must not (and must not be black). PASS / FAIL per shot; PNGs in local/shots/banner_*
  banneroff  the same with the banner off on both and a 9 s outage (both 3 s screenshot waits, from 1.5 s
             to about 7.5 s, stay inside the hold): each hold shot must time out ("no frame presented
             within 3 s": nothing presents on held frames; a frame is FAIL), the after shots are normal.
             A hold shot that ends after the hold (ls.state held false) is INCONCLUSIVE (counts as FAIL).
             Both scenarios put each copy's banner switch back as it was (holdbanner) at the end
After an end it prints both copies' session fields; check P2 (p2 null on both after ~1 s), the guest's
noSave, and that a save on the guest is refused (savedry 1 on the host for a host save).
Usage: python3 -I session_test.py SCENARIO [--stuck 15000]"""
import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from lobby_test import Copy  # noqa: E402

KEYS = ("role", "active", "epoch", "tick", "held", "holdReason", "holdMs", "session", "sessionPhase", "endReason", "endAgoMs",
        "notice", "noticeReason", "countdownS", "peerSilenceMs", "peerProgressMs", "selfProgressMs", "stuckMs", "refusedMs",
        "refusedCount", "lastNetErr", "statusTx", "statusRx", "byeTx", "byeRx", "staleRx", "noSave", "p2RemovePending",
        "sockConnected", "menuNotice", "endMsg", "mismatches")


def show(tag, copies):
    for name, c in copies:
        st = c.mod.call("ls.state")
        print(f"{tag} {name}: " + " ".join(f"{k}={st.get(k)!r}" for k in KEYS) + f" p2={st.get('p2')} peerStatus={st.get('peerStatus')}", flush=True)


def shot(c, tag):
    """game.screenshot of one copy -> (png path, w, h, top-down BGRA bytes) or (error text, 0, 0, None)."""
    os.makedirs(bot.SHOTS, exist_ok=True)
    bmp = os.path.join(bot.SHOTS, f"banner_{tag}_{c.game}.bmp")
    try:
        c.re.call("game.screenshot", {"path": bot.winpath(bmp)})
    except Exception as e:  # noqa: BLE001 (bridge errors: no Present within 3 s, map failed, ...)
        return str(e), 0, 0, None
    b = open(bmp, "rb").read()
    off = struct.unpack_from("<I", b, 10)[0]
    w, h = struct.unpack_from("<ii", b, 18)
    px = b[off:]
    if h > 0:  # bottom-up: flip to top-down
        px = b"".join(px[(h - 1 - y) * w * 4:(h - y) * w * 4] for y in range(h))
    h = abs(h)
    png = bmp[:-4] + ".png"
    bot.bmp_to_png(bmp, png, 0.5)
    os.remove(bmp)
    return png, w, h, px


def band_check(w, h, px):
    """The banner's signature (coop.cpp banner_begin / banner_draw): scale s = max(2, h / 180), band 23 s
    high at y0 = (h - 23 s) / 2, top and bottom edge rows amber (150,115,40), text white / amber on a band
    darkened to 30%. Returns (amber fraction of the top edge row, text fraction in the band, mean
    brightness of the frame)."""
    s = max(2, h // 180)
    bh = 23 * s
    y0 = (h - bh) // 2

    def pix(x, y):
        i = (y * w + x) * 4
        return px[i + 2], px[i + 1], px[i]
    xs = range(0, w, max(1, w // 400))
    amber = sum(1 for x in xs if all(abs(a - b) <= 12 for a, b in zip(pix(x, y0), (150, 115, 40)))) / len(xs)
    text = n = 0
    for y in range(y0 + 2 * s, y0 + 19 * s, max(1, s // 2)):
        for x in xs:
            r, g, b = pix(x, y)
            n += 1
            text += r > 200 and g > 150
    ys = range(0, h, max(1, h // 200))
    mean = sum(sum(pix(x, y)) / 3 for y in ys for x in xs) / (len(xs) * len(ys))
    return amber, text / max(1, n), mean


def judge(tag, c, expect_band, expect_none=False):
    """expect_none (banneroff hold shots): only the bridge's 3 s timeout passes, any frame is FAIL."""
    path, w, h, px = shot(c, tag)
    if px is None:
        ok = expect_none and "no frame presented" in path
        print(f"{tag} {c.game}: no screenshot ({path}) -> {'PASS (expected: nothing presents)' if ok else 'FAIL'}", flush=True)
        return ok
    if expect_none:
        print(f"{tag} {c.game}: {path} -> FAIL (something presented during the hold)", flush=True)
        return False
    amber, text, mean = band_check(w, h, px)
    has = amber >= 0.9 and 0.01 <= text <= 0.5
    ok = has == expect_band and mean > 3
    print(f"{tag} {c.game}: {path} {w}x{h} amber edge {amber:.2f} text {text:.3f} mean {mean:.1f} -> band {'yes' if has else 'no'}: "
          f"{'PASS' if ok else 'FAIL'}{' (black frame?)' if mean <= 3 else ''}", flush=True)
    return ok


def wait_end(copies, limit_s):
    t0 = time.time()
    while time.time() - t0 < limit_s:
        states = [c.mod.call("ls.state") for _, c in copies]
        if all(not s.get("session") for s in states): return time.time() - t0
        time.sleep(0.25)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario")
    ap.add_argument("--stuck", type=int, default=15000, help="test value for the no-progress limit (ms)")
    a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    both = (("host", H), ("guest", G))
    clear = {"loss": 0, "delay": 0, "jitter": 0, "outage": 0}
    show("before", both)
    sc = a.scenario
    if sc == "status":
        time.sleep(3)
    elif sc == "stalebye":
        G.mod.call("session.testbye", {"nonce": 12345})
        time.sleep(1)
    elif sc == "notice":
        for _, c in both: c.mod.call("net.sim", dict(clear, outage=3000))
        for i in range(6):
            time.sleep(0.5)
            show(f"during {0.5 * (i + 1):.1f}s", both)
        time.sleep(2)
    elif sc in ("banner", "banneroff"):
        on = sc == "banner"
        orig = {n: (c.mod.call("ls.state").get("banner") or {}).get("on", True) for n, c in both}   # holdbanner, put back at the end
        try:
            for _, c in both: c.mod.call("session.banner", {"on": on})
            b0 = {n: c.mod.call("ls.state").get("banner") for n, c in both}
            mm0 = {n: c.mod.call("ls.state").get("mismatches") for n, c in both}
            ok = True
            outage = 3000 if on else 9000   # banneroff: the hold outlasts 1.5 s + 2 x 3 s of screenshot waits
            for _, c in both: c.mod.call("net.sim", dict(clear, outage=outage))
            time.sleep(1.5)   # the notice (and the banner) from 0.75 s of hold
            show("during 1.5s", both)
            for n, c in both:
                ok &= judge("hold", c, on, expect_none=not on)
                if not c.mod.call("ls.state").get("held"):   # the shot ended after the hold: it proves nothing
                    print(f"hold {c.game}: no longer held after the shot -> INCONCLUSIVE", flush=True)
                    ok = False
            for n, c in both: print(f"during {n} banner: {c.mod.call('ls.state').get('banner')}", flush=True)
            t0 = time.time()
            while time.time() - t0 < 15 and any(c.mod.call("ls.state").get("held") for _, c in both):
                time.sleep(0.05)
            print(f"hold over {time.time() - t0:.1f} s after the hold shots", flush=True)
            for i in range(3):   # right after the hold: the game's own frames, no band, not black
                for n, c in both: ok &= judge(f"after{i}", c, False)
            time.sleep(1)
            for n, c in both:
                st = c.mod.call("ls.state")
                print(f"{n} banner before {b0[n]} after {st.get('banner')}; mismatches {mm0[n]} -> {st.get('mismatches')}", flush=True)
                ok &= st.get("mismatches") == mm0[n]
            print("banner:", "PASS" if ok else "FAIL", flush=True)
        finally:
            for n, c in both: c.mod.call("session.banner", {"on": orig[n]})
    elif sc in ("silence", "silence1"):
        for n, c in both:
            if sc == "silence" or n == "host": c.mod.call("net.sim", dict(clear, outage=25000))
        for i in range(4):
            time.sleep(5)
            show(f"during {5 * (i + 1)}s", both)
        dt = wait_end(both, 10)
        print(f"ended after {dt} s more", flush=True)
    elif sc == "stuck":
        for _, c in both: c.mod.call("session.timeouts", {"stuck": a.stuck})
        G.mod.call("ls.stall", {"ms": a.stuck * 2})
        t0 = time.time()
        dt = wait_end(both, a.stuck / 1000 + 15)
        print(f"ended after {dt} s (stuck limit {a.stuck / 1000} s)", flush=True)
    elif sc == "loading":
        G.mod.call("ls.stall", {"ms": 15000, "atEpoch": True})
        print("now take the copies through an area change (e.g. plant_door_route.py); polling the host for 60 s", flush=True)
        t0 = time.time()
        while time.time() - t0 < 60:
            st = H.mod.call("ls.state")
            if st.get("notice"): print(f"host notice: {st.get('notice')} (reason {st.get('noticeReason')})", flush=True)
            time.sleep(1)
    elif sc == "leave":
        G.mod.call("session.leave", {"bye": True})
        dt = wait_end(both, 5)
        print(f"ended after {dt} s", flush=True)
        time.sleep(1.5)
    elif sc == "crash":
        G.mod.call("session.crash")
        dt = wait_end(both, 30)
        print(f"ended after {dt} s", flush=True)
    elif sc == "menu":
        G.re.call("pad.raw", {"buttons": "1", "frames": 150, "lx": 128, "ly": 128, "wait": False})
        for i in range(8):
            time.sleep(0.4)
            print(f"host menuNotice {H.mod.call('ls.state').get('menuNotice')!r}  guest menuNotice {G.mod.call('ls.state').get('menuNotice')!r}", flush=True)
        time.sleep(3)
    else:
        print("unknown scenario", flush=True)
        return 2
    for _, c in both: c.mod.call("net.sim", clear)
    show("after", both)
    for n, c in both:
        print(f"{n} lobby: {c.mod.call('lobby.state')}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
