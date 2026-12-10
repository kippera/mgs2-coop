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
Rejoin after a drop (coop.cpp "rejoin after a dropped session"; start from lobby_test.py --load so the
host has a loaded save; savedry 1; nobody saves for real). These leave a running session behind, so
they can run again without restarting the copies:
  rejoin         drop (outage on both, silence limit --silence-ms), solo checks, "not reachable", back
                 online ("HOST IS BACK"), ask (--via bridge|key|pad), prompt + RTT samples on the host,
                 accept, resume: same new nonce, area (--expect-area), P2 on both, ticks advance, no
                 mismatches over --watch-ticks, the old nonce's BYE ignored. PASS / FAIL
  rejoin-expire  request lifetime 5 s: the request expires on both, then ask and accept again
  rejoin-half    the host's sends dropped after the ask: RJGO never arrives, the host's flight fails
                 after 15 s (PLAYER 2 DID NOT ANSWER) and it listens with noncePrev = the old nonce;
                 then clear, ask and accept: both on the same nonce
  rejoin-drop2   a second outage right after the accept: both end and are armed with the new nonce,
                 the guest's noSave is on; then clear and rejoin
  rejoin-nosave  start from a NEW GAME session (lobby_test.py without --load): after the drop the
                 guest sees hostStatus 1 (NOSAVE) and session.rejoin is refused
  rejoin-twice   rejoin, twice in a row (the second restart uses epoch base >= 2000)
