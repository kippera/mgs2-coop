#!/usr/bin/env python3
"""Measure how lockstep copes with simulated network trouble. Both copies must be in game with
lockstep running (e.g. after lobby_test.py --load). For each condition, net.sim is set on both
copies (each copy's sends), the session runs for --secs seconds, and the change in tick, stalls,
stall time, mismatches and the dead flag is printed; then the simulator is cleared.
With --session (lobby sessions only) the 20 s / 120 s session rules apply instead of the dead flag:
each line also shows session, sessionPhase and endReason, and the run stops once a session ended.
--side host|guest applies the condition to that copy's sends only (default both).
Each line also shows the guest delay before -> after and the adaptive delay's changes (ups / downs,
see "adaptive guest delay" in coop.cpp); at the end both copies' change histories are printed and
compared (they must be identical: (epoch, tick, from, to)). --noadapt turns the host's controller
off for the run (ls.adapt) and back to its config value after.
guestslow1 / guestslow3: no network trouble; the guest holds random ticks (ls.holdtest on the guest
only, whatever --side), so its frames run 1 % / about 4 % slower than the host's, like a guest
display at 59.94 Hz against the host's 60.00 Hz limiter (real1, more of it). Latency it is not: the
host's adaptive guest delay must not raise for it past the round trip's ceiling (ls.state adapt
"ceiling": the lobby's pick or the pings' need, + 2); the host's line says "ok", "raised, within
the ceiling", "CHECK: ..." (past the ceiling, within what a hold-limited raise may reach) or
"FAIL: ...".
Usage: python3 -I netsim_test.py [--secs 10] [--only NAME ...] [--session] [--side both|host|guest]"""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy

CONDITIONS = [
    ("clean", {}),
    ("loss10", {"loss": 10}),
    ("loss20", {"loss": 20}),
    ("loss30", {"loss": 30}),
    ("lag30j30", {"delay": 30, "jitter": 30}),
    ("lag60j60", {"delay": 60, "jitter": 60}),
    ("outage3s", {"outage": 3000}),
    ("outage8s", {"outage": 8000}),
    ("outage15s", {"outage": 15000}),
    ("outage25s", {"outage": 25000}),   # sessions: both end at about 20 s (NO SIGNAL; with --side, the other on the BYE)
    ("guestslow1", {"gholdtest": {"pct": 1, "max": 1}}),   # the guest's frames 1 % slower (a clock / display difference)
    ("guestslow3", {"gholdtest": {"pct": 3, "max": 2}}),   # about 4 % slower
]
CLEAR = {"loss": 0, "delay": 0, "jitter": 0, "outage": 0}


def snap(c):
    st = c.mod.call("ls.state")
    d = {k: st.get(k) for k in ("tick", "stalls", "stallMs", "mismatches", "dead", "active", "epoch", "needReplies", "prevReplies",
                                "session", "sessionPhase", "endReason", "role", "delay")}
    ad = st.get("adapt") or {}
    d.update(ups=ad.get("ups", 0), downs=ad.get("downs", 0), on=ad.get("on"), ceiling=ad.get("ceiling"), amax=ad.get("max"), need=ad.get("rttNeed"),
             history=[(h["epoch"], h["tick"], h["from"], h["to"]) for h in ad.get("history") or []])
    return d


def slow_verdict(x, y):
    if y["ups"] == x["ups"]: return "ok"
    # the run's changes: the last (ups + downs) entries of the 16-entry history ring
    n = (y["ups"] - x["ups"]) + (y["downs"] - x["downs"])
    top = max([h[3] for h in y["history"][-n:]] + [y.get("delay") or 0])
    # the ceiling as read before and after the run (the code reads it at the raise; it moves with the pings)
    ceils = [c for c in (x.get("ceiling"), y.get("ceiling")) if c is not None]
    if not ceils: return f"raised to {top} (no ceiling reported)"
    ceil = max(ceils)
    if top <= ceil: return f"raised to {top}, within the ceiling {ceil}"
    hold_cap = max(y.get("amax") or 0, y.get("need") or 0)   # a hold-limited raise with the guest waiting on the link may go to adaptmax / the pings' need
    if top <= hold_cap: return f"CHECK: raised to {top} past the ceiling {ceil} (a hold-limited raise may go to {hold_cap}; the guest should be ahead here, see the host log)"
    return f"FAIL: raised to {top} past the ceiling {ceil} and adaptmax / need {hold_cap}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--secs", type=float, default=10)
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--session", action="store_true", help="lobby session: report the session end instead of stopping on dead")
    ap.add_argument("--side", default="both", choices=("both", "host", "guest"))
    ap.add_argument("--noadapt", action="store_true", help="the host's adaptive guest delay off for the run")
    a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    if a.noadapt: H.mod.call("ls.adapt", {"on": False})
    try:
        return run(H, G, a)
    finally:
        if a.noadapt: H.mod.call("ls.adapt", {"on": None})


def run(H, G, a):
    sim_on = [c for c, n in ((H, "host"), (G, "guest")) if a.side in ("both", n)]
    for name, sim in CONDITIONS:
        if a.only and name not in a.only: continue
        b = [snap(c) for c in (H, G)]
        t0 = time.time()
        ght = sim.get("gholdtest")
        if ght: G.mod.call("ls.holdtest", ght)
        else:
            for c in sim_on: c.mod.call("net.sim", dict(CLEAR, **sim))
        time.sleep(a.secs + sim.get("outage", 0) / 1000)
        if ght: G.mod.call("ls.holdtest", {"pct": 0})
        for c in (H, G): c.mod.call("net.sim", CLEAR)
        time.sleep(2)
        dt = time.time() - t0
        e = [snap(c) for c in (H, G)]
        for c, x, y in zip(("host", "guest"), b, e):
            ticks = (y["tick"] or 0) - (x["tick"] or 0) if y["epoch"] == x["epoch"] else None
            print(f"{name:10s} {c:5s} ticks {ticks} in {dt:.1f}s ({(ticks or 0) / dt:.0f}/s) stalls +{y['stalls'] - x['stalls']} "
                  f"stall ms +{y['stallMs'] - x['stallMs']} mismatches +{y['mismatches'] - x['mismatches']} dead {y['dead']} active {y['active']} "
                  f"needReplies +{(y.get('needReplies') or 0) - (x.get('needReplies') or 0)} "
                  f"delay {x.get('delay')}->{y.get('delay')} ups +{y['ups'] - x['ups']} downs +{y['downs'] - x['downs']} adapt {y.get('on')}"
                  + (f" session {y.get('session')} phase {y.get('sessionPhase')} endReason '{y.get('endReason')}' role {y.get('role')}" if a.session else "")
                  + (f" {slow_verdict(x, y)}" if ght and c == "host" and y.get("on") else ""), flush=True)
        if a.session:
            if any(not y.get("session") for y in e):
                print(f"{name}: a session ended; stopping the run here", flush=True)
                break
        elif any(y["dead"] for y in e):
            print(f"{name}: lockstep went dead; stopping the run here", flush=True)
            break
    hh, hg = snap(H)["history"], snap(G)["history"]
    print(f"adapt history host  {hh}\nadapt history guest {hg}\nhistories {'identical' if hh == hg else 'DIFFER'}", flush=True)
    return 0 if hh == hg else 1


if __name__ == "__main__":
    sys.exit(main())
