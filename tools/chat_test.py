#!/usr/bin/env python3
"""Chat between the players on two copies on this PC. Both copies must be in game in a lobby session
with lockstep running (e.g. right after lobby_test.py --load) and P2 spawned. The host is copy "game"
(P1), the guest "game2" (P2). Checks:
  bridge   chat.send from each side; the other side's chat.state log has it (and the sender's own)
  box      the host opens the chat box with its chat key (re bridge win.key), types "HI P2 WASD" and
           holds Left while the box is open, then Enter: the draft is right, the guest gets the
           message, P1 did not move while typing (ls.state p1, x/z) and the host's neutralTicks rose.
           Before that a control: Left held with the box closed must move P1 (else the movement check
           is inconclusive). Then Esc: the box closes, nothing is sent.
  quick    the guest holds R3 + d-pad up (re bridge pad.raw): the host gets preset 0 from P2, P2 did
           not move (the d-pad was removed from P2's input), the guest's stripTicks rose
At the end lockstep mismatches must not have risen on either copy.
Usage: python3 -I chat_test.py [--only bridge|box|quick] [--shots]"""
import argparse
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lobby_test import Copy  # noqa: E402

R3, UP = 0x400, 0x1000
VK_LEFT, VK_RETURN, VK_ESCAPE, VK_SPACE = 0x25, 0x0D, 0x1B, 0x20
FAILS = []


def check(ok, what):
    print(f"{'PASS' if ok else 'FAIL'}: {what}", flush=True)
    if not ok: FAILS.append(what)
    return ok


def chat(c):
    return c.mod.call("chat.state")


def ls(c):
    return c.mod.call("ls.state")


def flat(p):   # x/z distance (the height wobbles while standing)
    return lambda q: math.hypot(q[0] - p[0], q[2] - p[2]) if p and q else float("nan")


def key(c, vk, hold=70, gap=0.12):
    c.re.call("win.key", {"vk": vk, "holdMs": hold})
    time.sleep(gap)


def type_text(c, text):
    for ch in text:
        key(c, VK_SPACE if ch == " " else ord(ch))


def wait_log(c, who, text, limit=3.0):
    t0 = time.time()
    while time.time() - t0 < limit:
        st = chat(c)
        for e in st["log"]:
            if int(e["who"]) == who and e["text"] == text and e["ageMs"] < 15000: return e, time.time() - t0
        time.sleep(0.1)
    return None, limit


def test_bridge(H, G):
    for (src, dst, who, text) in ((H, G, 1, "HELLO FROM P1"), (G, H, 2, "HELLO FROM P2")):
        r = src.mod.call("chat.send", {"text": text.lower()})   # lower case comes out upper case
        check(r.get("sent") and r.get("text") == text, f"chat.send on P{who}: {r}")
        e, dt = wait_log(dst, who, text)
        check(e is not None, f"P{3 - who} received \"{text}\" from P{who} ({dt:.2f} s)")
        e, _ = wait_log(src, who, text, limit=0.5)
        check(e is not None, f"P{who}'s own screen shows \"{text}\"")


