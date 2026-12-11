#!/usr/bin/env python3
"""Input-to-tick latency of lockstep on two copies on this PC (the mod's ls.lat; see "latency
instrumentation" in coop.cpp). Both copies must be in game with lockstep running (e.g. after
lobby_test.py --load --up 1), standing at the loaded spot; nothing here warps or loads.

Each trial waits a random 0..500 ms (so presses land at different points of the frame), then the
pressing copy's RE bridge presses a harmless button through pad.raw (default Cross: crouch, then
again: stand), and ls.lat is read on both copies. Both copies share one QPC clock (one PC), so a
press is matched by epoch and tick: the presser's local event (capture time, its tick ran, the next
pass) against the peer's remote event of the same tick (the tick ran there, the next pass).
Per presser it prints median / p90 / max of:
  own    = the presser's tick ran - capture       (its own input delay; host delay 0: about 0)
  own+1  = the presser's next pass - capture      (a stand-in for "on screen")
  peer   = the peer's tick ran - capture          (the other player sees it)
  peer+1 = the peer's next pass - capture
and for the run: ticks/s, holds and held frames by reason, pass cost, slack (ms before its tick the
peer's input / the host's sound sample arrived; negative: late), fingerprint mismatches.
--sim D J sets the network simulator (net.sim: delay D ms, jitter J ms, each copy's sends) for the
run and clears it after; --compare runs a clean case first and then the --sim case.
The host delay (shared setting hostdelay) and holdspin are config settings: one launch per value
(COOP_EXTRA="hostdelay 3" local/scripts/play_lobby.sh, for example). Close both copies afterwards
(local/scripts/stop_coop.sh): they block the owner's other Steam games.
Usage: python3 -I lag_test.py [--trials 40] [--button 40] [--presses 2] [--sim 30 10 [--compare]] [--side both|host|guest] [--json]"""
import argparse
import json
import os
import random
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402

CLEAR = {"loss": 0, "delay": 0, "jitter": 0, "outage": 0}
TICK_MS = 1000.0 / 60.0


def lat(c, **kw):
    return c.mod.call("ls.lat", kw)


class Events:
    """Events of one copy's ls.lat rings, merged by seq (a later read fills ranMs / nextMs)."""

    def __init__(self, since):
        self.since = since
        self.local, self.remote = {}, {}

    def take(self, r):
        for kind in ("local", "remote"):
            store = getattr(self, kind)
            for e in r.get(kind) or []:
                if e["seq"] > self.since: store[e["seq"]] = e


