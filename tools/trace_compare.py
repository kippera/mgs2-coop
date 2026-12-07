#!/usr/bin/env python3
"""Compare two mgs2coop_trace.txt files (one per copy) for an area: line them up by the game's frame
counter (state block +0x138) or, with --by n, by frames since the area appeared; report the first
frame where the actor lists differ and which actors differ.
Usage: python3 -I trace_compare.py A.txt B.txt [--area w12a] [--by fc|n] [--show 12]"""
import argparse


def load(path, area):
    frames, cur = {}, None
    for line in open(path):
        if line.startswith("# area"):
            cur = line.split()[2]
            continue
        if cur != area:
            continue
        parts = line.split()
        n, fc = int(parts[0]), int(parts[1])
        actors = [tuple(x.split(":")) for x in parts[2:] if not x.startswith("f")]
        frames[(n, fc)] = actors
    return frames


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a"); ap.add_argument("b")
    ap.add_argument("--area", default="w12a"); ap.add_argument("--by", default="fc"); ap.add_argument("--show", type=int, default=12)
    a = ap.parse_args()
    fa, fb = load(a.a, a.area), load(a.b, a.area)
    key = (lambda k: k[1]) if a.by == "fc" else (lambda k: k[0])
    ia = {key(k): v for k, v in fa.items()}
    ib = {key(k): v for k, v in fb.items()}
    common = sorted(set(ia) & set(ib))
    print(f"A: {len(fa)} frames, B: {len(fb)} frames, aligned by {a.by}: {len(common)} common frames "
          f"({common[0] if common else '-'}..{common[-1] if common else '-'})")
    same_set = 0
    for f in common:
        A, B = ia[f], ib[f]
        if A == B:
            same_set += 1
            continue
        print(f"first difference at {a.by}={f} after {same_set} identical frames: A {len(A)} actors, B {len(B)} actors")
        ka = [(l, u) for l, u, h in A]; kb = [(l, u) for l, u, h in B]
        if ka != kb:
            print("  actor lists differ (spawn/despawn or order):")
            sa, sb = set(ka), set(kb)
            print("   only in A:", sorted(sa - sb)[: a.show]); print("   only in B:", sorted(sb - sa)[: a.show])
        diff = [(i, x, y) for i, (x, y) in enumerate(zip(A, B)) if x != y]
        for i, x, y in diff[: a.show]:
            print(f"  #{i}: A {':'.join(x)}  B {':'.join(y)}")
        # how many later frames are fully equal again (convergence check)
        later = [g for g in common if g > f]
        eq_later = sum(1 for g in later if ia[g] == ib[g])
        print(f"  later frames identical again: {eq_later}/{len(later)}")
        return 1
    print(f"IDENTICAL: all {len(common)} common frames match (every live actor's fingerprint)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
