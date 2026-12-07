#!/usr/bin/env python3
"""Print the set of live actor update callbacks whenever it changes (levels 1, 6, 10 = the
screen-specific ones seen so far), with a screenshot per change.
Usage: python3 -I actor_watch.py SECONDS [--shots PREFIX]"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import actors as A  # noqa: E402
import bot  # noqa: E402


def sig(g):
    return frozenset((lvl, upd) for lvl, p, upd, die, fl, pr in A.actors(g) if upd)


def main():
    secs = float(sys.argv[1])
    prefix = sys.argv[3] if len(sys.argv) > 3 and sys.argv[2] == "--shots" else None
    with bot.connect() as g:
        t0 = time.time(); last = None; n = 0
        while time.time() - t0 < secs:
            s = sig(g)
            if s != last:
                add = sorted(s - last) if last else sorted(s)
                rem = sorted(last - s) if last else []
                print(f"t={time.time() - t0:6.1f}  +{' '.join(f'L{l}:{u:X}' for l, u in add)}  -{' '.join(f'L{l}:{u:X}' for l, u in rem)}", flush=True)
                if prefix:
                    n += 1
                    bmp = os.path.join(bot.SHOTS, f"{prefix}{n}.bmp")
                    try:
                        g.call("game.screenshot", {"path": bot.winpath(bmp)})
                        bot.bmp_to_png(bmp, bmp[:-4] + ".png", 0.25); os.remove(bmp)
                    except Exception as e:  # noqa: BLE001
                        print("  shot failed", e)
                last = s
            time.sleep(0.25)


if __name__ == "__main__":
    main()
