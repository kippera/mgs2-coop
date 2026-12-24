#!/usr/bin/env python3
"""Sampling profile of one copy's game thread (mgs2coop_re.asi prof.run) and its report.
  prof.py record --copy game --seconds 30 [--hz 500] --out FILE    samples the busiest thread (the game's)
  prof.py report FILE --asi mod/build/mgs2coop.asi [--top 40]      where the time goes
  prof.py tree FILE --asi ... --root FUNC [--depth 5] [--min 0.05]  the call tree below one function
The .asi given to the report must be the very build that ran (function names come from its symbols).
Samples are wall clock: a wait counts as time. ms/frame assumes 60 frames a second.
"self" = the function itself runs; "own" = the function or anything it calls that is not game or mod code
(the C runtime, ntdll, Wine), i.e. the mod's own cost; "incl" = it is anywhere on the stack (a hook that
calls the game's original function has the game's time in it)."""
import argparse
import bisect
import collections
import os
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def record(a):
    import bot
    from lobby_test import Copy
    c = Copy(a.copy)
    t0 = {int(t["tid"]): t.get("userMs", 0) + t.get("kernelMs", 0) for t in c.re.call("prof.threads", {})}
    time.sleep(2.0)
    t1 = {int(t["tid"]): t.get("userMs", 0) + t.get("kernelMs", 0) for t in c.re.call("prof.threads", {})}
    use = sorted(((t1[t] - t0.get(t, 0)) / 20.0, t) for t in t1)[::-1]
    print(f"{a.copy}: threads by CPU over 2 s: " + ", ".join(f"{t}: {p:.0f}%" for p, t in use[:8] if p > 0), flush=True)
    tid = a.tid or int(c.mod.call("ls.state").get("gameTid", 0)) or use[0][1]
    c.re.call("prof.run", {"tid": tid, "seconds": a.seconds, "hz": a.hz, "path": bot.winpath(os.path.abspath(a.out))})
    time.sleep(a.seconds + 0.5)
    for _ in range(40):
        s = c.re.call("prof.status", {})
        if not s["running"]:
            break
        time.sleep(0.25)
    print(f"{a.copy}: thread {tid}: {s}", flush=True)
    return 0


def load(path):
    d = open(path, "rb").read()
    assert d[:8] == b"MGSPROF2", "not a profile"
    nm = struct.unpack_from("<I", d, 8)[0]
    o, mods = 12, []
    for _ in range(nm):
        b, s, n = struct.unpack_from("<QI52s", d, o)
        mods.append((b, s, n.split(b"\0")[0].decode(errors="replace")))
        o += 64
    out = []
    while o + 8 <= len(d):
        us, n = struct.unpack_from("<II", d, o)
        o += 8
        if o + n * 8 > len(d):
            break
        out.append((us, struct.unpack_from(f"<{n}Q", d, o)))
        o += n * 8
    return mods, out


class Syms:
    def __init__(self, asi):
        txt = subprocess.run(["x86_64-w64-mingw32-objdump", "-h", asi], capture_output=True, text=True).stdout
        img = None
        for ln in subprocess.run(["x86_64-w64-mingw32-objdump", "-p", asi], capture_output=True, text=True).stdout.splitlines():
            if ln.startswith("ImageBase"):
                img = int(ln.split()[1], 16)
        self.base = img
        self.secs = []
        data = open(asi, "rb").read()
        for ln in txt.splitlines():
            p = ln.split()
            if len(p) >= 7 and p[0].isdigit():
                size, vma, off = int(p[2], 16), int(p[3], 16), int(p[5], 16)
                self.secs.append((p[1], vma - img, size, data[off:off + size]))
        self.a, self.n = [], []
        for ln in subprocess.run(["x86_64-w64-mingw32-nm", "-nC", asi], capture_output=True, text=True).stdout.splitlines():
            p = ln.split(" ", 2)
            if len(p) == 3 and p[0] and p[1] in "tTwW":
                self.a.append(int(p[0], 16) - img)
                self.n.append(p[2].replace("(anonymous namespace)::", "").split("(")[0].split("[abi")[0])

    def name(self, rva):
        i = bisect.bisect_right(self.a, rva) - 1
        return self.n[i] if i >= 0 else f"+{rva:X}"