def pct(v, p):
    if not v: return None
    s = sorted(v)
    return s[min(len(s) - 1, len(s) * p // 100)]


def fmt(v):
    if not v: return "n 0"
    return f"n {len(v):3d}  median {statistics.median(v):6.1f}  p90 {pct(v, 90):6.1f}  max {max(v):6.1f} ms"


def check_ready(H, G):
    sh, sg = H.mod.call("ls.state"), G.mod.call("ls.state")
    ok = (sh.get("role") == "host" and sg.get("role") == "guest" and sh.get("active") and sg.get("active")
          and sh.get("epoch") == sg.get("epoch") and not sh.get("dead") and not sg.get("dead"))
    print(f"ready: host {sh.get('role')} active {sh.get('active')} epoch {sh.get('epoch')} tick {sh.get('tick')}; "
          f"guest {sg.get('role')} active {sg.get('active')} epoch {sg.get('epoch')} tick {sg.get('tick')}; "
          f"mismatches {sh.get('mismatches')}/{sg.get('mismatches')}", flush=True)
    return ok, sh, sg


def press(c, button, frames, gap):
    c.re.call("pad.raw", {"buttons": f"{button:X}", "frames": frames, "after": gap, "lx": 128, "ly": 128, "wait": True})


def run_case(name, H, G, a):
    copies = {"host": H, "guest": G}
    sim = None
    if name != "clean":
        sim = {"delay": a.sim[0], "jitter": a.sim[1]}
        for side, c in copies.items():
            if a.side in ("both", side): c.mod.call("net.sim", dict(CLEAR, **sim))
        time.sleep(2)   # the simulator settles (queued packets, holds)
    try:
        base = {n: lat(c, reset=True) for n, c in copies.items()}
        ev = {n: Events(base[n]["seq"]) for n in copies}
        t0 = time.time()
        order = ["host"] * a.trials + ["guest"] * a.trials
        presses = {"host": 0, "guest": 0}
        for i, who in enumerate(order):
            time.sleep(random.uniform(0, 0.5))
            for _ in range(a.presses): press(copies[who], a.button, a.frames, a.gap)
            presses[who] += a.presses
            if i == 0 or (i == a.trials and who == "guest"):   # first press of each presser: did it reach ls_pads?
                time.sleep(0.4)
                r = lat(copies[who])
                ev[who].take(r)
                mine = [e for e in ev[who].local.values() if int(e["bits"], 16) & a.button]
                if not mine:
                    print(f"{name}: the {who}'s pad.raw press did not reach the lockstep capture (no local event with bits {a.button:X}); "
                          "check that the direct pad (0x167D7B0) gets the injected report (else try win.key)", flush=True)
                    return None
            for n, c in copies.items(): ev[n].take(lat(c))
        time.sleep(1)   # the last presses run on both copies (the guest's delay) and get their next pass
        end = {n: lat(c) for n, c in copies.items()}
        for n in copies: ev[n].take(end[n])
        dt = time.time() - t0
    finally:
        if sim:
            for c in copies.values(): c.mod.call("net.sim", CLEAR)
    peer_of = {"host": "guest", "guest": "host"}
    res = {"case": name, "sim": sim, "secs": round(dt, 1), "per": {}, "run": {}}
    for who in ("host", "guest"):
        peer = peer_of[who]
        remote = {}
        for e in ev[peer].remote.values():
            if int(e["bits"], 16) & a.button: remote.setdefault((e["epoch"], e["tick"]), e)
        own, own1, pr, pr1, unmatched = [], [], [], [], 0
        for e in ev[who].local.values():
            if not int(e["bits"], 16) & a.button or not e["capMs"]: continue
            if e["ranMs"]: own.append(e["ranMs"] - e["capMs"])
            if e["nextMs"]: own1.append(e["nextMs"] - e["capMs"])
            r = remote.get((e["epoch"], e["tick"]))
            if not r: unmatched += 1; continue
            if r["ranMs"]: pr.append(r["ranMs"] - e["capMs"])
            if r["nextMs"]: pr1.append(r["nextMs"] - e["capMs"])
        res["per"][who] = {"presses": presses[who], "own": own, "own1": own1, "peer": pr, "peer1": pr1, "unmatched": unmatched,
                           "myDelay": end[who].get("myDelay"), "peerDelay": end[who].get("peerDelay")}
    for n in copies:
        b, e = base[n], end[n]
        ticks = e["tick"] - b["tick"] if e["epoch"] == b["epoch"] else None
        res["run"][n] = {
            "ticks": ticks, "ticksPerSec": round(ticks / dt, 1) if ticks is not None else None,
            "holds": {k: e["holdsBy"][k] - b["holdsBy"].get(k, 0) for k in e["holdsBy"] if e["holdsBy"][k] - b["holdsBy"].get(k, 0)},
            "heldFrames": {k: e["holdFramesBy"][k] - b["holdFramesBy"].get(k, 0) for k in e["holdFramesBy"] if e["holdFramesBy"][k] - b["holdFramesBy"].get(k, 0)},
            "passMs": e.get("passMs"), "slackInMs": e.get("slackInMs"), "slackSndMs": e.get("slackSndMs"),
            "mismatches": e["mismatches"] - b["mismatches"], "desyncTick": e.get("desyncTick"), "dead": e.get("dead"),
            "delay": e.get("delay"), "hostDelay": e.get("hostDelay"), "holdspin": e.get("holdspin"), "soundSync": e.get("soundSync"),
        }
    return res


def show(res):
    sim = res["sim"]
    print(f"\n== {res['case']}" + (f" (net.sim delay {sim['delay']} jitter {sim['jitter']} ms)" if sim else "") + f", {res['secs']} s", flush=True)
    rh = res["run"]["host"]
    print(f"   delays: host {rh['hostDelay']} guest {rh['delay']} ticks ({rh['hostDelay'] * TICK_MS:.0f} / {rh['delay'] * TICK_MS:.0f} ms); "
          f"holdspin {rh['holdspin']} ms; soundsync {rh['soundSync']}")
    for who in ("host", "guest"):
        p = res["per"][who]
        print(f"   {who} presses ({p['presses']}, own delay {p['myDelay']} ticks = {(p['myDelay'] or 0) * TICK_MS:.0f} ms, unmatched {p['unmatched']}):")
        for k, label in (("own", "own    (ran - capture)"), ("own1", "own+1  (next pass)  "), ("peer", "peer   (ran - capture)"), ("peer1", "peer+1 (next pass)  ")):
            print(f"     {label}: {fmt(p[k])}")
    for n in ("host", "guest"):
        r = res["run"][n]
        ps, si, ss = r["passMs"] or {}, r["slackInMs"] or {}, r["slackSndMs"] or {}
        f = lambda d: f"p10 {d.get('p10', 0):.1f} p50 {d.get('p50', 0):.1f} p90 {d.get('p90', 0):.1f} min {d.get('minAll', 0):.1f}" if d.get("n") else "-"
        print(f"   {n:5s}: ticks {r['ticks']} ({r['ticksPerSec']}/s); holds {r['holds'] or 'none'} held frames {r['heldFrames'] or 'none'}; "
              f"mismatches +{r['mismatches']} desyncTick {r['desyncTick']} dead {r['dead']}")
        print(f"          pass ms avg {ps.get('avg', 0):.2f} p50 {ps.get('p50', 0):.2f} p90 {ps.get('p90', 0):.2f} max {ps.get('maxAll', 0):.2f}; "
              f"slack input [{f(si)}] sound [{f(ss)}]")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--trials", type=int, default=40, help="trials per player (host first, then guest)")
    ap.add_argument("--button", type=lambda s: int(s, 16), default=0x40, help="button bit (hex) to press; default 40 = Cross (crouch / stand)")
    ap.add_argument("--presses", type=int, default=2, help="presses per trial (2: crouch, then stand again)")
    ap.add_argument("--frames", type=int, default=4, help="parser calls each press is held")
    ap.add_argument("--gap", type=int, default=8, help="parser calls released after each press")
    ap.add_argument("--sim", type=int, nargs=2, metavar=("DELAY", "JITTER"), help="net.sim delay and jitter (ms, each copy's sends) for the run")
    ap.add_argument("--compare", action="store_true", help="with --sim: a clean case first, then the --sim case")
    ap.add_argument("--side", default="both", choices=("both", "host", "guest"), help="which copy's sends the simulator delays")
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--json", action="store_true", help="also print the results as JSON")
    a = ap.parse_args()
    random.seed(a.seed)
    H, G = Copy("game"), Copy("game2")
    ok, sh, sg = check_ready(H, G)
    if not ok:
        print("lockstep is not running on both copies in one epoch: start a session first (lobby_test.py --load --up 1)")
        return 2
    cases = (["clean"] if not a.sim or a.compare else []) + (["sim"] if a.sim else [])
    results = []
    for name in cases:
        res = run_case(name, H, G, a)
        if res is None: return 1
        show(res)
        results.append(res)
        if any(res["run"][n]["dead"] for n in res["run"]):
            print(f"{name}: lockstep went dead; stopping the run here")
            break
    bad = [r["case"] for r in results if any(r["run"][n]["mismatches"] or r["run"][n]["dead"] for n in r["run"])]
    print("\nresult: " + ("fingerprint mismatches or a dead link in " + ", ".join(bad) if bad else "no mismatches, link alive"), flush=True)
    if a.json:
        print(json.dumps(results, indent=1))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
