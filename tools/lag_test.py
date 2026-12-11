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
--loss P adds P % loss to every simulated condition (--sim, --steps, --phases, --adapt).
Adaptive guest delay (see "adaptive guest delay" in coop.cpp):
--steps "3,7,6,5,4,3,2,1,5,1,3": the host's controller off (ls.adapt), then per value: the host
  announces it (ls.delay, at least 30 ticks ahead) while the guest taps a train across that tick (the
  filled / carried slots), the change is waited for on both copies, and --step-trials press trials
  per player run at it (with --sim: under the simulator). Pass: no mismatch, alive, identical change
  history on both copies, every press matched exactly once (unmatched 0, as many peer events as
  presses), the guest's filled = the sum of the raises and merged = the number of lowerings, no
  INPUT hold over 1 s.
--phases "D,J,SECS ...": net.sim delay D / jitter J ms for SECS s per phase (0,0 = clear), ls.state
  sampled every 0.5 s on both copies; per phase the ticks/s (all, first 5 s, after), delay range,
  INPUT holds and changes, then a per-second timeline with --timeline.
--adapt: --phases "0,0,20 D,J,60 0,0,90" with D,J from --adapt-sim (default 40 15) and the
  timeline: the delay over time, ticks/s per second, holds and mismatches.
Every mode ends with both copies' change histories (they must be identical).
Usage: python3 -I lag_test.py [--trials 40] [--button 40] [--presses 2] [--sim 30 10 [--compare]] [--side both|host|guest] [--json]
       python3 -I lag_test.py --steps "3,7,6,5,4,3,2,1,5,1,3" [--sim 30 10 --loss 10]
       python3 -I lag_test.py --phases "0,0,20 60,60,40 0,0,90" [--timeline]
       python3 -I lag_test.py --adapt [--adapt-sim 40 15]"""
import argparse
import json
import os
import random
import statistics
import sys
import threading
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
        sim = {"delay": a.sim[0], "jitter": a.sim[1], "loss": a.loss}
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
    res = {"case": name, "sim": sim, "secs": round(dt, 1), "per": per_side(ev, presses, end, a), "run": {}}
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


def per_side(ev, presses, end, a):
    """Each presser's local events matched with the peer's remote events of the same (epoch, tick)."""
    peer_of = {"host": "guest", "guest": "host"}
    out = {}
    for who in ("host", "guest"):
        peer = peer_of[who]
        remote, nremote = {}, 0
        for e in ev[peer].remote.values():
            if int(e["bits"], 16) & a.button:
                nremote += 1
                remote.setdefault((e["epoch"], e["tick"]), e)
        own, own1, pr, pr1, unmatched, nlocal = [], [], [], [], 0, 0
        for e in ev[who].local.values():
            if not int(e["bits"], 16) & a.button or not e["capMs"]: continue
            nlocal += 1
            if e["ranMs"]: own.append(e["ranMs"] - e["capMs"])
            if e["nextMs"]: own1.append(e["nextMs"] - e["capMs"])
            r = remote.get((e["epoch"], e["tick"]))
            if not r: unmatched += 1; continue
            if r["ranMs"]: pr.append(r["ranMs"] - e["capMs"])
            if r["nextMs"]: pr1.append(r["nextMs"] - e["capMs"])
        out[who] = {"presses": presses[who], "own": own, "own1": own1, "peer": pr, "peer1": pr1, "unmatched": unmatched,
                    "localEvents": nlocal, "peerEvents": nremote,   # a press seen twice by the peer (a repeated slot with an edge) would show here
                    "myDelay": end[who].get("myDelay"), "peerDelay": end[who].get("peerDelay")}
    return out


def show(res):
    sim = res["sim"]
    print(f"\n== {res['case']}" + (f" (net.sim delay {sim['delay']} jitter {sim['jitter']} ms)" if sim else "") + f", {res['secs']} s", flush=True)
    rh = res["run"]["host"]
    print(f"   delays: host {rh['hostDelay']} guest {rh['delay']} ticks ({rh['hostDelay'] * TICK_MS:.0f} / {rh['delay'] * TICK_MS:.0f} ms); "
          f"holdspin {rh['holdspin']} ms; soundsync {rh['soundSync']}")
    for who in ("host", "guest"):
        p = res["per"][who]
        print(f"   {who} presses ({p['presses']}, own delay {p['myDelay']} ticks = {(p['myDelay'] or 0) * TICK_MS:.0f} ms, unmatched {p['unmatched']}, "
              f"events {p['localEvents']} local / {p['peerEvents']} at the peer):")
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


# ---- adaptive guest delay ------------------------------------------------------------------------
def adapt(st):
    return st.get("adapt") or {}


def history(st):
    return [(h["epoch"], h["tick"], h["from"], h["to"]) for h in adapt(st).get("history") or []]


def show_histories(H, G):
    hh, hg = history(H.mod.call("ls.state")), history(G.mod.call("ls.state"))
    print(f"\nadapt history (epoch, tick, from, to)\n   host  {hh}\n   guest {hg}\n   {'identical' if hh == hg else 'DIFFER'}", flush=True)
    return hh == hg


def set_sim(copies, a, d, j):
    sim = dict(CLEAR, delay=d, jitter=j, loss=a.loss if (d or j) else 0)   # 0,0: CLEAR (no loss in clear phases or after the run)
    for side, c in copies.items():
        c.mod.call("net.sim", sim if a.side in ("both", side) else CLEAR)


def slim(st):
    ad = adapt(st)
    return {"tick": st.get("tick"), "epoch": st.get("epoch"), "delay": st.get("delay"), "mismatches": st.get("mismatches"), "dead": st.get("dead"),
            "input": (st.get("holdsBy") or {}).get("INPUT", 0), "held": st.get("held"), "holdReason": st.get("holdReason"), "holdMs": st.get("holdMs"),
            "ups": ad.get("ups", 0), "downs": ad.get("downs", 0), "filled": ad.get("filled", 0), "merged": ad.get("merged", 0),
            "pending": ad.get("pending"), "window": ad.get("window")}


def sample(H, G):
    return {"t": time.time(), "host": slim(H.mod.call("ls.state")), "guest": slim(G.mod.call("ls.state"))}


def rate(s0, s1, side="host"):
    a, b = s0[side], s1[side]
    if a["epoch"] != b["epoch"] or s1["t"] <= s0["t"]: return None
    return (b["tick"] - a["tick"]) / (s1["t"] - s0["t"])


def announce(H, value, timeout=15, in_ticks=0):
    """ls.delay until it is scheduled (a change in flight or the epoch's first second: retried).
    in_ticks: the change's tick S at least that far ahead (only ever later)."""
    t0 = time.time()
    while True:
        r = H.mod.call("ls.delay", {"value": value, "inTicks": in_ticks})
        if r.get("ok") or r.get("why") == "no change": return r
        if time.time() - t0 > timeout: return r
        time.sleep(0.1)


def wait_applied(H, G, value, n0, timeout=15):
    """Both copies have applied one more change (ups + downs) and run at value; the samples taken."""
    samples, t0 = [], time.time()
    while time.time() - t0 < timeout:
        s = sample(H, G); samples.append(s)
        if all(s[k]["delay"] == value and not s[k]["pending"] and s[k]["ups"] + s[k]["downs"] >= n0[k] + 1 for k in ("host", "guest")):
            return True, samples
        time.sleep(0.1)
    return False, samples


def max_input_hold(samples):
    return max([s[k]["holdMs"] or 0 for s in samples for k in ("host", "guest") if s[k]["held"] and s[k]["holdReason"] == "INPUT"] or [0])


def run_steps(H, G, a):
    copies = {"host": H, "guest": G}
    steps = [int(x) for x in a.steps.replace(",", " ").split()]
    H.mod.call("ls.adapt", {"on": False})
    if a.sim: set_sim(copies, a, a.sim[0], a.sim[1]); time.sleep(2)
    bad = []
    try:
        base = {n: lat(c, reset=True) for n, c in copies.items()}
        b0 = sample(H, G)
        ev = {n: Events(base[n]["seq"]) for n in copies}
        presses = {"host": 0, "guest": 0}
        raises = lowers = 0
        worst_hold = 0
        t0 = time.time()
        for v in steps:
            st = sample(H, G)
            cur = st["host"]["delay"]
            if v == cur:
                print(f"step {v}: already at {v}", flush=True)
            else:
                n0 = {k: st[k]["ups"] + st[k]["downs"] for k in ("host", "guest")}
                r = announce(H, v, in_ticks=30)   # S far enough out for the guest's tap train to start before it
                if not r.get("ok"):
                    print(f"step {v}: not announced ({r.get('why')})", flush=True); bad.append(f"step {v} not announced"); continue
                # Guest taps across S (1 frame held, 3 released: a merge never folds a release into the next
                # tap), from before S to past S + the new delay: some land in the filled slots of a raise or
                # the carried capture of a lowering, and per_side checks them (unmatched 0, seen once).
                taps = max(1, int((r["tick"] - r["now"]) / 4) + 6)
                lseq = max(ev["guest"].local or [0])
                def train():
                    for _ in range(taps): press(G, a.button, 1, 3)
                th = threading.Thread(target=train); th.start()
                ok, ss = wait_applied(H, G, v, n0)
                th.join()
                presses["guest"] += taps
                for n, c in copies.items(): ev[n].take(lat(c))
                hold = max_input_hold(ss); worst_hold = max(worst_hold, hold)
                S, lo_t, hi_t = r["tick"], r["tick"] + min(cur, v) - 1, r["tick"] + max(cur, v) + 1
                near = sum(1 for q, e in ev["guest"].local.items() if q > lseq and int(e["bits"], 16) & a.button and lo_t <= e["tick"] <= hi_t)
                print(f"step {cur} -> {v}: announced for tick {S} (at {r.get('now')}); applied on both: {ok}; longest INPUT hold seen {hold} ms; "
                      f"guest taps {taps}, {near} with a tick in [{lo_t}, {hi_t}]", flush=True)
                if not ok: bad.append(f"step {v} not applied on both copies")
                if v > cur: raises += v - cur
                else: lowers += 1
            for who in ("host", "guest") * a.step_trials:
                time.sleep(random.uniform(0, 0.3))
                for _ in range(a.presses): press(copies[who], a.button, a.frames, a.gap)
                presses[who] += a.presses
                for n, c in copies.items(): ev[n].take(lat(c))
        time.sleep(1)
        end = {n: lat(c) for n, c in copies.items()}
        for n in copies: ev[n].take(end[n])
        e1 = sample(H, G)
        dt = time.time() - t0
    finally:
        if a.sim: set_sim(copies, a, 0, 0)
        H.mod.call("ls.adapt", {"on": None})
    per = per_side(ev, presses, end, a)
    print(f"\n== steps {steps}" + (f" under net.sim {a.sim[0]}+-{a.sim[1]} ms loss {a.loss} %" if a.sim else "") + f", {dt:.0f} s")
    for who in ("host", "guest"):
        p = per[who]
        print(f"   {who}: presses {p['presses']}, local events {p['localEvents']}, peer events {p['peerEvents']}, unmatched {p['unmatched']}; "
              f"peer ms {fmt(p['peer'])}")
        if p["unmatched"] or p["peerEvents"] != p["localEvents"]: bad.append(f"{who} presses unmatched or seen twice")
    g0, g1 = b0["guest"], e1["guest"]
    filled, merged = g1["filled"] - g0["filled"], g1["merged"] - g0["merged"]
    print(f"   guest filled +{filled} (raises sum {raises}), merged +{merged} (lowerings {lowers}); longest INPUT hold at a transition {worst_hold} ms")
    if filled != raises or merged != lowers: bad.append("filled / merged do not match the steps")
    if worst_hold > 1000: bad.append("INPUT hold over 1 s")
    for k in ("host", "guest"):
        mm = e1[k]["mismatches"] - b0[k]["mismatches"]
        print(f"   {k}: mismatches +{mm} dead {e1[k]['dead']}")
        if mm or e1[k]["dead"]: bad.append(f"{k} mismatches / dead")
    if not show_histories(H, G): bad.append("histories differ")
    print("\nresult: " + ("FAIL: " + "; ".join(bad) if bad else "pass"), flush=True)
    return 1 if bad else 0


def run_phases(H, G, a, phases):
    copies = {"host": H, "guest": G}
    samples, marks = [], []
    try:
        for i, (d, j, secs) in enumerate(phases):
            set_sim(copies, a, d, j)
            marks.append((len(samples), d, j, secs))
            t_end = time.time() + secs
            while time.time() < t_end:
                samples.append(dict(sample(H, G), phase=i))
                time.sleep(max(0.0, 0.5 - (time.time() - samples[-1]["t"])))
    finally:
        set_sim(copies, a, 0, 0)
    bad = []
    print(f"\n== phases" + (f" (loss {a.loss} % while simulated)" if a.loss else ""))
    for i, (start, d, j, secs) in enumerate(marks):
        ss = [s for s in samples if s["phase"] == i]
        if len(ss) < 2: continue
        r_all = rate(ss[0], ss[-1])
        first = [s for s in ss if s["t"] - ss[0]["t"] <= 5]
        after = [s for s in ss if s["t"] - ss[0]["t"] >= 5]
        r5 = rate(first[0], first[-1]) if len(first) >= 2 else None
        ra = rate(after[0], after[-1]) if len(after) >= 2 else None
        dels = [s["host"]["delay"] for s in ss]
        h0, h1 = ss[0]["host"], ss[-1]["host"]
        steps = [b["host"]["delay"] - a_["host"]["delay"] for a_, b in zip(ss, ss[1:]) if b["host"]["delay"] != a_["host"]["delay"]]
        f = lambda x: f"{x:.1f}" if x is not None else "-"
        print(f"   phase {i}: sim {d}+-{j} ms, {secs} s: ticks/s {f(r_all)} (first 5 s {f(r5)}, after {f(ra)}); delay {dels[0]} -> {dels[-1]} "
              f"(min {min(dels)} max {max(dels)}, steps {steps}); INPUT holds +{h1['input'] - h0['input']}; ups +{h1['ups'] - h0['ups']} downs +{h1['downs'] - h0['downs']}; "
              f"mismatches +{h1['mismatches'] - h0['mismatches']}/+{ss[-1]['guest']['mismatches'] - ss[0]['guest']['mismatches']}", flush=True)
        # raises go straight to the delay that covers the measured lateness: a few at most per condition
        if sum(1 for s in steps if s > 0) > 3: bad.append(f"phase {i}: more than 3 raises")
    if a.timeline:
        print("\n   t(s)  phase  ticks/s  delay  INPUT holds  held  window p10/held60/rate60")
        t0, last = samples[0]["t"] if samples else 0, None
        for s in samples:
            if last is not None and s["t"] - last["t"] < 0.95: continue
            r = rate(last, s) if last else None
            w = s["host"]["window"] or {}
            print(f"   {s['t'] - t0:5.1f}  {s['phase']:5d}  {r if r is None else round(r, 1)!s:>7}  {s['host']['delay']!s:>5}  {s['host']['input']:>11}  "
                  f"{(s['host']['holdReason'] or '-') if s['host']['held'] else '-':>4}  {w.get('p10_60', 0):.1f}/{w.get('held60', 0):.0f}/{w.get('rate60', 0):.1f}")
            last = s
    if samples:
        for k in ("host", "guest"):
            mm = samples[-1][k]["mismatches"] - samples[0][k]["mismatches"]
            if mm or samples[-1][k]["dead"]: bad.append(f"{k} mismatches +{mm} / dead {samples[-1][k]['dead']}")
    if not show_histories(H, G): bad.append("histories differ")
    print("\nresult: " + ("FAIL: " + "; ".join(bad) if bad else "no mismatches, link alive (check the ticks/s and delay figures against the plan)"), flush=True)
    return 1 if bad else 0


def parse_phases(text):
    out = []
    for part in text.split():
        d, j, secs = (int(x) for x in part.split(","))
        out.append((d, j, secs))
    return out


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
    ap.add_argument("--loss", type=int, default=0, help="net.sim loss %% added to every simulated condition")
    ap.add_argument("--steps", help="adaptive delay: forced guest delays in order, e.g. \"3,7,6,5,4,3,2,1,5,1,3\"")
    ap.add_argument("--step-trials", type=int, default=3, help="--steps: press trials per player at each delay")
    ap.add_argument("--phases", help="adaptive delay: \"D,J,SECS ...\" net.sim phases (0,0 = clear)")
    ap.add_argument("--adapt", action="store_true", help="adaptive delay: clear 20 s, --adapt-sim 60 s, clear 90 s, with the timeline")
    ap.add_argument("--adapt-sim", type=int, nargs=2, default=(40, 15), metavar=("DELAY", "JITTER"))
    ap.add_argument("--timeline", action="store_true", help="--phases: a line per second")
    a = ap.parse_args()
    random.seed(a.seed)
    H, G = Copy("game"), Copy("game2")
    ok, sh, sg = check_ready(H, G)
    if not ok:
        print("lockstep is not running on both copies in one epoch: start a session first (lobby_test.py --load --up 1)")
        return 2
    if a.steps:
        return run_steps(H, G, a)
    if a.adapt:
        a.timeline = True
        return run_phases(H, G, a, [(0, 0, 20), (a.adapt_sim[0], a.adapt_sim[1], 60), (0, 0, 90)])
    if a.phases:
        return run_phases(H, G, a, parse_phases(a.phases))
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
    if not show_histories(H, G): bad.append("adapt histories")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