def test_box(H, G, shots):
    st = chat(H)
    k = int(st["key"])
    check(k != 0, f"host chat key {k:02X} ({st['keyNote']}); game bindings {st['bindings']}")
    if not k: return
    # control: with the box closed, Left moves P1
    p0 = ls(H)["p1"]
    key(H, VK_LEFT, hold=800, gap=0.6)
    p1 = ls(H)["p1"]
    moved = flat(p0)(p1)
    control = moved > 30
    print(f"control: Left with the box closed moved P1 by {moved:.0f}", flush=True)
    if not control: print("WARNING: the control move did not register; the 'did not move' check below is inconclusive", flush=True)
    time.sleep(1.0)
    rx0 = chat(G)["rx"]; nt0 = chat(H)["neutralTicks"]
    before = ls(H)["p1"]; before_g = ls(G)["p1"]
    key(H, k, gap=0.3)
    check(chat(H)["open"], "the chat key opened the box on the host")
    type_text(H, "HI P2 ")
    key(H, VK_LEFT, hold=800, gap=0.3)   # movement while typing: must not move P1
    type_text(H, "WASD")
    st = chat(H)
    check(st["draft"] == "HI P2 WASD", f"draft {st['draft']!r}")
    if shots: H.shot("chat_box")
    mid, mid_g = ls(H)["p1"], ls(G)["p1"]
    d, dg = flat(before)(mid), flat(before_g)(mid_g)
    check(d < 10 and dg < 10, f"P1 did not move while typing: {d:.1f} on the host, {dg:.1f} on the guest{'' if control else ' (inconclusive: control failed)'}")
    check(st["neutralTicks"] > nt0, f"the host's input was neutral for {st['neutralTicks'] - nt0:.0f} ticks")
    key(H, VK_RETURN, gap=0.3)
    check(not chat(H)["open"], "Enter closed the box")
    e, dt = wait_log(G, 1, "HI P2 WASD")
    check(e is not None, f"the guest received the typed message ({dt:.2f} s)")
    if shots: H.shot("chat_sent"); G.shot("chat_sent")
    time.sleep(1.0)
    after = ls(H)["p1"]
    check(flat(before)(after) < 10, f"P1 still in place after Enter ({flat(before)(after):.1f})")
    # Esc cancels: nothing sent
    rx1 = chat(G)["rx"]
    key(H, k, gap=0.3); type_text(H, "X"); key(H, VK_ESCAPE, gap=0.5)
    st = chat(H)
    check(not st["open"] and st["draft"] == "", f"Esc closed the box and dropped the draft (open {st['open']}, draft {st['draft']!r})")
    time.sleep(0.5)
    check(chat(G)["rx"] == rx1, "Esc sent nothing")
    check(rx1 == rx0 + 1, f"exactly one typed message arrived (rx {rx0:.0f} -> {rx1:.0f})")


def test_quick(H, G):
    st = chat(G)
    want = st["presets"][0]["text"]
    s0 = st["stripTicks"]; q0 = st["quickSent"]
    p2_before = ls(H)["p2"]
    G.re.call("pad.raw", {"buttons": f"{R3 | UP:X}", "frames": 8, "after": 6, "lx": 128, "ly": 128, "wait": True})
    e, dt = wait_log(H, 2, want)
    check(e is not None and e.get("kind") == "quick", f"the host received P2's quick chat \"{want}\" ({dt:.2f} s): {e}")
    st = chat(G)
    check(st["quickSent"] == q0 + 1, f"one preset sent (quickSent {q0:.0f} -> {st['quickSent']:.0f})")
    check(st["stripTicks"] > s0, f"R3 + d-pad removed from P2's input for {st['stripTicks'] - s0:.0f} ticks")
    time.sleep(0.5)
    p2_after = ls(H)["p2"]
    d = flat(p2_before)(p2_after)
    check(d < 10, f"P2 did not walk with the d-pad while R3 was held ({d:.1f})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", choices=("bridge", "box", "quick"))
    ap.add_argument("--shots", action="store_true", help="screenshots of the box and the message (local/shots/lobbytest_chat_*)")
    a = ap.parse_args()
    H, G = Copy("game"), Copy("game2")
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        print(f"{n}: session {st.get('session')} active {st.get('active')} epoch {st.get('epoch')} tick {st.get('tick')} mismatches {st.get('mismatches')} p1 {st.get('p1')} p2 {st.get('p2')}", flush=True)
        if not (st.get("session") and st.get("active")):
            print(f"{n}: not in a lobby session with lockstep running; start one first (lobby_test.py --load)", flush=True)
            return 2
    mm0 = {n: ls(c)["mismatches"] for n, c in (("host", H), ("guest", G))}
    if a.only in (None, "bridge"): test_bridge(H, G)
    if a.only in (None, "box"): test_box(H, G, a.shots)
    if a.only in (None, "quick"): test_quick(H, G)
    time.sleep(1.0)
    for n, c in (("host", H), ("guest", G)):
        st = ls(c)
        check(st["mismatches"] == mm0[n] and st.get("active"), f"{n}: lockstep mismatches {mm0[n]:.0f} -> {st['mismatches']:.0f}, still active {st.get('active')}")
        cs = chat(c)
        print(f"{n} chat: tx {cs['tx']:.0f} rx {cs['rx']:.0f} acked {cs['acked']:.0f} resends {cs['resends']:.0f} lost {cs['lost']:.0f} dups {cs['dups']:.0f} outbox {cs['outbox']:.0f}", flush=True)
    print("ALL PASSED" if not FAILS else f"{len(FAILS)} FAILED", flush=True)
    return 0 if not FAILS else 1


if __name__ == "__main__":
    sys.exit(main())
