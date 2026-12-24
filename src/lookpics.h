// Pictures of the look list: the pack (tools/lookpak.py), its reader. No Windows in here, so it can be tested on Linux.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
namespace lookpics {
struct Pic { const unsigned char* data = nullptr; uint32_t size = 0, sum = 0; int w = 0, h = 0, ax = 0, ay = 0; };
template <class T> T rd(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
// The entry of a look (its label, at most 4 letters); false: no such picture, or a pack that is not in order.
inline bool find(const unsigned char* pak, size_t len, const char* label, Pic& o) {
    if (!pak || len < 8 || std::memcmp(pak, "MLP1", 4) != 0) return false;
    const uint32_t n = rd<uint32_t>(pak + 4);
    if (n > 4096 || len < 8 + size_t{24} * n) return false;
    char key[4] = {}; for (int i = 0; i < 4 && label[i]; ++i) key[i] = label[i];
    for (uint32_t i = 0; i < n; ++i) {
        const unsigned char* e = pak + 8 + size_t{24} * i;
        if (std::memcmp(e, key, 4) != 0) continue;
        const uint32_t off = rd<uint32_t>(e + 4), size = rd<uint32_t>(e + 8);
        if (off > len || size > len - off) return false;
        o = {pak + off, size, rd<uint32_t>(e + 12), rd<uint16_t>(e + 16), rd<uint16_t>(e + 18), rd<int16_t>(e + 20), rd<int16_t>(e + 22)};
        return o.w > 0 && o.h > 0 && o.w <= 1024 && o.h <= 1024 && !(o.w & 3) && !(o.h & 3);
    }
    return false;
}
// BC3 blocks (w / 4 * 16 bytes a row of blocks); false: the data does not add up (nothing outside data .. data + size is read).
inline bool decode(const Pic& p, std::vector<unsigned char>& out) {
    if (!p.data || p.w <= 0 || p.h <= 0 || p.w > 1024 || p.h > 1024 || (p.w & 3) || (p.h & 3)) return false;
    const size_t n = static_cast<size_t>(p.w / 4) * static_cast<size_t>(p.h / 4), cb = (n + 3) / 4;
    if (p.size < cb) return false;
    size_t used = 0, edge = 0;
    for (size_t i = 0; i < n; ++i) { const int c = p.data[i / 4] >> (i % 4 * 2) & 3; if (c == 3) return false; used += c != 0; edge += c == 2; }
    if (p.size != cb + (used + edge) * 8) return false;   // the one check every read below rests on
    uint32_t s = 0x811C9DC5u; for (uint32_t i = 0; i < p.size; ++i) s = (s ^ p.data[i]) * 0x01000193u;
    if (s != p.sum) return false;
    out.assign(n * 16, 0);                                // an empty block: alpha 0
    const unsigned char *col = p.data + cb, *al = col + used * 8;
    for (size_t i = 0; i < n; ++i) {
        const int c = p.data[i / 4] >> (i % 4 * 2) & 3;
        if (!c) continue;
        unsigned char* d = out.data() + i * 16;
        if (c == 1) d[0] = d[1] = 0x80; else { std::memcpy(d, al, 8); al += 8; }
        std::memcpy(d + 8, col, 8); col += 8;
    }
    return true;
}
}