class Prof:
    """Samples as frames (kind, name): kind g game, m mod, x another image, t outside every image."""

    def __init__(self, file, asi, drop=""):
        self.mods, raw = load(file)
        self.sy = Syms(asi)
        funcs = []
        for ln in open(os.path.join(ROOT, "local", "analysis", "functions.tsv")):
            try:
                funcs.append(int(ln.split()[0], 16))
            except (ValueError, IndexError):
                pass
        self.funcs = sorted(funcs)
        order = sorted(range(len(self.mods)), key=lambda i: self.mods[i][0])
        self.order, self.bases = order, [self.mods[i][0] for i in order]
        self.memo = {}
        self.s = [[self.frame(x, i) for i, x in enumerate(fr)] for us, fr in raw]
        sec = [us // 1000000 for us, fr in raw]
        for f in filter(None, drop.split(",")):   # leave out the seconds in which f takes over 10 % (a stall)
            tot, hit = collections.Counter(sec), collections.Counter(q for q, st in zip(sec, self.s) if any(nm == f for k, nm in st))
            bad = {q for q in tot if hit[q] > 0.1 * tot[q]}
            keep = [i for i, q in enumerate(sec) if q not in bad]
            self.s, sec = [self.s[i] for i in keep], [sec[i] for i in keep]
        self.n = len(self.s)
        self.dur = len(set(sec))

    def frame(self, x, i):
        key = (x, i > 0)
        if key in self.memo:
            return self.memo[key]
        y = x - 1 if i else x   # a return address belongs to the call before it
        k = bisect.bisect_right(self.bases, y) - 1
        m = self.order[k] if k >= 0 and y - self.bases[k] < self.mods[self.order[k]][1] else -1
        if m < 0:
            r = ("t", "(outside images)")
        else:
            b, sz, nm = self.mods[m]
            rva = y - b
            if nm.lower().startswith("metal gear"):
                j = bisect.bisect_right(self.funcs, rva) - 1
                r = ("g", f"game:{self.funcs[j]:06X}" if j >= 0 else f"game:{rva:06X}")
            elif nm.lower() == "mgs2coop.asi":
                r = ("m", self.sy.name(rva))
            else:
                r = ("x", nm)
        self.memo[key] = r
        return r


RT = ("__", "_", "std::", "operator ", "malloc", "free", "memcpy", "memmove", "memset", "memcmp", "strlen", "vsn", "snprintf", "void std", "pthread", "qpc_")


def owner(st):
    """The first mod function that is not runtime / library code, if no game frame comes before it."""
    for k, nm in st:
        if k == "g":
            return None
        if k == "m" and not nm.startswith(RT) and "safetyhook" not in nm:
            return nm
    return None


def report(a):
    p = Prof(a.file, a.asi, a.drop)
    n = p.n
    ms = lambda c: 1000 / 60 * c / n
    img, self_, own, incl, gown, gin, calls = (collections.Counter() for _ in range(7))
    for st in p.s:
        k, nm = st[0]
        img[{"g": "METAL GEAR SOLID2.exe", "m": "mgs2coop.asi", "t": nm}.get(k, nm)] += 1
        o = owner(st)
        if o:
            own[o] += 1
            if k != "m" or nm != o:
                calls[o, nm] += 1
            else:
                self_[o] += 1
        else:
            for kk, g in st:
                if kk == "g":
                    gown[g, nm if k != "g" else "self"] += 1
                    break
            else:
                gown["(no game frame)", nm] += 1
        for f in {x for x in st if x[0] in "gm"}:
            (incl if f[0] == "m" else gin)[f[1]] += 1
    print(f"{a.file}: {n} samples over {p.dur:.1f} s")
    print("\nimage of the running code:")
    for m, c in img.most_common(12):
        print(f"  {100 * c / n:6.2f} %  {ms(c):6.3f} ms  {m}")
    print(f"\nmod: own cost {100 * sum(own.values()) / n:.2f} % = {ms(sum(own.values())):.3f} ms a frame")
    print("  own ms   self ms  incl ms   function   [what it calls outside game / mod]")
    for f, c in own.most_common(a.top):
        v = ", ".join(f"{m} {ms(x):.3f}" for (g, m), x in calls.most_common() if g == f)[:120]
        print(f"  {ms(c):6.3f}   {ms(self_[f]):6.3f}  {ms(incl[f]):6.3f}   {f[:60]}   [{v}]")
    print("\ngame code by its own cost (nearest game function, with what runs below it outside the game):")
    for (f, m), c in gown.most_common(a.top):
        print(f"  {ms(c):6.3f} ms  {f}  [{m}]")
    print("\nmod functions by inclusive time:")
    for f, c in incl.most_common(a.top):
        print(f"  {ms(c):6.3f} ms  {f[:80]}")
    print("\ngame functions by inclusive time:")
    for f, c in gin.most_common(a.top):
        print(f"  {ms(c):6.3f} ms  {f}")
    return 0


def tree(a):
    p = Prof(a.file, a.asi, a.drop)
    root = {}
    cnt = 0
    for st in p.s:
        i = next((i for i in range(len(st) - 1, -1, -1) if st[i][1] == a.root), None)
        if i is None:
            continue
        cnt += 1
        node = root
        for k, nm in reversed(st[max(0, i - a.depth):i]):
            node = node.setdefault(nm, {"#": 0, "sub": {}})
            node["#"] += 1
            node = node["sub"]
    ms = lambda c: 1000 / 60 * c / p.n
    print(f"{a.root}: {ms(cnt):.3f} ms a frame inclusive")

    def show(d, ind):
        for nm, v in sorted(d.items(), key=lambda x: -x[1]["#"]):
            if ms(v["#"]) >= a.min:
                print(f"{'  ' * ind}{ms(v['#']):7.3f}  {nm[:90]}")
                show(v["sub"], ind + 1)
    show(root, 1)
    return 0


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("--copy", default="game")
    r.add_argument("--seconds", type=float, default=30)
    r.add_argument("--hz", type=float, default=500)
    r.add_argument("--tid", type=int, default=0)
    r.add_argument("--out", required=True)
    p = sub.add_parser("report")
    p.add_argument("file")
    p.add_argument("--asi", default=os.path.join(ROOT, "mod", "build", "mgs2coop.asi"))
    p.add_argument("--top", type=int, default=40)
    q = sub.add_parser("tree")
    q.add_argument("file")
    q.add_argument("--asi", default=os.path.join(ROOT, "mod", "build", "mgs2coop.asi"))
    q.add_argument("--root", required=True)
    q.add_argument("--depth", type=int, default=5)
    q.add_argument("--min", type=float, default=0.03)
    for x in (p, q):
        x.add_argument("--drop", default="hooked_vpos", help="leave out the seconds in which these functions take over 10 %% (default: the copies' voice stalls)")
    a = ap.parse_args()
    return {"record": record, "report": report, "tree": tree}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
