#!/usr/bin/env python3
"""soldiag compare (coop.cpp "soldiag", Solidus' Boss Survival desync diagnostics).

Usage: python3 -I sol_cmp.py HOST.log GUEST.log [epoch] [--all]

Finds the first lockstep tick whose per-tick "soldiag: eE tT who ..." line differs between the two copies
and names the differing fields, prints the first tick each field differs on, then both copies' event lines
for the ticks just before the split and the first event line only one copy has.

e1 (the camera director's slot-1 eye at P2's update) already differs between the copies (run6 f7
camdiag), so it is left out of the split unless --all is given; its first differing tick is still listed."""
import re
import sys

TICK = re.compile(r'soldiag: e(\d+) t(\d+) who (.*)$')
EVT = re.compile(r'soldiag: e(\d+) t(\d+) event: (.*)$')
DUMP = re.compile(r'soldiag:   tick (\d+): (.*)$')
PER_COPY = {'e1'}   # differs between the copies by design: not a split by itself


def load(path, ep):
    ticks, events, dump = {}, [], []
    with open(path, errors='replace') as f:
        for line in f:
            m = TICK.search(line)
            if m and (ep is None or int(m.group(1)) == ep):
                ticks[(int(m.group(1)), int(m.group(2)))] = 'who ' + m.group(3).strip()
                continue
            m = EVT.search(line)
            if m and (ep is None or int(m.group(1)) == ep):
                events.append((int(m.group(1)), int(m.group(2)), m.group(3).strip()))
                continue
            m = DUMP.search(line)
            if m:
                dump.append((int(m.group(1)), m.group(2).strip()))
    return ticks, events, dump


def fields(s):
    # "who 2 n 1 st A>B>C req ... h PRE POST END v .. | p1 X p2 Y | p2u y e0 .. | arm wN sN mN/N" -> {name: value}
    arity = {'h': 3, 'arm': 3}
    toks = s.replace('|', ' ').split()
    out, i = {}, 0
    while i + 1 < len(toks):
        n = arity.get(toks[i], 1)
        out[toks[i]] = ' '.join(toks[i + 1:i + 1 + n])
        i += 1 + n
    # his words at entry / after his update / end of tick as separate fields (h.post vs h.end names the place)
    for k in ('st', 'req', 'h'):
        if k in out:
            parts = out.pop(k).replace('>', ' ').split()
            for nm, v in zip(('pre', 'post', 'end'), parts):
                out[f'{k}.{nm}'] = v
    return out


def main():
    args = [x for x in sys.argv[1:] if x != '--all']
    skip = set() if '--all' in sys.argv[1:] else PER_COPY
    if len(args) < 2:
        print(__doc__)
        return 2
    ep = int(args[2]) if len(args) > 2 else None
    h, he, hd = load(args[0], ep)
    g, ge, gd = load(args[1], ep)
    common = sorted(set(h) & set(g))
    print(f'per-tick lines: host {len(h)}, guest {len(g)}, common {len(common)}')
    firsts = {}   # field -> first (epoch, tick) it differs on
    first = None
    for k in common:
        fh, fg = fields(h[k]), fields(g[k])
        diff = [n for n in dict.fromkeys(list(fh) + list(fg)) if fh.get(n) != fg.get(n)]
        for n in diff:
            firsts.setdefault(n, k)
        if first is None and any(n not in skip for n in diff):
            first = k
    if firsts:
        print('first differing tick per field: ' + ', '.join(f'{n} t{k[1]}' + (' (per copy, skipped)' if n in skip else '')
                                                           for n, k in sorted(firsts.items(), key=lambda x: x[1])))
    if first is None:
        print('no common per-tick line differs' + (f' (apart from {", ".join(sorted(skip))})' if skip else ''))
        return 0
    e, t = first
    fh, fg = fields(h[first]), fields(g[first])
    diff = [n for n in dict.fromkeys(list(fh) + list(fg)) if fh.get(n) != fg.get(n) and n not in skip]
    print(f'first differing per-tick line: epoch {e} tick {t}; fields: {", ".join(diff)}')
    print('  host :', h[first])
    print('  guest:', g[first])
    prev = [k for k in common if k < first]
    if prev:
        print(f'  last equal common tick: {prev[-1][1]}')
    lo = prev[-1][1] if prev else t - 8
    for name, ev in (('host', he), ('guest', ge)):
        print(f'{name} events, ticks {lo}..{t}:')
        for (ee, tt, s) in ev:
            if ee == e and lo <= tt <= t:
                print(f'  t{tt} {s}')
    # the first event line that one copy has and the other not (same tick, same text)
    hs = {(a, b, c) for (a, b, c) in he if a == e}
    gs = {(a, b, c) for (a, b, c) in ge if a == e}
    only = sorted(hs ^ gs, key=lambda x: x[1])
    if only:
        a, b, c = only[0]
        print(f'first event on one copy only: t{b} ({"host" if (a, b, c) in hs else "guest"}): {c}')
    if hd or gd:
        print('DESYNC dump lines (raw words): diff <(grep "soldiag:   tick" HOST | cut -d" " -f2-) <(grep "soldiag:   tick" GUEST | cut -d" " -f2-)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
