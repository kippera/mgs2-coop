#!/usr/bin/env python3
"""Command-line client for mgs2coop_re.asi (read-only RE bridge).

  mgsre.py info
  mgsre.py dis RVA [-n COUNT] [--func]
  mgsre.py xrefs RVA [--kind call|jmp|mem|any]
  mgsre.py str SUBSTRING [--max N]          strings (from analysis/strings.tsv) and the code that uses them
  mgsre.py read RVA [-n SIZE]
  mgsre.py readabs ADDR [-n SIZE]
  mgsre.py find "48 8B ?? 05" [--section .text]
  mgsre.py func RVA
Run with: python3 -I mgsre.py ...
"""
import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

ENDPOINT_FILE = os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")
STRINGS = os.path.join(ROOT, "local", "analysis", "strings.tsv")


def connect():
    return Bridge.connect(endpoint_from_file(ENDPOINT_FILE, wait_s=60), wait_s=30, timeout_s=120)


def strings_matching(sub, limit):
    out = []
    with open(STRINGS, encoding="utf-8", errors="replace") as f:
        next(f)
        for line in f:
            rva, sec, s = line.rstrip("\n").split("\t", 2)
            if sub.lower() in s.lower():
                out.append((rva, s))
                if len(out) >= limit:
                    break
    return out


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("info")
    p = sp.add_parser("dis"); p.add_argument("rva"); p.add_argument("-n", type=int, default=32); p.add_argument("--func", action="store_true")
    p = sp.add_parser("xrefs"); p.add_argument("rva"); p.add_argument("--kind", default="any")
    p = sp.add_parser("str"); p.add_argument("sub"); p.add_argument("--max", type=int, default=20)
    p = sp.add_parser("read"); p.add_argument("rva"); p.add_argument("-n", type=int, default=64)
    p = sp.add_parser("readabs"); p.add_argument("addr"); p.add_argument("-n", type=int, default=64)
    p = sp.add_parser("find"); p.add_argument("pattern"); p.add_argument("--section", default=".text")
    p = sp.add_parser("func"); p.add_argument("rva")
    a = ap.parse_args()

    with connect() as g:
        if a.cmd == "info":
            print(json.dumps(g.call("re.info"), indent=1))
        elif a.cmd == "dis":
            for r in g.call("re.disasm", {"rva": a.rva, "count": a.n, "func": a.func}):
                t = f"   -> {r['target']}" if "target" in r else ""
                print(f"{r['rva']}  {r['bytes']:<36} {r['text']}{t}")
        elif a.cmd == "xrefs":
            for r in g.call("re.xrefs", {"rva": a.rva, "kind": a.kind}):
                print(f"{r['from']}  {r['kind']:<4}  in func {r.get('func', '?')}")
        elif a.cmd == "str":
            for rva, s in strings_matching(a.sub, a.max):
                refs = g.call("re.xrefs", {"rva": rva})
                funcs = sorted({r.get("func", "?") for r in refs})
                print(f"{rva}  {s[:90]}\n          {len(refs)} refs, funcs: {' '.join(funcs[:12])}")
        elif a.cmd == "read":
            print(g.call("re.read", {"rva": a.rva, "size": a.n})["hex"])
        elif a.cmd == "readabs":
            print(g.call("re.readabs", {"addr": a.addr, "size": a.n})["hex"])
        elif a.cmd == "find":
            print(" ".join(g.call("re.find", {"pattern": a.pattern, "section": a.section})))
        elif a.cmd == "func":
            print(g.call("re.func", {"rva": a.rva}))


if __name__ == "__main__":
    main()
