#!/usr/bin/env python3
"""P1's looks on two copies in a lobby session (lockstep running; start from lobby_test.py --load).
For each label in --labels: the host picks it in game (lobby.pickLook: the host's in-game P1 list, the
same request as "/LOOK <label>"), both copies must show the shared P1 look label at once (look: P1 ->
... at tick T); then a dropped session and a rejoin (session_test's rejoin steps: the host's save is
loaded again on both) build P1 again: both copies must report P1 built with the look (lobby.state
p1lookOn), the log's "P1 look <label>: N extras built" line (the wig, accessories, helmet), 0 new
mismatches over --watch-ticks, and a screenshot of each copy (local/shots/p1look_<label>_<copy>.png).
Usage: python3 -I p1look_test.py [--labels gbs,nin,vmp,...] [--expect-area w12a] [--watch-ticks 600]"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
import session_test as st  # noqa: E402
from lobby_test import Copy  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
NEW = "gbs,nin,vmp,fat,ema,sol,cmb,cmd,cma"


def log_tail(c, since):
    with open(os.path.join(ROOT, c.game, "plugins", "mgs2coop.log"), errors="replace") as f:
        f.seek(since)
        return f.read()


def log_size(c):
    return os.path.getsize(os.path.join(ROOT, c.game, "plugins", "mgs2coop.log"))


def shot(c, tag):
    bmp = os.path.join(bot.SHOTS, f"p1look_{tag}_{c.game}.bmp")
    try:
        c.re.call("game.screenshot", {"path": bot.winpath(bmp)})
        bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
        os.remove(bmp)
    except Exception as ex:
        print(f"  screenshot {c.game}: {ex}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--labels", default=NEW)
    ap.add_argument("--expect-area", default="")
    ap.add_argument("--watch-ticks", type=int, default=600)
    ap.add_argument("--silence-ms", type=int, default=6000)
    ap.add_argument("--probe-wait", type=float, default=3.0)
    a = ap.parse_args()
    a.via = "bridge"
    H, G = Copy("game"), Copy("game2")
    results = []
    for lab in a.labels.split(","):
        print(f"== {lab}", flush=True)
        chk = st.Check()
        pos = {c.game: log_size(c) for c in (H, G)}
        r = H.mod.call("lobby.pickLook", {"label": lab})
        chk(r.get("ingame") and r.get("queued"), f"host's in-game pick queued: {r}")
        ok = st.wait_for(lambda: all(c.mod.call("lobby.state").get("p1look") == ("" if lab == "area" else lab) for c in (H, G)), 5)
        chk(ok is not None, f"shared P1 look '{lab}' on both ({[c.mod.call('lobby.state').get('p1look') for c in (H, G)]})")
        ticks = [re.findall(r"look: P1 -> .+? at tick (\d+)", log_tail(c, pos[c.game])) for c in (H, G)]
        chk(ticks[0] and ticks[0] == ticks[1], f"applied at the same tick on both: {ticks}")
        try:
            base = st.rj_baseline(H, G, chk)
            st.rj_drop(H, G, a, chk)
            st.rj_back(H, G, chk)
            st.rj_ask_prompt(H, G, a, chk)
            st.rj_accept_resume(H, G, a, chk, base)
        except Exception as ex:
            chk(False, f"rejoin: {type(ex).__name__}: {ex}")
        want = "" if lab == "area" else lab
        lbs = [c.mod.call("lobby.state") for c in (H, G)]
        chk(all(lb.get("p1lookOn") == want for lb in lbs), f"P1 built with '{want}' on both ({[lb.get('p1lookOn') for lb in lbs]})")
        for c in (H, G):
            t = log_tail(c, pos[c.game])
            m = re.findall(rf"P1 look {re.escape(lab)}: (\d+) extras built, (\d+) attach / (\d+) face actors", t)
            extra = [ln[13:] for ln in t.splitlines() if re.search(r"P1 (look|acc) ", ln)][-8:]
            print(f"  {c.game}: extras {m}", flush=True)
            for ln in extra: print(f"    {ln}", flush=True)
        time.sleep(1.0)
        shot(H, lab); shot(G, lab)
        results.append((lab, chk.ok))
        print(f"{lab}: {'PASS' if chk.ok else 'FAIL'}", flush=True)
    bad = [l for l, ok in results if not ok]
    print(f"{len(results) - len(bad)} of {len(results)} passed" + (f"; failed: {', '.join(bad)}" if bad else ""), flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