Usage: python3 -I session_test.py SCENARIO [--stuck 15000] [--via bridge|key|pad] [--expect-area AREA]
       [--watch-ticks 600] [--silence-ms 6000]"""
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


CLEAR = {"loss": 0, "delay": 0, "jitter": 0, "outage": 0}
DEFAULT_TIMEOUTS = {"silence": 20000, "rejoinAsk": 30000, "probe": 2000}


def rj(c):
    return c.mod.call("ls.state").get("rejoin") or {}


def wait_for(pred, limit_s, step=0.25):
    """Poll pred() until true (bridge calls can time out during area loads: those count as false)."""
    t0 = time.time()
    while time.time() - t0 < limit_s:
        try:
            if pred(): return time.time() - t0
        except Exception:  # noqa: BLE001
            pass
        time.sleep(step)
    return None


class Check:
    def __init__(self):
        self.ok = True

    def __call__(self, cond, what):
        print(f"  {'ok  ' if cond else 'FAIL'} {what}", flush=True)
        self.ok &= bool(cond)
        return cond


def rj_ask(G, via):
    if via == "key": G.key(0x77); return None
    if via == "pad": G.re.call("pad.raw", {"buttons": "10C", "frames": 10, "lx": 128, "ly": 128, "wait": True}); return None
    return G.mod.call("session.rejoin")


def rj_accept(H, via):
    if via == "key": H.key(0x77); return None
    if via == "pad": H.re.call("pad.raw", {"buttons": "10C", "frames": 10, "lx": 128, "ly": 128, "wait": True}); return None
    return H.mod.call("session.accept")


def rj_drop(H, G, a, chk):
    """Outage on both until both sessions end (NO SIGNAL); then the solo checks."""
    for c in (H, G): c.mod.call("session.timeouts", {"silence": a.silence_ms})
    for c in (H, G): c.mod.call("net.sim", dict(CLEAR, outage=600000))
    dt = wait_end((("host", H), ("guest", G)), a.silence_ms / 1000 + 15)
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    chk(dt is not None and sh.get("endReason") == "NO SIGNAL" and sg.get("endReason") == "NO SIGNAL",
        f"both ended with NO SIGNAL after {dt} s (host {sh.get('endReason')!r}, guest {sg.get('endReason')!r})")
    p0 = rj(G).get("probesTx", 0)
    chk(wait_for(lambda: all(not c.mod.call("ls.state").get("p2") and not c.mod.call("ls.state").get("p2RemovePending") for c in (H, G)), 10) is not None,
        "P2 removed on both")
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    chk(sh.get("role") == "off" and sg.get("role") == "off" and sh.get("sessionPhase") == "ended" and sg.get("sessionPhase") == "ended", "roles off, phase ended")
    chk(sg.get("noSave") is True, "guest noSave")
    chk(rj(H).get("phase") == "listening", f"host rejoin phase listening ({rj(H).get('phase')})")
    chk(rj(G).get("phase") == "probing", f"guest rejoin phase probing ({rj(G).get('phase')})")
    f0 = {n: c.mod.call("ls.state").get("frames") for n, c in (("h", H), ("g", G))}
    t0 = {n: c.mod.call("ls.state").get("tick") for n, c in (("h", H), ("g", G))}
    time.sleep(a.probe_wait)
    chk(rj(G).get("probesTx", 0) > p0, "guest probes go out")
    for n, c in (("h", H), ("g", G)):
        st = c.mod.call("ls.state")
        chk(st.get("frames", 0) > f0[n] and st.get("tick") == t0[n], f"{n}: solo frames run ({f0[n]} -> {st.get('frames')}), lockstep tick frozen")
    r = G.mod.call("session.rejoin")
    chk(not r.get("started") and r.get("why") == "THE HOST IS NOT REACHABLE", f"ask while unreachable refused: {r}")
    chk(not H.mod.call("ls.state").get("session") and not G.mod.call("ls.state").get("session"), "no session on either copy")


def rj_back(H, G, chk):
    """Clear the outage: the guest sees the host READY."""
    s0 = rj(H).get("statesTx", 0)
    for c in (H, G): c.mod.call("net.sim", CLEAR)
    for c in (H, G): c.mod.call("session.timeouts", {"silence": 20000})   # the rejoined session runs with the normal limit
    ok = wait_for(lambda: rj(G).get("phase") == "available", 8)
    g = rj(G)
    chk(ok is not None and g.get("hostStatus") == 0, f"guest phase available after {ok} s (hostStatus {g.get('hostStatus')}, why {g.get('hostWhy')!r})")
    chk(str(g.get("msg", "")).startswith("HOST IS BACK"), f"guest message {g.get('msg')!r}")
    chk(rj(H).get("statesTx", 0) > s0 and rj(H).get("probesRx", 0) > 0, "host answers probes")


def rj_ask_prompt(H, G, a, chk):
    r = rj_ask(G, a.via)
    if r is not None: chk(r.get("started") is True, f"session.rejoin: {r}")
    chk(wait_for(lambda: rj(G).get("phase") == "asking" and rj(H).get("phase") == "prompt", 3) is not None,
        f"guest asking, host prompt (guest {rj(G).get('phase')}, host {rj(H).get('phase')})")
    chk("WANTS TO REJOIN" in str(rj(H).get("msg", "")), f"host prompt line {rj(H).get('msg')!r} / {rj(H).get('msg2')!r}")
    chk(wait_for(lambda: rj(H).get("rttSamples", 0) >= 4, 3) is not None, f"host RTT samples {rj(H).get('rttSamples')}")
    chk(not H.mod.call("ls.state").get("session") and not G.mod.call("ls.state").get("session"), "no session yet")


def rj_accept_resume(H, G, a, chk, base):
    """Accept, then wait until lockstep runs again and judge (a)-(g)."""
    old_nonce = int(base["nonce"])
    r = rj_accept(H, a.via)
    if r is not None: chk(r.get("accepted") is True, f"session.accept: {r}")
    ok = wait_for(lambda: H.mod.call("ls.state").get("session") and G.mod.call("ls.state").get("session"), 3)
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    chk(ok is not None and sh.get("nonce") == sg.get("nonce") and sh.get("nonce") != old_nonce,
        f"(a) both in a session with the same new nonce ({sh.get('nonce')} / {sg.get('nonce')}, old {old_nonce})")
    chk(rj(H).get("phase") == "loading" and rj(G).get("phase") == "loading", "both rejoin phase loading")
    msgs, t0 = {}, time.time()

    def resumed():
        out = True
        for n, c in (("host", H), ("guest", G)):
            st = c.mod.call("ls.state")
            m = st.get("syncMsg")
            if msgs.get(n) != m:
                msgs[n] = m
                print(f"  {time.time() - t0:5.1f}s {n} syncMsg {m!r} sync {st.get('sync')} off {st.get('off')} epoch {st.get('epoch')}", flush=True)
            out &= bool(st.get("session") and st.get("sessionPhase") == "game" and st.get("active") and not st.get("off") and st.get("sync") == 0)
        return out
    dt = wait_for(resumed, 90, 0.5)
    chk(dt is not None, f"lockstep resumed on both after {dt} s")
    # each copy ends its flight once the other's lockstep packets for the new epoch arrive (a frame or two later)
    wait_for(lambda: all(rj(c).get("phase") == "off" for c in (H, G)), 3)
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    for n, st in (("host", sh), ("guest", sg)):
        chk(st.get("syncRestarts") == base[n]["syncRestarts"] + 1, f"{n}: syncRestarts {base[n]['syncRestarts']} -> {st.get('syncRestarts')}")
        chk(rj(H if n == "host" else G).get("rejoins") == base[n]["rejoins"] + 1, f"{n}: rejoins {base[n]['rejoins']} -> {rj(H if n == 'host' else G).get('rejoins')}")
        chk(rj(H if n == "host" else G).get("phase") == "off", f"{n}: rejoin phase off")
    chk(sh.get("epoch") == sg.get("epoch") and sh.get("epoch", 0) >= sh.get("syncBase", 1000) + 1,
        f"same epoch {sh.get('epoch')} / {sg.get('epoch')} (base {sh.get('syncBase')})")
    sync_base = sh.get("syncBase", 0)
    print(f"  syncBase host {sync_base}", flush=True)
    ah, ag = H.state().get("area"), G.state().get("area")
    chk(ah == ag and (not a.expect_area or ah == a.expect_area), f"(b) area {ah} / {ag} (expected {a.expect_area or 'any'})")
    chk(sg.get("world") == sg.get("peerWorld"), f"(b) guest world {sg.get('world')} == peerWorld {sg.get('peerWorld')}")
    chk(wait_for(lambda: len(H.mod.call("ls.state").get("p2") or []) == 3 and len(G.mod.call("ls.state").get("p2") or []) == 3, 10) is not None, "(c) P2 on both")
    t1 = {n: c.mod.call("ls.state").get("tick") for n, c in (("h", H), ("g", G))}
    time.sleep(5)
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    delay = H.mod.call("lobby.state").get("delay", 0)
    chk(sh.get("tick", 0) - t1["h"] >= 150 and sg.get("tick", 0) - t1["g"] >= 150 and abs(sh.get("tick", 0) - sg.get("tick", 0)) <= delay + 10,
        f"(d) ticks advance ({t1['h']} -> {sh.get('tick')}, {t1['g']} -> {sg.get('tick')}, delay {delay})")
    mm = {n: c.mod.call("ls.state") for n, c in (("h", H), ("g", G))}
    tw = mm["h"].get("tick", 0)
    wait_for(lambda: H.mod.call("ls.state").get("tick", 0) - tw >= a.watch_ticks, a.watch_ticks / 30 + 30, 1)
    for n, c in (("h", H), ("g", G)):
        st = c.mod.call("ls.state")
        chk(st.get("mismatches") == mm[n].get("mismatches") and st.get("fpChecked", 0) > mm[n].get("fpChecked", 0) and st.get("desyncTick") == -1,
            f"(e) {n}: mismatches {mm[n].get('mismatches')} -> {st.get('mismatches')}, fpChecked {mm[n].get('fpChecked')} -> {st.get('fpChecked')}, desyncTick {st.get('desyncTick')}")
    lh, lg = H.mod.call("lobby.state"), G.mod.call("lobby.state")
    chk(G.mod.call("ls.state").get("noSave") is False and lh.get("delay") == lg.get("delay") and lh.get("p2look") == lg.get("p2look"),
        f"(f) guest noSave off, delay {lh.get('delay')}/{lg.get('delay')}, p2look {lh.get('p2look')}/{lg.get('p2look')}")
    stale0 = H.mod.call("ls.state").get("staleRx", 0)
    G.mod.call("session.testbye", {"nonce": old_nonce})
    time.sleep(1)
    sh = H.mod.call("ls.state")
    chk(sh.get("staleRx", 0) == stale0 + 1 and sh.get("session"), f"(g) the old nonce's BYE ignored (staleRx {stale0} -> {sh.get('staleRx')})")
    return sync_base


def rj_counters(c):
    st = c.mod.call("ls.state")
    r = st.get("rejoin") or {}
    return {"syncRestarts": st.get("syncRestarts", 0), "rejoins": r.get("rejoins", 0), "fails": r.get("fails", 0)}


def rj_baseline(H, G, chk):
    base = {}
    for n, c in (("host", H), ("guest", G)):
        st = c.mod.call("ls.state")
        chk(st.get("session") and st.get("role") == n and st.get("active") and not st.get("off") and len(st.get("p2") or []) == 3,
            f"{n}: in a session, active, P2 present (role {st.get('role')}, active {st.get('active')}, off {st.get('off')})")
        base[n] = rj_counters(c)
        base["nonce"] = st.get("nonce")
    print(f"  area host {H.state().get('area')} guest {G.state().get('area')}, nonce {base['nonce']}", flush=True)
    return base


def rejoin_scenario(sc, H, G, a):
    chk = Check()
    both = (("host", H), ("guest", G))
    try:
        if sc == "rejoin-nosave":
            print("[drop]", flush=True); rj_drop(H, G, a, chk)
            for c in (H, G): c.mod.call("net.sim", CLEAR)
            ok = wait_for(lambda: rj(G).get("hostStatus") == 1, 8)
            chk(ok is not None and "NO SAVE" in str(rj(G).get("msg", "")), f"guest sees NOSAVE ({rj(G).get('hostStatus')}, msg {rj(G).get('msg')!r})")
            r = G.mod.call("session.rejoin")
            chk(not r.get("started"), f"session.rejoin refused: {r}")
            time.sleep(1)
            chk(not H.mod.call("ls.state").get("session") and not G.mod.call("ls.state").get("session"), "no session")
            print("rejoin-nosave:", "PASS" if chk.ok else "FAIL", flush=True)
            return
        runs = 2 if sc == "rejoin-twice" else 1
        bases = []
        for run in range(runs):
            print(f"[baseline{' run %d' % (run + 1) if runs > 1 else ''}]", flush=True)
            base = rj_baseline(H, G, chk)
            if sc == "rejoin-expire":
                for c in (H, G): c.mod.call("session.timeouts", {"rejoinAsk": 5000})
            print("[drop]", flush=True); rj_drop(H, G, a, chk)
            print("[back online]", flush=True); rj_back(H, G, chk)
            if sc == "rejoin-expire":
                print("[ask, no accept]", flush=True); rj_ask_prompt(H, G, a, chk)
                ok = wait_for(lambda: rj(G).get("phase") == "available" and rj(H).get("phase") == "listening", 8)
                g, h = rj(G), rj(H)
                chk(ok is not None and g.get("expired", 0) >= 1 and h.get("reqState") == 2, f"expired on both (guest expired {g.get('expired')}, host reqState {h.get('reqState')})")
                chk("WANTS TO REJOIN" not in str(h.get("msg", "")), "no prompt line on the host")
                for c in (H, G): c.mod.call("session.timeouts", {"rejoinAsk": 30000})
            if sc == "rejoin-half":
                print("[ask, the host's sends dropped]", flush=True)
                r = G.mod.call("session.rejoin"); chk(r.get("started") is True, f"session.rejoin: {r}")
                chk(wait_for(lambda: rj(H).get("phase") == "prompt", 3) is not None, "host prompt")
                H.mod.call("net.sim", dict(CLEAR, outage=600000))
                r = H.mod.call("session.accept"); chk(r.get("accepted") is True, f"session.accept: {r}")
                ok = wait_for(lambda: not H.mod.call("ls.state").get("session"), 25)
                h = rj(H)
                chk(ok is not None and h.get("lastFail") == "PLAYER 2 DID NOT ANSWER" and h.get("fails") == base["host"]["fails"] + 1, f"host flight failed after {ok} s ({h.get('lastFail')!r})")
                chk(wait_for(lambda: rj(H).get("phase") in ("listening", "prompt") and int(rj(H).get("noncePrev", "0"), 16) == int(base["nonce"]), 5) is not None,
                    f"host listening again, noncePrev {rj(H).get('noncePrev')} == old nonce {int(base['nonce']):08X} (phase {rj(H).get('phase')})")
                chk(not G.mod.call("ls.state").get("session"), "the guest never began a session")
                H.mod.call("net.sim", CLEAR)
                # the guest may still be asking (30 s): the host then shows a new prompt for it; else ask again below
                wait_for(lambda: rj(H).get("phase") == "prompt" or not rj(G).get("asking"), a.ask_wait)
                chk(wait_for(lambda: rj(G).get("phase") in ("available", "asking"), 8) is not None, f"guest sees the host again ({rj(G).get('phase')})")
            if sc == "rejoin-drop2":
                print("[ask, accept, second outage]", flush=True)
                rj_ask_prompt(H, G, a, chk)
                r = H.mod.call("session.accept"); chk(r.get("accepted") is True, f"session.accept: {r}")
                new = int(r.get("nonce", "0"), 16)
                chk(wait_for(lambda: G.mod.call("ls.state").get("session"), 3) is not None, "the guest began the new session")
                for c in (H, G): c.mod.call("session.timeouts", {"silence": a.silence_ms})
                for c in (H, G): c.mod.call("net.sim", dict(CLEAR, outage=600000))
                dt = wait_end(both, a.silence_ms / 1000 + 20)
                chk(dt is not None, f"both ended after {dt} s")
                chk(all(int(rj(c).get("nonce", "0"), 16) == new for c in (H, G)), f"both armed with the new nonce {new:08X} ({rj(H).get('nonce')} / {rj(G).get('nonce')})")
                chk(G.mod.call("ls.state").get("noSave") is True, "guest noSave again")
                base["nonce"] = new
                # the dropped flight may already have restarted (and even resumed) before the outage cut it:
                # judge the final rejoin against the counters from here
                for n, c in both: base[n] = rj_counters(c)
                print(f"  counters after the second drop: host {base['host']} guest {base['guest']}", flush=True)
                rj_back(H, G, chk)
            if not (sc == "rejoin-half" and rj(G).get("asking") and rj(H).get("phase") == "prompt"):
                print("[ask]", flush=True); rj_ask_prompt(H, G, a, chk)
            print("[accept, resume]", flush=True)
            sb = rj_accept_resume(H, G, a, chk, base)
            if run > 0:   # each rejoin's epoch base is above every epoch used before (a stale LsPacket of the last one cannot match)
                chk(sb >= 2000 and sb > bases[-1], f"run {run + 1}: syncBase {sb} >= 2000 and above run {run}'s {bases[-1]}")
            bases.append(sb)
        print(f"{sc}:", "PASS" if chk.ok else "FAIL", flush=True)
    finally:
        for _, c in both:
            try:
                c.mod.call("net.sim", CLEAR)
                c.mod.call("session.timeouts", DEFAULT_TIMEOUTS)
            except Exception as e:  # noqa: BLE001
                print(f"cleanup: {e}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario")
    ap.add_argument("--stuck", type=int, default=15000, help="test value for the no-progress limit (ms)")
    ap.add_argument("--via", choices=("bridge", "key", "pad"), default="bridge", help="rejoin: how the guest asks and the host accepts")
    ap.add_argument("--expect-area", default="", help="rejoin: the area both must be in after the restart (the host's loaded save)")
    ap.add_argument("--watch-ticks", type=int, default=600, help="rejoin: ticks to watch for mismatches after the resume")
    ap.add_argument("--silence-ms", type=int, default=6000, help="rejoin: the silence limit for the drop (ms)")
    ap.add_argument("--probe-wait", type=float, default=5.0, help="rejoin: seconds of solo play checked after the drop")
    ap.add_argument("--ask-wait", type=float, default=35.0, help="rejoin-half: seconds to wait for the guest's old request to expire")
    a = ap.parse_args()
    if a.scenario.startswith("rejoin"):
        H, G = Copy("game"), Copy("game2")
        show("before", (("host", H), ("guest", G)))
        rejoin_scenario(a.scenario, H, G, a)
        show("after", (("host", H), ("guest", G)))
        return 0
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
