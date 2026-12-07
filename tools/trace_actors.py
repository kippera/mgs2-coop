#!/usr/bin/env python3
"""Per-actor determinism summary of two traces: align frames (by n or fc), match actors by
(level, update RVA, occurrence index), and print for each actor how many aligned frames match,
and its first mismatching frame. Usage: python3 -I trace_actors.py A B [--area w12a] [--by n] [--from N]"""
import argparse
from collections import defaultdict
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import trace_compare as tc  # noqa: E402


def keyed(actors):
    seen = defaultdict(int); out = {}
    for l, u, h in actors:
        k = (int(l), u, seen[(l, u)]); seen[(l, u)] += 1; out[k] = h
    return out


ap = argparse.ArgumentParser()
ap.add_argument("a"); ap.add_argument("b"); ap.add_argument("--area", default="w12a"); ap.add_argument("--by", default="n")
ap.add_argument("--from", dest="start", type=int, default=0)
a = ap.parse_args()
fa, fb = tc.load(a.a, a.area), tc.load(a.b, a.area)
def player_start(fr):
    return min(k[0] for k, v in fr.items() if any(l == "5" and u == "520F20" for l, u, h in v))


if a.by == "p":   # frames since the player actor first exists
    pa, pb = player_start(fa), player_start(fb)
    print(f"player appears at n={pa} in A, n={pb} in B")
    ia = {k[0] - pa: keyed(v) for k, v in fa.items()}; ib = {k[0] - pb: keyed(v) for k, v in fb.items()}
else:
    key = (lambda k: k[1]) if a.by == "fc" else (lambda k: k[0])
    ia = {key(k): keyed(v) for k, v in fa.items()}; ib = {key(k): keyed(v) for k, v in fb.items()}
common = sorted(f for f in set(ia) & set(ib) if f >= a.start)
stats = defaultdict(lambda: [0, 0, None])   # match, total, first mismatch
for f in common:
    for k in set(ia[f]) | set(ib[f]):
        s = stats[k]; s[1] += 1
        if ia[f].get(k) == ib[f].get(k): s[0] += 1
        elif s[2] is None: s[2] = f
print(f"{len(common)} aligned frames ({a.by}), {len(stats)} actors")
for k, (m, t, first) in sorted(stats.items(), key=lambda kv: (kv[1][0] / kv[1][1], kv[0])):
    print(f"  L{k[0]:<2} {k[1]:>8} #{k[2]}  {m:5}/{t:<5} match  first mismatch {first}")
