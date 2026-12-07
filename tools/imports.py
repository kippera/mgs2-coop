#!/usr/bin/env python3
"""List a PE file's imports as IAT slot RVA -> DLL!name (or DLL!#ordinal). Reads the file only.
Usage: python3 -I imports.py <exe> [out.tsv]"""
import struct
import sys


def main(exe, out=None):
    b = open(exe, "rb").read()
    e = struct.unpack_from("<I", b, 0x3C)[0]
    n = struct.unpack_from("<H", b, e + 6)[0]
    osz = struct.unpack_from("<H", b, e + 20)[0]
    opt = e + 24
    secs = [struct.unpack_from("<8sIIII", b, opt + osz + 40 * i) for i in range(n)]

    def r2o(r):
        for _, vs, va, rs, rp in secs:
            if va <= r < va + max(vs, rs):
                return rp + r - va
        return None

    imp_rva = struct.unpack_from("<I", b, opt + 112 + 8)[0]
    rows = []
    o = r2o(imp_rva)
    while True:
        ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", b, o)
        if not (ilt or name_rva or iat):
            break
        no = r2o(name_rva)
        dll = b[no:b.index(b"\0", no)].decode()
        t = r2o(ilt or iat)
        i = 0
        while True:
            v = struct.unpack_from("<Q", b, t + 8 * i)[0]
            if not v:
                break
            if v & (1 << 63):
                name = f"#{v & 0xFFFF}"
            else:
                ho = r2o(v & 0x7FFFFFFF)
                name = b[ho + 2:b.index(b"\0", ho + 2)].decode()
            rows.append((iat + 8 * i, dll, name))
            i += 1
        o += 20
    print(f"{len(rows)} imports")
    if out:
        with open(out, "w") as f:
            f.write("iat_rva\tdll\tname\n")
            for r, d, nm in rows:
                f.write(f"{r:08X}\t{d}\t{nm}\n")


if __name__ == "__main__":
    main(*sys.argv[1:])
