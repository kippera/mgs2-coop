#!/usr/bin/env python3
"""Find .data dwords that are stable inside each screen state but differ between states.
  state_diff.py take NAME        two snapshots 0.4 s apart: NAME_a, NAME_b (kept in the plugin)
  state_diff.py cmp S1 S2 [S3..] dwords stable in every state and different between consecutive states
Run with: python3 -I state_diff.py ..."""
import os
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402


def diff(g, a, b):
    r = g.call("re.diff", {"a": a, "b": b, "max": 400000})
    return {c["rva"]: (c["a"], c["b"]) for c in r["changes"]}


def main():
    with Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")), timeout_s=60) as g:
        if sys.argv[1] == "take":
            n = sys.argv[2]
            g.call("re.snap", {"name": n + "_a"}); time.sleep(0.4); g.call("re.snap", {"name": n + "_b"})
            print("ok")
            return
        states = sys.argv[2:]
        noisy = set()
        for s in states:
            noisy |= set(diff(g, s + "_a", s + "_b"))
        cand = None
        vals = {}
        for s1, s2 in zip(states, states[1:]):
            d = diff(g, s1 + "_b", s2 + "_a")
            keys = set(d) - noisy
            cand = keys if cand is None else cand & keys
            for k in keys:
                vals.setdefault(k, {})[s1] = d[k][0]; vals[k][s2] = d[k][1]
        print(f"{len(cand)} candidates")
        for k in sorted(cand)[:80]:
            print(k, "  ".join(f"{s}={vals[k].get(s, '?')}" for s in states))


if __name__ == "__main__":
    main()
