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
After an end it prints both copies' session fields; check P2 (p2 null on both after ~1 s), the guest's
noSave, and that a save on the guest is refused (savedry 1 on the host for a host save).
Usage: python3 -I session_test.py SCENARIO [--stuck 15000]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402

KEYS = ("role", "active", "epoch", "tick", "held", "holdReason", "holdMs", "session", "sessionPhase", "endReason", "endAgoMs",
        "notice", "noticeReason", "countdownS", "peerSilenceMs", "peerProgressMs", "selfProgressMs", "stuckMs", "refusedMs",
        "refusedCount", "lastNetErr", "statusTx", "statusRx", "byeTx", "byeRx", "staleRx", "noSave", "p2RemovePending",
        "sockConnected", "menuNotice", "endMsg", "mismatches")


def show(tag, copies):
    for name, c in copies:
        st = c.mod.call("ls.state")
        print(f"{tag} {name}: " + " ".join(f"{k}={st.get(k)!r}" for k in KEYS) + f" p2={st.get('p2')} peerStatus={st.get('peerStatus')}", flush=True)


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
