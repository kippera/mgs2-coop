#!/usr/bin/env python3
"""Revive checks on a running lockstep session (see coop.cpp "revive" and the scratchpad revive_design.md).
--test picks the check (default "debug", the phase-0 prototype check below):
  debug  a player at life 0 goes down (thrown flat, then lying flat at life 1) instead of dying, stays down
         with its pad masked, and gets up on a debug revive (ls.revive), with 0 mismatching ticks;
  hold   the real revive, for each victim in --who: ls.kill the victim, check the HUD (life bar label
         "DOWN nn" on both copies' gauges, the notice lines), ls.place the partner --offset units from the
         victim (same tick on both copies), then the partner's own copy holds Triangle (pad.raw 0x10) for
         --partial of the hold time first (the count must reset on release), then for the whole hold time
         plus 1 s: the progress line shows, the partner's Triangle is masked (triMasked), the partner kneels
         (kneels, only with "revivecrouch 1"; default 0; a note, not a failure), the victim gets up (get-up,
         then stand) with life > 1, the "REVIVED" toast shows on both copies, 0 new mismatches, and the door
         settle after the up (revive.gates.exitHold) clears within 3 s;
  bleed  the victim (--who, first entry) goes down, ls.reviveBleed sets its bleed-out timer to --bleedticks
         (same tick on both copies; the label counts down), and at 0 the vanilla death and GM_GameOver run on
         both copies at the same tick (bleedouts + 1). The run stops at the game over (no CONTINUE pressed);
  both   --who's first entry goes down, then the other player gets lethal damage while the partner is down:
         it is not downed (refuse "partner down"), it dies the vanilla way and GM_GameOver runs on both
         copies at the same tick for that player. The run stops at the game over;
  downhit --who's first entry goes down from a real-hit kill (ls.kill hit 1: the body target's hit-pending
         bit w+0x878 bit 0 set, as in every combat death; the down line must log "hit pending 1"), then a
         second real hit while down: it costs bleed time and the victim stays down (downhits 0), or kills
         through "hit while down" (downhits 1 / bleed under the cost; the run stops at the game over); never
         a "lethal ... while down: vanilla" death kind. Then ls.revive.
--hit makes every ls.kill of the other tests a real hit as well (--types: damage types ORed into w+0x870).

Needs: both copies in gameplay under lockstep with P2 present (host = game, guest = game2), e.g. after
`lobby_test.py --load --up 1 --area w14a` (the w14a save has guards). The shared setting "revive" is on
by default (a "revive 0" line in the host's plugins/mgs2coop_net.txt turns it off; the guest adopts the
host's value; both builds must have the revive hooks, ls.state revive.hooked). Optional "revivedown 1" there: the down action is lying flat
0x5206D0 instead of thrown flat 0x524150 (the fallback). Since phase 1 a downed player bleeds out after
"revivebleed" seconds (default 60): for a --hold longer than that put "revivebleed 0" (no bleed-out) in
the host's config too, or the hold check fails with a game over.

For each victim in --who (default "2,1": P2, then P1):
  1. optional --pose crouch | prone | run on the victim's copy (bot pads; never R1);
  2. ls.kill {who, tick T} on both copies (lethal damage through the ordinary path);
  3. both copies: down, life 1, no 0x8000, no GM_GameOver in the log, the down action (524150) then lying
     flat (5206D0), the same on both;
  4. hold --hold seconds (default 180), every 5 s: still down and lying, life 1, no new mismatches;
  5. ls.revive {who, tick T2} on both copies: get-up 538640 then stand 51A790 (or prone base 51AFE0 under
     a low ceiling) on both (the mod's own watch, ls.state revive getupSeen / standSeen, must count one
     more on each copy), not down, life restored (> 1), no new mismatches.
The forced down action (ls.state forcedTo) must be the same on both copies and a down action.
A revive request is sent only while both copies are well before its tick; if the second copy still
refuses it, the first copy's request is withdrawn ({who, cancel: true}) and the run stops (setup).
Then with --deathcheck: --deathwho (default 2) is killed again, and once down ls.reviveKill: the vanilla
death and GM_GameOver must run on both copies (logged "gameover: GM_GameOver ... for P<who>"). The run
stops there (the game-over screen is left to the caller; no CONTINUE is pressed).

Usage: python3 -I revive_test.py [--test debug|hold|bleed|both|downhit] [--hit] [--types 0] [--who 2,1] [--hold 180]
                                 [--pose none|crouch|prone|run] [--lead 120] [--life 0] [--mode press|action]
                                 [--button 10] [--deathcheck] [--deathwho 2] [--area w14a]
                                 [--offset 150] [--partial 0.4] [--bleedticks 300]
--hold is the debug test's time down (seconds); the hold test's time comes from the shared setting
"revivehold" (ls.state revive.hold).
Exit code 0 PASS, 1 FAIL, 2 setup problem."""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from lobby_test import Copy, log_size, log_since  # noqa: E402

