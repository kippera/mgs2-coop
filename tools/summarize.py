#!/usr/bin/env python3
"""One line per function: size, calls, the .data globals it reads/writes, notable constants.
Usage: python3 -I summarize.py RVA [RVA ...]   (needs the running game with mgs2coop_re.asi)"""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, RpcError, endpoint_from_file  # noqa: E402

IMPORTS = {}
with open(os.path.join(ROOT, "local", "analysis", "imports.tsv")) as f:
    next(f)
    for line in f:
        r, d, n = line.rstrip("\n").split("\t")
        IMPORTS[r] = f"{d.split('.')[0]}!{n}"


def summarize(g, rva):
    try:
        ins = g.call("re.disasm", {"rva": rva, "func": True})
    except RpcError:
        ins = g.call("re.disasm", {"rva": rva, "count": 60})
        cut = next((i for i, r in enumerate(ins) if r["text"].startswith("ret")), len(ins) - 1)
        ins = ins[:cut + 1]
    calls, globs, imps = [], set(), set()
    for r in ins:
        t = r.get("target")
        if not t:
            continue
        if t in IMPORTS:
            imps.add(IMPORTS[t])
        elif r["text"].startswith("call"):
            calls.append(t)
        elif int(t, 16) >= 0x7CD000:
            globs.add(t)
    consts = sorted(set(re.findall(r"0x[0-9A-F]{3,6}\b", " ".join(r["text"] for r in ins if "target" not in r))))[:8]
    return f"{rva}: {len(ins)} insns, {len(calls)} calls, globals {' '.join(sorted(globs))[:200]}" + \
        (f"\n    imports {' '.join(sorted(imps))}" if imps else "") + (f"\n    consts {' '.join(consts)}" if consts else "")


def main():
    with Bridge.connect(endpoint_from_file(os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")), timeout_s=60) as g:
        for rva in sys.argv[1:]:
            print(summarize(g, rva.upper()))


if __name__ == "__main__":
    main()
