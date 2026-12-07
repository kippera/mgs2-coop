#!/usr/bin/env python3
"""For every source-path string in the exe (analysis/strings.tsv), find the code that loads it and
the first call after that load; tally the call targets. The most common target is the function the
engine hands its __FILE__ names to. Read-only, through mgs2coop_re.asi."""
import collections
import os
import sys

import re as _re
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "coop-anything", "tools", "bridge"))
from bridge_client import Bridge, endpoint_from_file  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EP = os.path.join(ROOT, os.environ.get("MGS2COOP_GAME", "game"), "plugins", "mgs2coop_re_endpoint.json")
STRINGS = os.path.join(ROOT, "local", "analysis", "strings.tsv")


def main():
    paths = []
    with open(STRINGS, encoding="utf-8", errors="replace") as f:
        next(f)
        for line in f:
            rva, _, s = line.rstrip("\n").split("\t", 2)
            i = s.find("D:\\Projects")
            if i >= 0 and _re.search(r"\.(c|cpp|h)$", s):
                paths.append(("%08X" % (int(rva, 16) + i), s[i:]))
    tally = collections.Counter()
    examples = collections.defaultdict(list)
    no_ref = 0
    with Bridge.connect(endpoint_from_file(EP, wait_s=30), wait_s=30, timeout_s=120) as g:
        for rva, s in paths:
            refs = g.call("re.xrefs", {"rva": rva, "kind": "mem"})
            if not refs:
                no_ref += 1
                continue
            for r in refs:
                ins = g.call("re.disasm", {"rva": r["from"], "count": 8})
                for row in ins[1:]:
                    if row["text"].startswith("call") and "target" in row:
                        tally[row["target"]] += 1
                        if len(examples[row["target"]]) < 3:
                            examples[row["target"]].append(s.split("\\source\\")[-1])
                        break
    print(f"path strings: {len(paths)}, without code refs: {no_ref}")
    for tgt, n in tally.most_common(12):
        print(f"{tgt}  {n:4d}  e.g. {', '.join(examples[tgt])}")


if __name__ == "__main__":
    main()