DOWN_ACTS = {"524150", "5206D0"}          # thrown flat, lying flat
LYING = {"5206D0", "52B4C0"}              # lying flat, hit while lying (goes back to lying)
UP_ACTS = {"538640", "51A790", "51AFE0"}  # get-up, stand base, prone base (low ceiling)
CROSS = 0x40
TRIANGLE = 0x10
KILL_EXTRA = {}   # --hit: ls.kill also sets the body target's hit-pending bit (the state of a real combat death)


def kill_req(who, tick):
    return dict({"who": who, "tick": tick}, **KILL_EXTRA)


class Fail(Exception):
    pass


class Setup(Exception):
    pass


def st(c):
    return c.mod.call("ls.state")


def rv(s, who):
    return s["revive"]["players"][who - 1]


def shot(c, tag):
    bmp = os.path.join(bot.SHOTS, f"revive_{tag}_{c.game}.bmp")
    try:
        c.re.call("game.screenshot", {"path": bot.winpath(bmp)})
        bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5)
        os.remove(bmp)
    except Exception as e:  # a screenshot is a nice-to-have
        print(f"  (screenshot {tag} on {c.game} failed: {e})", flush=True)


def ticks(cs):
    return [int(st(c)["tick"]) for c in cs]


def wait_tick(cs, t, timeout=60.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if min(ticks(cs)) > t:
            return
        time.sleep(0.2)
    raise Fail(f"the copies did not reach tick {t} in {timeout:.0f} s (ticks {ticks(cs)})")


def send_both(cs, method, req, margin=30):
    """Queues a tick request on both copies or on neither (see the docstring)."""
    now = ticks(cs)
    if max(now) + margin >= req["tick"]:
        raise Setup(f"{method}: tick {req['tick']} too close to the copies' ticks {now}")
    done = []
    for c in cs:
        try:
            print(f"  {c.game} {method} {c.mod.call(method, req)}", flush=True)
            done.append(c)
        except Exception as e:
            for d in done:
                try:
                    print(f"  {d.game} {method} cancel {d.mod.call(method, {'who': req['who'], 'cancel': True})}", flush=True)
                except Exception as e2:
                    print(f"  {d.game} {method} cancel failed: {e2}", flush=True)
            raise Setup(f"{c.game} refused {method} {req}: {e}")


def gameover_lines(c, since):
    return [ln for ln in log_since(c.game, since).splitlines() if "gameover: GM_GameOver" in ln]


def line(c, s, who):
    p = rv(s, who)
    return (f"{c.game:5} t{s['tick']:.0f} mm {s['mismatches']:.0f} | P{who} down {p['downed']} act {p['action']} life {p['life']:.0f} "
            f"stance {p['stance']:.0f} cnt {p['counter']:.0f} st {p['status']} | downs {p['downs']:.0f} ups {p['ups']:.0f} pins {p['pins']:.0f} "
            f"masked {p['masked']:.0f} refuse '{p['refuse']}'")


def pose(c, name, frames_run=210):
    """The victim's own copy presses for a pose (its lockstep input). Never R1 (the Stinger hides the overlay)."""
    raw = lambda b, frames, lx=128, ly=128, wait=False: c.re.call("pad.raw", {"buttons": f"{b:X}", "frames": frames, "lx": lx, "ly": ly, "wait": wait})
    if name == "crouch":
        raw(CROSS, 8, wait=True); time.sleep(0.8)
    elif name == "prone":   # crouch, then push the stick: the crouched player lies down and crawls
        raw(CROSS, 8, wait=True); time.sleep(0.6)
        raw(0, 30, ly=0, wait=True); time.sleep(0.6)
    elif name == "run":     # held through the kill tick (started by the caller's timing), not past it
        raw(0, frames_run, ly=0, wait=False)


def poll_actions(cs, who, secs, want_last, label):
    """Polls both copies for secs; returns the ordered distinct actions each copy showed for player who."""
    seen = {c.game: [] for c in cs}
    t0 = time.time()
    while time.time() - t0 < secs:
        for c in cs:
            a = rv(st(c), who)["action"]
            if not seen[c.game] or seen[c.game][-1] != a:
                seen[c.game].append(a)
        if all(seen[c.game] and seen[c.game][-1] in want_last for c in cs) and time.time() - t0 > 1.5:
            break
        time.sleep(0.05)
    for c in cs:
        print(f"  {label} {c.game}: actions {' -> '.join(seen[c.game])}", flush=True)
    return seen


def check_down(cs, who, logpos, mm0):
    for c in cs:
        s = st(c)
        p = rv(s, who)
        print("  " + line(c, s, who), flush=True)
        if not p["downed"]:
            raise Fail(f"{c.game}: P{who} is not down (refuse '{p['refuse']}', status {p['status']})")
        if int(p["life"]) != 1:
            raise Fail(f"{c.game}: P{who} life {p['life']:.0f}, not 1")
        if int(p["status"], 16) & 0x8000:
            raise Fail(f"{c.game}: P{who} has the dead bit 0x8000 (status {p['status']})")
        if p["action"] not in DOWN_ACTS | LYING:
            raise Fail(f"{c.game}: P{who} action {p['action']} is not a down action")
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
        if not s["active"] or s["dead"]:
            raise Fail(f"{c.game}: lockstep active {s['active']} dead {s['dead']}")
        go = gameover_lines(c, logpos[c.game])
        if go:
            raise Fail(f"{c.game}: GM_GameOver ran: {go[0]}")


def run_victim(cs, who, a, mm0, logpos):
    H, G = cs
    victim = H if who == 1 else G
    print(f"== P{who}: down, hold {a.hold:.0f} s, revive", flush=True)
    s0 = [st(c) for c in cs]
    for c, s in zip(cs, s0):
        if rv(s, who)["downed"]:
            raise Fail(f"{c.game}: P{who} is already down")
    if a.pose != "none":
        print(f"  pose {a.pose} on {victim.game}", flush=True)
        if a.pose != "run":
            pose(victim, a.pose)
    T = max(ticks(cs)) + a.lead
    if a.pose == "run":
        pose(victim, "run", frames_run=a.lead + 90)
    for c in cs:
        print(f"  {c.game} ls.kill {c.mod.call('ls.kill', kill_req(who, T))}", flush=True)
    wait_tick(cs, T)
    seen = poll_actions(cs, who, 10.0, LYING, "down")
    for c in cs:
        acts = seen[c.game]
        if "5206D0" not in acts:
            raise Fail(f"{c.game}: P{who} never reached lying flat 5206D0 (actions {acts})")
        if a.down == 0 and "524150" not in acts and "524150" not in log_since(c.game, logpos[c.game]):
            print(f"  note: {c.game} did not show thrown flat 524150 in the polls (it may have been shorter than a poll)", flush=True)
    fl = [ln for ln in log_since(H.game, logpos[H.game]).splitlines() if f"revive: P{who} " in ln]
    for ln in fl[-4:]:
        print(f"  host log: {ln.strip()}", flush=True)
    check_down(cs, who, logpos, mm0)
    ft = [rv(st(c), who)["forcedTo"] for c in cs]
    print(f"  forced down action: {ft}", flush=True)
    if len(set(ft)) != 1 or ft[0] not in DOWN_ACTS:
        raise Fail(f"forced down action {ft}: not the same down action on both copies")
    for c in cs:
        shot(c, f"p{who}_down")
    t0 = time.time()
    n = 0
    while time.time() - t0 < a.hold:
        time.sleep(min(5.0, max(0.0, a.hold - (time.time() - t0))))
        n += 1
        check_down(cs, who, logpos, mm0)
        if any(rv(st(c), who)["action"] not in LYING for c in cs):
            raise Fail(f"P{who} left the lying actions during the hold")
    print(f"  held down {time.time() - t0:.0f} s ({n} checks), OK", flush=True)
    for c in cs:
        shot(c, f"p{who}_held")
    g0 = {c.game: rv(st(c), who) for c in cs}
    T2 = max(ticks(cs)) + a.lead
    req = {"who": who, "tick": T2, "mode": a.mode, "button": a.button}
    if a.life > 0:
        req["life"] = a.life
    send_both(cs, "ls.revive", req)
    wait_tick(cs, T2)
    seen = poll_actions(cs, who, 12.0, {"51A790", "51AFE0"}, "up")
    t0 = time.time()
    while time.time() - t0 < 12 and any(rv(st(c), who)["standSeen"] <= g0[c.game]["standSeen"] for c in cs):
        time.sleep(0.25)
    for c in cs:
        acts = seen[c.game]
        s = st(c)
        p = rv(s, who)
        print("  " + line(c, s, who), flush=True)
        if p["downed"]:
            raise Fail(f"{c.game}: P{who} still down after the revive")
        print(f"  {c.game}: ups {g0[c.game]['ups']:.0f} -> {p['ups']:.0f}, getupSeen {g0[c.game]['getupSeen']:.0f} -> {p['getupSeen']:.0f}, "
              f"standSeen {g0[c.game]['standSeen']:.0f} -> {p['standSeen']:.0f}, defers {p['defers']:.0f}", flush=True)
        if p["ups"] <= g0[c.game]["ups"]:
            raise Fail(f"{c.game}: P{who} the revive was not applied (ups {p['ups']:.0f})")
        if p["getupSeen"] <= g0[c.game]["getupSeen"]:
            raise Fail(f"{c.game}: P{who} no get-up 538640 seen by the mod (actions {acts})")
        if p["standSeen"] <= g0[c.game]["standSeen"]:
            raise Fail(f"{c.game}: P{who} no stand 51A790 after the get-up seen by the mod (actions {acts})")
        if "538640" not in acts:
            print(f"  note: {c.game} did not show get-up 538640 in the polls (the mod saw it)", flush=True)
        if acts[-1] not in {"51A790", "51AFE0"}:
            raise Fail(f"{c.game}: P{who} did not get back to stand / prone (actions {acts})")
        if int(p["life"]) <= 1 or (a.life > 0 and int(p["life"]) > a.life):
            raise Fail(f"{c.game}: P{who} life {p['life']:.0f} after the revive")
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
        go = gameover_lines(c, logpos[c.game])
        if go:
            raise Fail(f"{c.game}: GM_GameOver ran: {go[0]}")
    for c in cs:
        shot(c, f"p{who}_up")
    print(f"  P{who} revived: OK", flush=True)


def deathcheck(cs, who, a, mm0, logpos):
    print(f"== deathcheck: P{who} down, then ls.reviveKill: the vanilla game over", flush=True)
    T = max(ticks(cs)) + a.lead
    for c in cs:
        print(f"  {c.game} ls.kill {c.mod.call('ls.kill', kill_req(who, T))}", flush=True)
    wait_tick(cs, T)
    poll_actions(cs, who, 6.0, LYING, "down")
    check_down(cs, who, logpos, mm0)
    pos2 = {c.game: log_size(c.game) for c in cs}
    T2 = max(ticks(cs)) + a.lead
    send_both(cs, "ls.reviveKill", {"who": who, "tick": T2})
    wait_tick(cs, T2)
    t0 = time.time()
    go = {}
    while time.time() - t0 < 15:
        go = {c.game: gameover_lines(c, pos2[c.game]) for c in cs}
        if all(go.values()):
            break
        time.sleep(0.5)
    for c in cs:
        s = st(c)
        print("  " + line(c, s, who), flush=True)
        print(f"  {c.game}: {go[c.game][0].strip() if go[c.game] else 'no GM_GameOver logged'}", flush=True)
        shot(c, f"p{who}_gameover")
    if not all(go.values()):
        raise Fail("GM_GameOver did not run on both copies")
    if not all(f"for P{who}" in go[c.game][0] for c in cs):
        raise Fail("GM_GameOver was not for the killed player on both copies")
    ticks_go = []
    for c in cs:
        for ln in go[c.game][:1]:
            ticks_go.append(ln.split(" tick ")[-1].strip())
    if len(set(ticks_go)) != 1:
        raise Fail(f"GM_GameOver ticks differ: {ticks_go}")
    mm = {c.game: st(c)["mismatches"] for c in cs}
    if any(mm[g] != mm0[g] for g in mm):
        raise Fail(f"mismatches {mm0} -> {mm}")
    print(f"  vanilla game over for P{who} on both copies at tick {ticks_go[0]}: OK (stopped here; no CONTINUE pressed)", flush=True)


def gauge_label(c, who):
    """The victim's life bar label as the game draws it (hud.gauges: the gauge in the player's work)."""
    for g in c.mod.call("hud.gauges")["gauges"]:
        if g["owner"] == f"p{who}":
            return g["name"]
    return None


def down_victim(cs, who, a, mm0, logpos):
    """ls.kill the victim on both copies at the same tick; returns once it lies down (checked)."""
    s0 = [st(c) for c in cs]
    for c, s in zip(cs, s0):
        if rv(s, who)["downed"]:
            raise Fail(f"{c.game}: P{who} is already down")
    T = max(ticks(cs)) + a.lead
    for c in cs:
        print(f"  {c.game} ls.kill {c.mod.call('ls.kill', kill_req(who, T))}", flush=True)
    wait_tick(cs, T)
    poll_actions(cs, who, 10.0, LYING, "down")
    check_down(cs, who, logpos, mm0)


def check_hud_down(cs, who):
    """Both copies: the victim's bar reads DOWN nn, the notice names the victim (or says YOU ARE DOWN on its own copy)."""
    H, G = cs
    t0 = time.time()
    while True:
        bad = []
        for c in cs:
            s = st(c)
            hud = s["revive"]["hud"]
            lab = gauge_label(c, who)
            own = (c is H) == (who == 1)
            want = "YOU ARE DOWN" if own else "HOLD TRIANGLE NEAR"   # the notice carries the time left: "X IS DOWN (42.89) - HOLD TRIANGLE ..."
            print(f"  hud {c.game}: gauge P{who} '{lab}' label{who} '{hud[f'label{who}']}' notice '{hud['notice']}' urgent {hud['urgent']}", flush=True)
            if not (lab or "").startswith("DOWN"):
                bad.append(f"{c.game}: P{who}'s life bar reads '{lab}', not DOWN nn")
            if want not in hud["notice"]:
                bad.append(f"{c.game}: notice '{hud['notice']}' lacks '{want}'")
        if not bad:
            return
        if time.time() - t0 > 3.0:
            raise Fail("; ".join(bad))
        time.sleep(0.5)


def run_hold(cs, who, a, mm0, logpos):
    """The real revive: the partner walks up (ls.place) and holds Triangle on its own copy."""
    H, G = cs
    r = 3 - who
    rc = H if r == 1 else G
    hold = int(st(H)["revive"]["hold"])
    crouch = bool(st(H)["revive"].get("crouch", False))
    print(f"== hold: P{who} down, P{r} revives it by holding Triangle {hold} ticks on {rc.game} (revivecrouch {int(crouch)})", flush=True)
    down_victim(cs, who, a, mm0, logpos)
    check_hud_down(cs, who)
    for c in cs:
        shot(c, f"hold_p{who}_down")
    pos = [rv(st(c), who)["pos"] for c in cs]
    if any(abs(pos[0][i] - pos[1][i]) > 1.0 for i in range(3)):
        raise Fail(f"P{who}'s position differs between the copies: {pos}")
    x, y, z = pos[0]
    T = max(ticks(cs)) + a.lead
    req = {"who": r, "x": x + a.offset, "y": y, "z": z, "tick": T}
    for c in cs:
        print(f"  {c.game} ls.place {c.mod.call('ls.place', req)}", flush=True)
    wait_tick(cs, T + 20)
    for c in cs:
        s = st(c)
        for _ in range(20):   # "freeze": a tick on which a player's update did not run (the count only waits); read again
            if s["revive"]["progressWhy"] != "freeze":
                break
            time.sleep(0.1)
            s = st(c)
        rp, dp = rv(s, r)["pos"], rv(s, who)["pos"]
        dist = ((rp[0] - dp[0]) ** 2 + (rp[2] - dp[2]) ** 2) ** 0.5
        why = s["revive"]["progressWhy"]
        print(f"  {c.game}: P{r} at {[round(v) for v in rp]}, {dist:.0f} from P{who} (reach {s['revive']['dist']:.0f}), progressWhy '{why}'", flush=True)
        if why != "not held":
            raise Setup(f"{c.game}: P{r} cannot revive here (progressWhy '{why}'; try another --offset or spot)")
    g0 = {c.game: (rv(st(c), who), rv(st(c), r)) for c in cs}
    if a.partial > 0:
        n = max(1, int(hold * a.partial))
        print(f"  partial hold: Triangle {n} ticks on {rc.game}, then released (the count must reset)", flush=True)
        rc.re.call("pad.raw", {"buttons": f"{TRIANGLE:X}", "frames": n, "lx": 128, "ly": 128, "wait": True})
        time.sleep(1.0)
        for c in cs:
            s = st(c)
            pv, pr = rv(s, who), rv(s, r)
            print(f"  {c.game}: progress {s['revive']['progress']:.0f} why '{s['revive']['progressWhy']}', P{r} progStarts {pr['progStarts']:.0f} progResets {pr['progResets']:.0f}", flush=True)
            if not pv["downed"]:
                raise Fail(f"{c.game}: P{who} got up after a partial hold of {n} of {hold} ticks")
            if pr["progResets"] <= g0[c.game][1]["progResets"]:
                raise Fail(f"{c.game}: P{r}'s count did not reset on release (progResets {pr['progResets']:.0f})")
        g0 = {c.game: (rv(st(c), who), rv(st(c), r)) for c in cs}
    print(f"  full hold: Triangle {hold + 60} ticks on {rc.game}", flush=True)
    rc.re.call("pad.raw", {"buttons": f"{TRIANGLE:X}", "frames": hold + 60, "lx": 128, "ly": 128, "wait": False})
    seen_prog = {c.game: 0 for c in cs}
    seen_line = {c.game: "" for c in cs}
    seen_toast = {c.game: "" for c in cs}
    stance_r = {c.game: set() for c in cs}
    acts = {c.game: [] for c in cs}
    t0 = time.time()
    while time.time() - t0 < hold / 60.0 + 14.0:
        done = True
        for c in cs:
            s = st(c)
            hud = s["revive"]["hud"]
            seen_prog[c.game] = max(seen_prog[c.game], int(s["revive"]["progress"]))
            if hud["progress"] and not seen_line[c.game]:
                seen_line[c.game] = hud["progress"]
            if "REVIVED" in hud["toast"]:
                seen_toast[c.game] = hud["toast"]
            stance_r[c.game].add(int(rv(s, r)["stance"]))
            act = rv(s, who)["action"]
            if not acts[c.game] or acts[c.game][-1] != act:
                acts[c.game].append(act)
            p = rv(s, who)
            if p["downed"] or p["standSeen"] <= g0[c.game][0]["standSeen"] or not seen_toast[c.game]:
                done = False
        if done:
            break
        time.sleep(0.1)
    for c in cs:
        s = st(c)
        p, pr = rv(s, who), rv(s, r)
        print("  " + line(c, s, who), flush=True)
        print(f"  {c.game}: max progress {seen_prog[c.game]} / {hold}, progress line '{seen_line[c.game]}', toast '{seen_toast[c.game]}', "
              f"P{who} actions {' -> '.join(acts[c.game])}", flush=True)
        print(f"  {c.game}: P{r} revives {g0[c.game][1]['revives']:.0f} -> {pr['revives']:.0f}, triMasked {g0[c.game][1]['triMasked']:.0f} -> {pr['triMasked']:.0f}, "
              f"kneels {g0[c.game][1]['kneels']:.0f} -> {pr['kneels']:.0f} (kneelWhy '{pr['kneelWhy']}', stances seen {sorted(stance_r[c.game])})", flush=True)
        if p["downed"]:
            raise Fail(f"{c.game}: P{who} still down after the hold (progressWhy '{s['revive']['progressWhy']}')")
        if pr["revives"] <= g0[c.game][1]["revives"]:
            raise Fail(f"{c.game}: P{r}'s revives did not count up (upWhy '{p['upWhy']}')")
        if p["standSeen"] <= g0[c.game][0]["standSeen"]:
            raise Fail(f"{c.game}: P{who} no get-up then stand seen by the mod (actions {acts[c.game]})")
        if int(p["life"]) <= 1:
            raise Fail(f"{c.game}: P{who} life {p['life']:.0f} after the revive")
        if pr["triMasked"] <= g0[c.game][1]["triMasked"]:
            raise Fail(f"{c.game}: P{r}'s Triangle was never masked")
        if not seen_line[c.game]:
            raise Fail(f"{c.game}: no progress line seen during the hold")
        if not seen_toast[c.game]:
            raise Fail(f"{c.game}: no REVIVED toast seen")
        if crouch and pr["kneels"] <= g0[c.game][1]["kneels"]:
            print(f"  note: {c.game}: P{r} did not kneel (kneelWhy '{pr['kneelWhy']}')", flush=True)
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
        go = gameover_lines(c, logpos[c.game])
        if go:
            raise Fail(f"{c.game}: GM_GameOver ran: {go[0]}")
        lab = gauge_label(c, who)
        if (lab or "").startswith("DOWN"):
            raise Fail(f"{c.game}: P{who}'s life bar still reads '{lab}' after the revive")
    lifes = [int(rv(st(c), who)["life"]) for c in cs]
    if len(set(lifes)) != 1:
        raise Fail(f"P{who}'s life differs between the copies: {lifes}")
    t0 = time.time()   # the exits wait a short settle after the up (review: the get-up ends first), then free
    while time.time() - t0 < 3.0 and any(st(c)["revive"]["gates"].get("exitHold") for c in cs):
        time.sleep(0.2)
    held = [c.game for c in cs if st(c)["revive"]["gates"].get("exitHold")]
    if held:
        raise Fail(f"exits still held 3 s after the revive on {held}")
    for c in cs:
        shot(c, f"hold_p{who}_up")
    print(f"  P{who} revived by P{r}'s hold: OK (life {lifes[0]})", flush=True)


def wait_gameover(cs, who, since, secs):
    t0 = time.time()
    go = {}
    while time.time() - t0 < secs:
        go = {c.game: gameover_lines(c, since[c.game]) for c in cs}
        if all(go.values()):
            break
        time.sleep(0.5)
    for c in cs:
        print(f"  {c.game}: {go[c.game][0].strip() if go.get(c.game) else 'no GM_GameOver logged'}", flush=True)
        shot(c, f"p{who}_gameover")
    if not all(go.values()):
        raise Fail("GM_GameOver did not run on both copies")
    if not all(f"for P{who}" in go[c.game][0] for c in cs):
        raise Fail(f"GM_GameOver was not for P{who} on both copies")
    tk = [go[c.game][0].split(" tick ")[-1].strip() for c in cs]
    if len(set(tk)) != 1:
        raise Fail(f"GM_GameOver ticks differ: {tk}")
    return tk[0]


def run_bleed(cs, who, a, mm0, logpos):
    print(f"== bleed: P{who} down, bleed-out timer set to {a.bleedticks} ticks: the vanilla game over", flush=True)
    if int(st(cs[0])["revive"]["bleedTicks"]) <= 0:
        raise Setup("revivebleed is 0 on the host (no bleed-out): remove it or set a positive value")
    down_victim(cs, who, a, mm0, logpos)
    check_hud_down(cs, who)
    g0 = {c.game: rv(st(c), who) for c in cs}
    pos2 = {c.game: log_size(c.game) for c in cs}
    T = max(ticks(cs)) + a.lead
    send_both(cs, "ls.reviveBleed", {"who": who, "tick": T, "ticks": a.bleedticks})
    wait_tick(cs, T + 5)
    labels = {c.game: [] for c in cs}
    t0 = time.time()
    while time.time() - t0 < a.bleedticks / 60.0 + 3.0:
        for c in cs:
            s = st(c)
            lab = s["revive"]["hud"][f"label{who}"]
            if lab and (not labels[c.game] or labels[c.game][-1] != lab):
                labels[c.game].append(lab)
            if s["revive"]["hud"]["urgent"] and "urgent" not in labels[c.game]:
                labels[c.game].append("urgent")
        if any(gameover_lines(c, pos2[c.game]) for c in cs):
            break
        time.sleep(0.25)
    for c in cs:
        print(f"  {c.game}: labels seen {labels[c.game]}", flush=True)
    tk = wait_gameover(cs, who, pos2, 20.0)
    for c in cs:
        s = st(c)
        p = rv(s, who)
        print("  " + line(c, s, who), flush=True)
        if p["bleedouts"] <= g0[c.game]["bleedouts"]:
            raise Fail(f"{c.game}: P{who} bleedouts did not count up (endWhy '{p['endWhy']}')")
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
        if len(labels[c.game]) < 2:
            print(f"  note: {c.game}: the DOWN label did not visibly count down ({labels[c.game]})", flush=True)
    print(f"  P{who} bled out: vanilla game over on both copies at tick {tk}: OK (stopped here; no CONTINUE pressed)", flush=True)


def run_both(cs, who, a, mm0, logpos):
    other = 3 - who
    print(f"== both: P{who} down, then lethal damage to P{other}: no second down, the vanilla game over", flush=True)
    down_victim(cs, who, a, mm0, logpos)
    g0 = {c.game: rv(st(c), other) for c in cs}
    pos2 = {c.game: log_size(c.game) for c in cs}
    T = max(ticks(cs)) + a.lead
    for c in cs:
        print(f"  {c.game} ls.kill {c.mod.call('ls.kill', kill_req(other, T))}", flush=True)
    wait_tick(cs, T)
    tk = wait_gameover(cs, other, pos2, 20.0)
    for c in cs:
        s = st(c)
        p = rv(s, other)
        print("  " + line(c, s, other), flush=True)
        if p["downs"] != g0[c.game]["downs"]:
            raise Fail(f"{c.game}: P{other} went down although P{who} was down")
        if p["refuse"] not in ("partner down", "game over"):   # the refusal is refreshed: 'game over' once the vanilla game over runs
            raise Fail(f"{c.game}: P{other} refuse '{p['refuse']}', not 'partner down'")
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
    print(f"  both down: vanilla game over for P{other} on both copies at tick {tk}: OK (stopped here; no CONTINUE pressed)", flush=True)


def run_downhit(cs, who, a, mm0, logpos):
    """The victim goes down from a real-hit kill (pending bit set), then takes a second real hit while down:
    it must cost bleed time (downhits 0) or kill through 'hit while down' (downhits 1 / bleed under the cost),
    never the old 'lethal ... while down: vanilla' death kind."""
    print(f"== downhit: P{who} down from a hit, then hit again while down", flush=True)
    down_victim(cs, who, a, mm0, logpos)
    for c in cs:
        dl = [ln for ln in log_since(c.game, logpos[c.game]).splitlines() if f"revive: P{who} down at" in ln]
        print(f"  {c.game}: {dl[-1].strip() if dl else 'no down line'}", flush=True)
        if not dl or "hit pending 1" not in dl[-1]:
            raise Fail(f"{c.game}: the down was not from a pending hit (run with --hit)")
    time.sleep(2.0)
    g0 = {c.game: rv(st(c), who) for c in cs}
    pos2 = {c.game: log_size(c.game) for c in cs}
    T = max(ticks(cs)) + a.lead
    for c in cs:
        print(f"  {c.game} ls.kill {c.mod.call('ls.kill', kill_req(who, T))}", flush=True)
    wait_tick(cs, T + 10)
    time.sleep(1.0)
    killed = False
    for c in cs:
        s = st(c)
        p = rv(s, who)
        print("  " + line(c, s, who), flush=True)
        for ln in log_since(c.game, pos2[c.game]).splitlines():
            if f"revive: P{who} " in ln:
                print(f"    {c.game}: {ln.strip()}", flush=True)
        if p["deathKinds"] != g0[c.game]["deathKinds"]:
            raise Fail(f"{c.game}: the hit while down was taken as a death kind (endWhy '{p['endWhy']}')")
        if s["mismatches"] != mm0[c.game]:
            raise Fail(f"{c.game}: mismatches {mm0[c.game]:.0f} -> {s['mismatches']:.0f}")
        if p["hitCosts"] > g0[c.game]["hitCosts"]:
            if not p["downed"] or int(p["bleed"]) >= int(g0[c.game]["bleed"]) and int(g0[c.game]["bleed"]) > 0:
                raise Fail(f"{c.game}: hit cost counted but P{who} down {p['downed']} bleed {g0[c.game]['bleed']:.0f} -> {p['bleed']:.0f}")
        elif p["hitKills"] > g0[c.game]["hitKills"]:
            killed = True
        else:
            raise Fail(f"{c.game}: the hit while down was not seen (hitCosts / hitKills unchanged)")
    if killed:
        tk = wait_gameover(cs, who, pos2, 20.0)
        print(f"  the hit while down killed P{who} (downhits 1 or bleed under the cost): game over at tick {tk}: OK (stopped here)", flush=True)
        return
    print(f"  the hit while down cost bleed time and P{who} stayed down: OK", flush=True)
    T2 = max(ticks(cs)) + a.lead
    send_both(cs, "ls.revive", {"who": who, "tick": T2, "mode": a.mode, "button": a.button})
    wait_tick(cs, T2)
    poll_actions(cs, who, 12.0, {"51A790", "51AFE0"}, "up")
    for c in cs:
        if rv(st(c), who)["downed"]:
            raise Fail(f"{c.game}: P{who} still down after the revive")
    print(f"  P{who} revived: OK", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--test", default="debug", choices=("debug", "hold", "bleed", "both", "downhit"), help="which check (see the docstring)")
    ap.add_argument("--hit", action="store_true", help="ls.kill as a real hit: also the body target's hit-pending bit (downhit implies it)")
    ap.add_argument("--types", default="0", help="with --hit: damage types ORed into w+0x870 (hex; 0 = the reaction's small-hit branch)")
    ap.add_argument("--who", default="2,1", help="victims in order (comma list of 1 / 2; bleed / both use the first)")
    ap.add_argument("--hold", type=float, default=180.0, help="seconds to keep each victim down")
    ap.add_argument("--pose", default="none", choices=("none", "crouch", "prone", "run"))
    ap.add_argument("--lead", type=int, default=120, help="ticks between a request and its tick")
    ap.add_argument("--life", type=int, default=0, help="life after the revive (0: the mod's default, revivelife %% of max)")
    ap.add_argument("--mode", default="press", choices=("press", "action"), help="revive by one injected press (default) or the forced get-up action")
    ap.add_argument("--button", default="10", help="press mode: the button (hex PS2 bits; 10 = Triangle)")
    ap.add_argument("--deathcheck", action="store_true")
    ap.add_argument("--deathwho", type=int, default=2, choices=(1, 2))
    ap.add_argument("--area", default="w14a", help="the area both copies must be in ('' = any)")
    ap.add_argument("--offset", type=float, default=150.0, help="hold: the partner is placed this far from the victim (x)")
    ap.add_argument("--partial", type=float, default=0.4, help="hold: first hold this share of the hold time and release (0: skip)")
    ap.add_argument("--bleedticks", type=int, default=300, help="bleed: the bleed-out timer set once the victim is down (ticks)")
    a = ap.parse_args()
    if a.hit or a.test == "downhit":
        KILL_EXTRA.update({"hit": 1, "types": int(a.types, 16)})
    if a.lead < 40:
        print("--lead must be at least 40 ticks (a request is sent only 30 ticks or more before its tick)"); return 2
    H, G = Copy("game"), Copy("game2")
    cs = (H, G)
    s = [st(c) for c in cs]
    for c, x in zip(cs, s):
        r = x.get("revive")
        if not r:
            print(f"{c.game}: ls.state has no 'revive' (an older build)"); return 2
        if not (x["active"] and not x["dead"]):
            print(f"{c.game}: lockstep is not running"); return 2
        if not r["on"] or not r["hooked"]:
            print(f"{c.game}: revive on {r['on']} hooked {r['hooked']} (revive is on by default: remove any 'revive 0' line from the host's plugins/mgs2coop_net.txt)"); return 2
        if not x.get("p2"):
            print(f"{c.game}: no P2"); return 2
        area = c.state()["area"]
        if a.area and area != a.area:
            print(f"{c.game}: area {area}, not {a.area} (--area '' for any)"); return 2
    a.down = int(s[0]["revive"]["down"])
    if s[0]["epoch"] != s[1]["epoch"]:
        print(f"epochs differ: {s[0]['epoch']} / {s[1]['epoch']}"); return 2
    mm0 = {c.game: x["mismatches"] for c, x in zip(cs, s)}
    logpos = {c.game: log_size(c.game) for c in cs}
    print(f"start: epoch {s[0]['epoch']:.0f} ticks {ticks(cs)} mismatches {mm0} down action {'lying flat' if a.down == 1 else 'thrown flat'}", flush=True)
    try:
        whos = [int(x) for x in a.who.split(",") if x.strip()]
        if a.test == "debug":
            for w in whos:
                run_victim(cs, w, a, mm0, logpos)
            if a.deathcheck:
                deathcheck(cs, a.deathwho, a, mm0, logpos)
        elif a.test == "hold":
            for w in whos:
                run_hold(cs, w, a, mm0, logpos)
        elif a.test == "bleed":
            run_bleed(cs, whos[0], a, mm0, logpos)
        elif a.test == "downhit":
            run_downhit(cs, whos[0], a, mm0, logpos)
        else:
            run_both(cs, whos[0], a, mm0, logpos)
    except Setup as e:
        print(f"SETUP: {e}", flush=True)
        return 2
    except Fail as e:
        print(f"FAIL: {e}", flush=True)
        for c in cs:
            try:
                x = st(c)
                for w in (1, 2):
                    print("  " + line(c, x, w), flush=True)
                shot(c, "fail")
            except Exception:
                pass
        return 1
    print("PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
