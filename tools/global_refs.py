#!/usr/bin/env python3
"""List the .data globals a function and its callees read and write (static, from the live
image through mgs2coop_re.asi). Writes are instructions whose first operand is the global.
Usage: python3 -I global_refs.py RVA [--depth 2] [--max-funcs 300]"""
import argparse
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

DATA_LO, DATA_HI = 0x7CD000, 0x017E0000
TEXT_LO, TEXT_HI = 0x1000, 0x722000
WRITE_OPS = ("mov", "movss", "movsd", "movaps", "movups", "movdqa", "movdqu", "movq", "movd", "inc", "dec",
             "add", "sub", "or", "and", "xor", "bts", "btr", "btc", "xchg", "lock", "cmpxchg", "shl", "shr", "neg", "not", "setz", "setnz")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rva")
    ap.add_argument("--depth", type=int, default=2)
    ap.add_argument("--max-funcs", type=int, default=300)
    a = ap.parse_args()
    refs = {}   # global -> {"r": set(funcs), "w": set(funcs)}
    seen = set()
    todo = [(int(a.rva, 16), 0)]
    with Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")), timeout_s=60) as g:
        while todo and len(seen) < a.max_funcs:
            f, d = todo.pop(0)
            if f in seen:
                continue
            seen.add(f)
            try:
                lines = g.call("re.disasm", {"rva": f"{f:08X}", "count": 4000, "func": True})
            except Exception:  # noqa: BLE001
                continue
            for r in lines:
                if "target" not in r:
                    continue
                t = int(r["target"], 16)
                text = r["text"]
                mnem = text.split()[0]
                if mnem == "call" and TEXT_LO <= t < TEXT_HI and d < a.depth:
                    todo.append((t, d + 1))
                if DATA_LO <= t < DATA_HI and mnem != "lea":
                    ops = text[len(mnem):].strip()
                    first = ops.split(",")[0]
                    kind = "w" if ("[" in first and (mnem in WRITE_OPS or mnem.startswith("set"))) else "r"
                    if mnem in ("cmp", "test", "bt"):
                        kind = "r"
                    refs.setdefault(t, {"r": set(), "w": set()})[kind].add(f)
    print(f"{len(seen)} functions scanned (depth {a.depth})")
    for t in sorted(refs):
        w = sorted(refs[t]["w"]); r = sorted(refs[t]["r"])
        mark = "W" if w else " "
        print(f"{mark} {t:08X}  writes in {' '.join(f'{x:X}' for x in w[:6])}  reads in {' '.join(f'{x:X}' for x in r[:6])}")


if __name__ == "__main__":
    main()
