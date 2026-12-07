#!/usr/bin/env python3
"""Find the chara tables in the exe's unencrypted .data: runs of 16-byte records
{uint32 24-bit name hash, uint32 0, uint64 constructor address in .text}, sorted by hash and
ended by {0xFFFFFFFF, 0, NULL}.
Usage: python3 -I chara_tables.py <exe> [out.tsv]"""
import struct
import sys

BASE = 0x140000000


def sections(b):
    e = struct.unpack_from("<I", b, 0x3C)[0]
    n = struct.unpack_from("<H", b, e + 6)[0]
    osz = struct.unpack_from("<H", b, e + 20)[0]
    out = {}
    for i in range(n):
        name, vs, va, rs, rp = struct.unpack_from("<8sIIII", b, e + 24 + osz + 40 * i)
        out[name.rstrip(b"\0").decode()] = (va, vs, rp, rs)
    return out


def main(exe, out=None):
    b = open(exe, "rb").read()
    s = sections(b)
    tva, tvs, _, _ = s[".text"]
    dva, dvs, drp, drs = s[".data"]
    data = b[drp:drp + drs]

    def rec(off):
        h, z, fn = struct.unpack_from("<IIQ", data, off)
        ok = tva <= fn - BASE < tva + tvs and 0 < h < 0x1000000 and z == 0
        return (fn - BASE, h) if ok else None

    tables = []
    off = 0
    while off + 16 <= len(data):
        r = rec(off)
        if not r:
            off += 8
            continue
        start, recs = off, []
        while off + 16 <= len(data) and (r := rec(off)) and (not recs or r[1] > recs[-1][1]):
            recs.append(r)
            off += 16
        if len(recs) >= 3:
            tables.append((dva + start, recs))
        if not recs:
            off += 8
    print(f"tables: {len(tables)}, entries: {sum(len(t[1]) for t in tables)}")
    hashes = {}
    for _, recs in tables:
        for fn, h in recs:
            hashes.setdefault(h, set()).add(fn)
    print(f"distinct hashes: {len(hashes)}; hashes with more than one constructor: "
          f"{sum(1 for v in hashes.values() if len(v) > 1)}")
    if out:
        with open(out, "w") as f:
            f.write("table_rva\tindex\thash\tctor_rva\n")
            for t, recs in tables:
                for i, (fn, h) in enumerate(recs):
                    f.write(f"{t:08X}\t{i}\t{h:06X}\t{fn:08X}\n")


if __name__ == "__main__":
    main(*sys.argv[1:])
