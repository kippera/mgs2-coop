#!/usr/bin/env python3
"""First-person look prediction on the guest (lockstep pair in gameplay, e.g. after lobby_test.py --load).
The guest's bot holds R1 (first person) on controller 2 and turns with the stick in steps (left,
right, up, down; then short taps), with fpv.predict on. fpv.predict scores each prediction against
the view the game later draws for that tick (errDeg) next to the error of drawing no prediction
(err0Deg). PASS: errDeg below half of err0Deg over the turning, lockstep mismatches unchanged.
Optional --shots: guest screenshots while turning. --lag N sets fpv.predict's lag first.
Usage: python3 -I fpv_predict_test.py [--lag N] [--stick l|r] [--shots]"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bot  # noqa: E402
from lobby_test import Copy  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lag", type=int, default=None)
    ap.add_argument("--stick", default="l")
    ap.add_argument("--shots", action="store_true")
    ap.add_argument("--weapon", type=int, default=0, help="give and equip P2 this weapon first (1 = M9), for --aim where the save has none")
    ap.add_argument("--models", type=int, default=None, help="fpv.predict models bits for the run (11: arms, arm mesh and gun turned with the view)")
    ap.add_argument("--aim", action="store_true", help="hold Square too (the gun raised: hands and gun in view); shots with the prediction on and off")
    a = ap.parse_args()
    host, guest = Copy("game"), Copy("game2")
    if a.weapon:
        t = int(max(host.mod.call("ls.state")["tick"], guest.mod.call("ls.state")["tick"])) + 60
        for c in (host, guest): c.mod.call("ls.give", {"who": 2, "kind": "weapon", "id": a.weapon, "count": 30, "tick": t})
        time.sleep(1.5)
        t = int(max(host.mod.call("ls.state")["tick"], guest.mod.call("ls.state")["tick"])) + 60
        print("equip:", [c.mod.call("ls.equip", {"who": 2, "kind": "weapon", "id": a.weapon, "tick": t, "force": 1}) for c in (host, guest)], flush=True)
        time.sleep(2)
    st = guest.mod.call("ls.state")
    mm0 = host.mod.call("ls.state").get("mismatches", 0)
    print("guest delay", st.get("delay"), "epoch", st.get("epoch"), "tick", st.get("tick"), flush=True)
    p = {"reset": True, "on": True}
    if a.lag is not None: p["lag"] = a.lag
    if a.models is not None: p["models"] = a.models
    print(guest.mod.call("fpv.predict", p), flush=True)
    kx, ky = ("lx", "ly") if a.stick == "l" else ("rx", "ry")

    btn = "88" if a.aim else "8"

    def hold(x, y, frames, label):   # frames + 20: the next hold replaces it before it ends (no gap that lets R1 go)
        guest.re.call("pad.raw", {"buttons": btn, kx: x, ky: y, "frames": frames + 20, "wait": False})
        time.sleep(frames / 60.0 + 0.05)
        s = guest.mod.call("fpv.predict")
        print(f"  {label:12s} n {s.get('n')} err {s.get('errDeg', 0):.2f} deg, without {s.get('err0Deg', 0):.2f} deg, max {s.get('errMaxDeg', 0):.1f}, fpTicks {s.get('fpTicks')}, turned {s.get('turned')}", flush=True)

    hold(128, 128, 60, "enter fp")
    for rep in range(2):
        hold(255, 128, 45, "right")
        hold(128, 128, 20, "still")
        hold(0, 128, 45, "left")
        hold(128, 128, 20, "still")
        hold(128, 40, 30, "up")
        hold(128, 128, 20, "still")
        hold(128, 215, 30, "down")
        hold(128, 128, 20, "still")
        if a.shots and rep == 0:
            for on, mods in ((True, True), (True, False), (False, True)):
                guest.mod.call("fpv.predict", {"on": on, "models": mods})
                guest.re.call("pad.raw", {"buttons": btn, kx: 255, ky: 128, "frames": 80, "wait": False})
                time.sleep(0.4)
                bmp = os.path.join(bot.SHOTS, f"fpvpredict_turn_{('on' if mods else 'onnohands') if on else 'off'}{'_aim' if a.aim else ''}.bmp")
                guest.re.call("game.screenshot", {"path": bot.winpath(bmp)})
                bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.5); os.remove(bmp)
                print("shot", bmp[:-4] + ".png", flush=True)
                hold(128, 128, 30, "still")
            guest.mod.call("fpv.predict", {"on": True, "models": a.models if a.models is not None else True})
    for i in range(12):   # taps: short pushes, where a delay is felt most
        hold(255 if i % 2 else 0, 128, 6, "tap")
        hold(128, 128, 14, "still")
    hold(170, 150, 90, "slow diag")
    hold(128, 128, 30, "still")
    s = guest.mod.call("fpv.predict")
    guest.re.call("pad.raw", {"buttons": "8" if a.aim else "0", "frames": 10, "wait": True})   # aim: Square let go inside first person (fires)
    guest.re.call("pad.raw", {"buttons": "0", "frames": 10, "wait": True})
    for g in s.get("model", []): print("   ", g)
    print("    hands/gun turned in", s.get("modelDraws"), "draws; only one of them in", s.get("partial"), "; arm mesh:", s.get("armMesh"), flush=True)
    mm1 = host.mod.call("ls.state").get("mismatches", 0)
    e, e0 = s.get("errDeg", 99), s.get("err0Deg", 0)
    ok = s.get("n", 0) > 100 and e0 > 0 and e < 0.5 * e0 and mm1 == mm0
    print(f"RESULT {'PASS' if ok else 'FAIL'}: {s.get('n')} ticks scored, error {e:.2f} deg with prediction vs {e0:.2f} deg without (max {s.get('errMaxDeg', 0):.1f}); mismatches {mm0} -> {mm1}", flush=True)


if __name__ == "__main__":
    main()
