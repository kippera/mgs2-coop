// ---- the mod's name on the title screen (owner, 2026-12-29: "Synchrony", mock-up B) -----------------------------
// The title's logo is one picture (0007bc34.ctxr, 1359 x 489, BGRA). As the game registers it (0x17F90, every load of the title) it gets a
// copy with two lines set anew from the logo's own letters: TANDEM ESPIONAGE ACTION over the title, SYNCHRONY on the band in place of
// HD EDITION. No file is changed and no picture is shipped. Only this very picture (size and hash): any other is left as it is.
namespace syn {
constexpr int W = 1359, H = 489; constexpr uint32_t kSize = W * H * 4, kHead = 0x84;
struct Box { char c; short x0, x1, y0, y1; };                // a letter in the logo
constexpr Box kBig[] = {{'N', 457, 486, 311, 359}, {'S', 356, 385, 311, 359}, {'O', 405, 435, 311, 359}, {'R', 881, 912, 311, 359}, {'Y', 974, 1007, 311, 359}, {'H', 452, 473, 1, 36}};
constexpr Box kTag[] = {{'T', 76, 87, 86, 105}, {'A', 125, 138, 86, 105}, {'C', 176, 187, 86, 105}, {'I', 279, 284, 86, 105}, {'E', 526, 537, 86, 105}, {'S', 576, 587, 86, 105}, {'P', 626, 637, 86, 105},
                       {'O', 725, 738, 86, 105}, {'N', 775, 787, 86, 105}, {'G', 875, 887, 86, 105}, {'D', 508, 529, 1, 36}, {'M', 744, 772, 1, 36}};
struct Glyph { int w = 0, h = 0; std::vector<float> a; };     // its coverage, 0..1
Glyph cut(const unsigned char* px, const Box& b) {            // the box without its empty rows
    int y0 = b.y0, y1 = b.y1;
    auto row = [&](int y) { for (int x = b.x0; x < b.x1; ++x) if (px[(y * W + x) * 4 + 3] > 40) return true; return false; };
    while (y0 < y1 && !row(y0)) ++y0;
    while (y1 > y0 && !row(y1 - 1)) --y1;
    Glyph g; g.w = b.x1 - b.x0; g.h = y1 - y0; g.a.resize(static_cast<size_t>(g.w) * g.h);
    for (int y = 0; y < g.h; ++y) for (int x = 0; x < g.w; ++x) g.a[y * g.w + x] = std::min(1.0f, px[((y0 + y) * W + b.x0 + x) * 4 + 3] / 128.0f);
    return g;
}
Glyph scale(const Glyph& s, int h) {                          // to height h: 4 x 4 samples a pixel, bilinear; an enlarged edge is drawn together again
    if (h == s.h || !s.h) return s;
    const float k = static_cast<float>(s.h) / h; Glyph g; g.h = h; g.w = std::max(1, static_cast<int>(s.w / k + 0.5f)); g.a.resize(static_cast<size_t>(g.w) * h);
    const float kx = static_cast<float>(s.w) / g.w, sharp = k < 1 ? 1.0f / k + 0.35f : 1.0f;
    auto at = [&](int x, int y) { return x < 0 || y < 0 || x >= s.w || y >= s.h ? 0.0f : s.a[y * s.w + x]; };
    for (int y = 0; y < h; ++y) for (int x = 0; x < g.w; ++x) {
        float sum = 0;
        for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) {
            const float u = (x + (i + 0.5f) / 4) * kx - 0.5f, v = (y + (j + 0.5f) / 4) * k - 0.5f; const int a = static_cast<int>(std::floor(u)), b = static_cast<int>(std::floor(v)); const float p = u - a, q = v - b;
            sum += (at(a, b) * (1 - p) + at(a + 1, b) * p) * (1 - q) + (at(a, b + 1) * (1 - p) + at(a + 1, b + 1) * p) * q;
        }
        g.a[y * g.w + x] = std::clamp((sum / 16 - 0.5f) * sharp + 0.5f, 0.0f, 1.0f);
    }
    return g;
}
void put(unsigned char* px, const Glyph& g, int x0, int y0) {   // white, over what is there
    for (int y = 0; y < g.h; ++y) for (int x = 0; x < g.w; ++x) {
        const int X = x0 + x, Y = y0 + y; const float m = g.a[y * g.w + x];
        if (m <= 0 || X < 0 || Y < 0 || X >= W || Y >= H) continue;
        unsigned char* p = px + (Y * W + X) * 4;
        const float own = p[3] / 128.0f * (1 - m), out = own + m;   // (the picture's full alpha is 128)
        for (int c = 0; c < 3; ++c) p[c] = static_cast<unsigned char>(std::min(255.0f, (p[c] * own + 255 * m) / out + 0.5f));
        p[3] = static_cast<unsigned char>(std::min(255.0f, out * 128 + 0.5f));
    }
}
template <int N> void line(unsigned char* px, const unsigned char* src, const Box (&set)[N], const char* text, int h, int base, int left, int right, float space) {   // spread from left to right; space: a word gap in letter gaps
    std::vector<Glyph> gl; float gaps = 0; int sum = 0;
    for (const char* t = text; *t; ++t) {
        Glyph g;
        if (*t != ' ') {
            const char want = *t == 'C' && &set[0] == &kBig[0] ? 'O' : *t;
            for (auto& b : set) if (b.c == want) g = cut(src, b);
            if (want != *t) for (int y = g.h * 385 / 1000; y < g.h * 62 / 100; ++y) for (int x = g.w * 55 / 100; x < g.w; ++x) g.a[y * g.w + x] = 0;   // C: the O with its right side open, level cuts as in this face
            const int full = cut(src, set[0]).h;   // N / T: flat letters, the line's height
            g = scale(g, std::max(1, static_cast<int>(static_cast<float>(h) * (g.h > full + 6 || g.h < full - 6 ? 1.0f : static_cast<float>(g.h) / full) + 0.5f)));   // (round letters stand a little over the line)
            sum += g.w;
        }
        gl.push_back(g);
    }
    for (size_t i = 0; i + 1 < gl.size(); ++i) gaps += gl[i].w == 0 ? 0.0f : gl[i + 1].w == 0 ? space : 1.0f;
    const float gap = (right - left - sum) / gaps; float x = static_cast<float>(left);
    for (size_t i = 0; i < gl.size(); ++i) {
        if (!gl[i].w) continue;
        put(px, gl[i], static_cast<int>(x + 0.5f), base - (gl[i].h + h) / 2);
        x += gl[i].w + (i + 1 < gl.size() && !gl[i + 1].w ? gap * space : gap);
    }
}
void draw(unsigned char* px) {   // the picture's pixels
    const std::vector<unsigned char> src(px, px + kSize);
    for (int y = 82; y < 110; ++y) std::memset(px + y * W * 4, 0, W * 4);   // the line over the title
    line(px, src.data(), kTag, "TANDEM ESPIONAGE ACTION", 18, 105, 76, 1287, 2.0f);
    for (int y = 390; y < 480; ++y) for (int x = 466; x < 900; ++x) {   // the band without HD EDITION: mirrored from beside it, its two halves run into each other over the middle
        const unsigned char *l = src.data() + (y * W + (x < 683 ? 931 - x : x - 435)) * 4, *r = src.data() + (y * W + (x < 683 ? 433 + x : 1799 - x)) * 4;
        const float t = std::clamp((x - 583) / 200.0f, 0.0f, 1.0f), k = t * t * (3 - 2 * t);
        for (int c = 0; c < 4; ++c) px[(y * W + x) * 4 + c] = static_cast<unsigned char>(l[c] * (1 - k) + r[c] * k + 0.5f);
    }
    line(px, src.data(), kBig, "SYNCHRONY", 54, 461, 375, 988, 1.0f);
}
}
#ifndef SYN_TEST
safetyhook::InlineHook g_hdreg_hook;
void* hooked_hdreg(intptr_t a, const char* name, const char* path, unsigned char* data, int size) {   // 0x17F90: the game frees the file's bytes after it, so the picture is redrawn in place
    static const char kName[] = "/0007bc34.ctxr"; constexpr size_t kN = sizeof kName - 1;
    if (size >= static_cast<int>(syn::kHead + syn::kSize) && name && data) {
        const size_t n = std::strlen(name);
        if (n > kN && !std::memcmp(name + n - kN, kName, kN) && !std::memcmp(data, "TXTR", 4)) {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = syn::kHead; i < syn::kHead + syn::kSize; ++i) { h ^= data[i]; h *= 1099511628211ull; }
            const bool own = h == 0x7e8b0ea971b41b47ull && data[8] == 0x05 && data[9] == 0x4f && data[10] == 0x01 && data[11] == 0xe9;
            const uint64_t t0 = GetTickCount64();
            if (own) syn::draw(data + syn::kHead);
            logf("title: logo %s (%llu ms)", own ? "drawn with the mod's name" : "is not the game's own picture, left as it is", static_cast<unsigned long long>(GetTickCount64() - t0));
        }
    }
    return g_hdreg_hook.call<void*>(a, name, path, data, size);
}
#endif
