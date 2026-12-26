// ---- THE HANDSHAKE ("handshake", co-op) ----
// Snake's and Otacon's handshake (and the hug after it) for the two players, during play. One asks with Triangle, standing with empty
// hands in front of the other, who answers with Triangle: the one who asked does Snake's part. Both hold Triangle while the hands are
// clasped: the hug too. A hit, an alert, a scene, a door or a face button ends it.
// The motion is read from this copy's own game files (the scene p070_07_p06, a thread at the start) and turned into a motion file like
// the players' own ('MARa', see st_mar) in the mod's memory. A player's motion file is a pointer in his motion object (0x57B050 sets it):
// hs_file puts ours there, 0x57B050 puts his own back before any action of the game's own runs (hs_act), as for a held player.
// The motions stand on the spot; the way across the floor is hs_move's (the step before the control update, as cqc_move), so walls and
// floors stay the game's. Everything is worked out with + - * / and roots and the game's sine table: no sin / atan2 of the C library, which
// need not round alike on the two PCs. The copies tell each other a check of what they read (6 bits, with the held motions' byte).
constexpr int kHsFrom = 5840, kHsJump = 6062, kHsCutA = 6480, kHsCutB = 6784, kHsTo = 6990;   // the scene's frames; one jump at a camera cut; the hug's long middle is left out
constexpr int kHsBlend = 16, kHsShake = 390, kHsClasp = 250, kHsHugAt = 384;                 // ticks of the motion: the handshake's end, "hold" is shown from, the hug is decided
constexpr int kHsLen = (kHsCutA - kHsFrom) + (kHsTo - kHsCutB), kHsEase = 24, kHsAsk = 300, kHsWait = 6;
constexpr float kHsApart = 150.0f;
constexpr uint32_t kHsActor[2] = {8, 12}, kHsFile = 0x5AFE4A;                                // Snake, Otacon; the file's name while it is in use
constexpr CqcRules kHsRules = {1700.0f, 600.0f, 120.0f, 0, 0, 0, 0};
int g_handshake = 1;                                 // shared setting "handshake"
std::atomic<int> g_hs_read{0};                       // 0 not yet, 1 read, -1 failed
std::vector<unsigned char> g_hs_mem; unsigned char* g_hs_blob = nullptr; uint8_t g_hs_tag = 0;
std::vector<std::array<float, 2>> g_hs_at[2];        // to the right of and along the way from the one who asked to the other, from the middle between them
struct Shake {                 // sim state, hashed as it lies: 4-byte members only
    int on = 0, h = 0, n = 0, yaw = 0, hug = 0, push = 0, cool = 0, gone = 0;   // running; who asked; ticks; the way from him to the other
    float mid[2] = {}, p0[2][2] = {}, floor = 0; int cam = 0, dist = 0; int y0[2] = {}, enter[2] = {}, seen[2] = {};
    int ask[2] = {}, pend[2] = {}; uint32_t prev[2] = {};
};
Shake g_hs;
int g_hs_out[2] = {}; unsigned char* g_hs_outw[2] = {};   // this body has our motions
uint8_t g_hs_own = 0, g_hs_peer = 0; const char *g_hs_no = "", *g_hs_end = "";
bool hs_agreed() { return g_ls_T >= 32 && g_cqc_peer_when == cdc_when() && g_hs_own && g_hs_own == g_hs_peer; }

// ---- the film's motion as a motion file ----
struct HsPose { float x, y, z; float j[21 * 8]; };   // the hips' place, the 21 joints' turns (the hips' in the world), 8 floats a joint as cs_sole reads them
void hs_mix(float* a, const float* b, float w) {     // a turn towards another
    const float s = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0 ? -w : w; float l = 0;
    for (int i = 0; i < 4; ++i) { a[i] = a[i] * (1.0f - w) + b[i] * s; l += a[i] * a[i]; }
    l = l > 1e-6f ? 1.0f / std::sqrt(l) : 1.0f; for (int i = 0; i < 4; ++i) a[i] *= l;
}
HsPose hs_mixed(HsPose a, const HsPose& b, float w) {
    a.x += (b.x - a.x) * w; a.y += (b.y - a.y) * w; a.z += (b.z - a.z) * w;
    for (int j = 0; j < 21; ++j) hs_mix(a.j + j * 8, b.j + j * 8, w);
    return a;
}
bool hs_people(std::vector<HsPose> (&P)[2]) {        // the two people's poses, kHsLen of them
    const auto S = st_open("p070_07_p06");
    if (!S || static_cast<int>(S->f.size()) <= kHsTo + 2) return false;
    for (int r = 0; r < 2; ++r) {
        const auto C = st_clip(*S, kHsActor[r], kHsFrom, kHsTo + 1);
        if (!C) return false;
        std::vector<HsPose> A;
        for (auto& f : C->f) {
            const float* o = ce_first(*C, f); int16_t turn[4]; HsPose p;
            if (!o) return false;
            std::memcpy(turn, o + 4, 8);
            if (turn[0] || turn[1] || turn[2]) return false;   // the root does not turn in this scene
            p.x = o[0] + o[12]; p.y = o[13]; p.z = o[2] + o[14];
            std::memcpy(p.j, o + 8, sizeof p.j);
            for (int j = 0; j < 21; ++j) { float l = 0; for (int i = 0; i < 4; ++i) l += p.j[j * 8 + i] * p.j[j * 8 + i]; if (!(l > 0.98f && l < 1.02f)) return false; for (int i = 4; i < 7; ++i) p.j[j * 8 + i] = 0; }
            A.push_back(p);
        }
        const HsPose before = A[kHsJump - 1 - kHsFrom];
        for (int i = 0; i < 9; ++i) { HsPose& p = A[static_cast<size_t>(kHsJump - kHsFrom + i)]; p = hs_mixed(before, p, static_cast<float>(i + 1) / 10.0f); }
        for (int t = 0; t < kHsLen; ++t) {
            const int a = t, b = t - (kHsCutA - kHsFrom) + (kHsCutB - kHsFrom), k = t - (kHsCutA - kHsFrom);
            if (k < 0) P[r].push_back(A[static_cast<size_t>(a)]);
            else if (k < kHsBlend) P[r].push_back(hs_mixed(A[static_cast<size_t>(a)], A[static_cast<size_t>(b)], static_cast<float>(k + 1) / static_cast<float>(kHsBlend + 1)));
            else P[r].push_back(A[static_cast<size_t>(b)]);
        }
    }
    return true;
}
uint16_t hs_half(float v) {                          // to a half float (0x683440 reads them, times 128)
    uint32_t b; std::memcpy(&b, &v, 4);
    const uint32_t s = b >> 16 & 0x8000; const int e = static_cast<int>(b >> 23 & 255) - 112;
    if (e <= 0) return static_cast<uint16_t>(s);
    const uint32_t m = (b & 0x7FFFFF) + 0x1000;      // rounded; a carry goes on into the exponent
    return static_cast<uint16_t>(s | std::min<uint32_t>((static_cast<uint32_t>(e) << 10) + (m >> 13), 0x7BFF));
}
std::vector<unsigned char> hs_motion(const std::vector<HsPose>& P, const CsLeg& L, int height) {   // one motion: a key for every frame
    std::vector<unsigned char> k; const size_t n = P.size();
    auto u8 = [&](uint32_t v) { k.push_back(static_cast<unsigned char>(v)); };
    auto u16 = [&](uint32_t v) { u8(v & 255); u8(v >> 8 & 255); };
    auto even = [&] { if (k.size() & 1) u8(0); return static_cast<uint32_t>(k.size() / 2); };
    uint32_t H[33] = {0, 0x32, 5, static_cast<uint32_t>(n), 132, 0, 0, 21, 0, 0, 0, 0};   // 2 the joints, 0x10 the control, 0x20 the hips; no events
    std::vector<uint16_t> y;                         // the hips so high that the lower foot stands on the floor
    for (auto& p : P) { const float s = cs_sole(p.j, L); y.push_back(hs_half((s > -1400.0f && s < -400.0f ? -s : static_cast<float>(height)) / 128.0f)); }
    u16(0); u16(y[0]); u16(0);
    for (size_t t = 0; t < n + 4; ++t) { u8(1); u16(0); u16(y[std::min(t, n - 1)]); u16(0); u16(0); u16(0); u16(0); }
    for (int j = 0; j < 21; ++j) {
        H[12 + j] = even(); float was[4] = {0, 0, 0, 1};
        for (size_t t = 0; t < n + 4; ++t) {
            const float* q = P[std::min(t, n - 1)].j + j * 8; const float s = was[0] * q[0] + was[1] * q[1] + was[2] * q[2] + was[3] * q[3] < 0 ? -1.0f : 1.0f; uint64_t v = 0;
            for (int i = 0; i < 4; ++i) {
                was[i] = q[i] * s; const float c = std::clamp(was[i], -1.0f, 1.0f) * 2047.0f;
                v |= static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int>(c < 0 ? c - 0.5f : c + 0.5f)) & 0xFFFu) << 12 * i;
            }
            u8(0x81); for (int i = 0; i < 6; ++i) u8(static_cast<uint32_t>(v >> 8 * i & 255));   // 0x80: no second turn for the curve
        }
    }
    H[8] = even();
    u16(1); u16(0); u16(static_cast<uint32_t>(height)); u16(0);
    for (int i = 0; i < 2; ++i) { u16(static_cast<uint32_t>(n + 8)); u16(0); u16(static_cast<uint32_t>(height)); u16(0); }
    H[6] = H[11] = even(); for (int i = 0; i < 16; ++i) u8(0);
    std::vector<unsigned char> out(sizeof H); std::memcpy(out.data(), H, sizeof H); out.insert(out.end(), k.begin(), k.end());
    while (out.size() & 15) out.push_back(0);
    return out;
}
void hs_read() {
    std::vector<HsPose> P[2];
    if (!hs_people(P)) { g_hs_read = -1; logf("handshake: the scene's motion could not be read: no handshake"); return; }
    // the way from the one to the other on the first frame, and the middle between them
    const float dx = P[1][0].x - P[0][0].x, dz = P[1][0].z - P[0][0].z, l = std::sqrt(dx * dx + dz * dz), s = dx / l, c = dz / l, mx = (P[0][0].x + P[1][0].x) * 0.5f, mz = (P[0][0].z + P[1][0].z) * 0.5f;
    if (!(l > 300.0f && l < 2000.0f && c > -0.9f)) { g_hs_read = -1; logf("handshake: the two stand %.0f apart: no handshake", l); return; }
    const float ch = std::sqrt((1.0f + c) * 0.5f), sh = s / (2.0f * ch);
    for (int r = 0; r < 2; ++r) for (auto& p : P[r]) {
        const float x = p.x - mx, z = p.z - mz;
        g_hs_at[r].push_back({x * c - z * s, x * s + z * c});
        const float a[4] = {0, r ? -ch : -sh, 0, r ? -sh : ch}, b[4] = {p.j[0], p.j[1], p.j[2], p.j[3]};   // turned back by that way (the other one faces the other way round)
        p.j[0] = a[3] * b[0] + a[1] * b[2]; p.j[1] = a[3] * b[1] + a[1] * b[3]; p.j[2] = a[3] * b[2] - a[1] * b[0]; p.j[3] = a[3] * b[3] - a[1] * b[1];
    }
    // the players' arms reach further than the scene's two: in the clasp the wrists (joint 10) came side by side. That much further apart from
    // the low five to the pull into the hug: palm on palm.
    auto part = [](int n, int from, int to) { const float q = std::clamp(static_cast<float>(n - from) / static_cast<float>(to - from), 0.0f, 1.0f); return q * q * (3.0f - 2.0f * q); };
    for (int n = 0; n < kHsLen; ++n) for (int r = 0; r < 2; ++r) g_hs_at[r][static_cast<size_t>(n)][1] += (r ? 0.5f : -0.5f) * kHsApart * part(n, 196, 232) * (1.0f - part(n, 392, 440));
    std::vector<unsigned char> M[4]; size_t total = 0x10 + 4 * 0x10;
    for (int i = 0; i < 4; ++i) { M[i] = hs_motion(P[i >> 1], i & 1 ? kLegSnake : kLegRaiden, i & 1 ? 1024 : 1047); total += M[i].size(); }   // Snake's part, Otacon's; for Raiden's legs, for Snake's
    g_hs_mem.assign(total + 16, 0);
    unsigned char* b = reinterpret_cast<unsigned char*>((reinterpret_cast<uintptr_t>(g_hs_mem.data()) + 15) & ~static_cast<uintptr_t>(15));
    const uint32_t head[4] = {0x6152414D, 21, 4, 0x50}; std::memcpy(b, head, 16);
    uint32_t h = 2166136261u; size_t o = 0x50;
    for (int i = 0; i < 4; ++i) {
        for (unsigned char v : M[i]) h = (h ^ v) * 16777619u;
        unsigned char* m = b + o; std::memcpy(m, M[i].data(), M[i].size()); o += M[i].size();
        const uint64_t at_ = reinterpret_cast<uint64_t>(m), keys = at_ + 132;
        std::memcpy(m + 0x10, &keys, 8); std::memcpy(b + 0x10 + 0x10 * i, &at_, 8);   // pointers, as 0xBEC30 makes them after a load
    }
    for (auto& a : g_hs_at) h = (h ^ fnv(a.data(), a.size() * 8)) * 16777619u;
    h ^= h >> 16; h ^= h >> 8;
    g_hs_tag = static_cast<uint8_t>(1 + h % 63); g_hs_blob = b; g_hs_read = 1;
    logf("handshake: read, %d frames, %zu bytes, check %02X", kHsLen, total, g_hs_tag);
}
DWORD WINAPI hs_thread(void*) { hs_read(); return 0; }
void hs_start() { if (HANDLE t = CreateThread(nullptr, 0, hs_thread, nullptr, 0, nullptr)) CloseHandle(t); }

// ---- the two in it ----
void hs_play(unsigned char* w, int);
bool hs_plays(const unsigned char* w) { return w && *reinterpret_cast<void* const*>(w + 0xC60) == reinterpret_cast<void*>(&hs_play); }
bool hs_in(int k) { return g_hs.on || hs_plays(cqc_work(k)); }
void hs_epoch() { g_hs = Shake{}; g_hs_out[0] = g_hs_out[1] = 0; g_hs_no = g_hs_end = ""; g_hs_own = g_hs_read == 1 ? g_hs_tag : 0; g_hs_peer = 0; }
void hs_stop(const char* why) {                      // both stand up from it in their next updates (hs_play)
    if (!g_hs.on) return;
    logf("handshake: over: %s; %d ticks%s, tick %u", why, g_hs.n, g_hs.hug ? ", with the hug" : "", g_ls_T);
    g_hs_end = why; g_hs.on = 0; g_hs.enter[0] = g_hs.enter[1] = 0; g_hs.push = 20; g_hs.cool = 45;
}
void hs_reset() { hs_stop("the session ended"); g_hs = Shake{}; }   // in or out of a session: both stand up from it by themselves (hs_play), with their own motions
void hs_file(unsigned char* w, int k) {              // as 0x57B050 with our file in place of one from the cache
    unsigned char* mo = *reinterpret_cast<unsigned char**>(w + 0x298);
    *reinterpret_cast<unsigned char**>(mo) = g_hs_blob;
    reinterpret_cast<void (*)(void*)>(g_base + 0x258D60)(*reinterpret_cast<void**>(mo + 0x80)); *reinterpret_cast<void**>(mo + 0x80) = nullptr;
    *reinterpret_cast<int32_t*>(w + 0x648) = -1; *reinterpret_cast<uint32_t*>(w + 0x1458) = kHsFile;
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x81740)(w + 0x1460); *reinterpret_cast<uint64_t*>(w + 0x1478) = 0;
    g_hs_out[k] = 1; g_hs_outw[k] = w;
}
void hs_back(unsigned char* w, int k) {              // inside his own update, before an action of the game's own runs
    if (!std::exchange(g_hs_out[k], 0) || g_hs_outw[k] != w) return;
    reinterpret_cast<void (*)(unsigned char*, uint32_t)>(g_base + 0x57B050)(w, *reinterpret_cast<uint32_t*>(w + 0x1418));
}
void hs_play(unsigned char* w, int) {                // the action of both
    const int k = rv_player(w);
    if (k < 0 || !g_hs.on || !g_hs_out[k]) { if (k >= 0) hs_back(w, k); cqc_set(w, g_base + 0x51A790); return; }
    *reinterpret_cast<uint64_t*>(w + 0xC90) |= 0x6300ull; at<uint64_t>(0x1552098) |= 0x6000000ull;   // as a held player's (cqc_victim)
    if (g_hs.seen[k]) return;
    g_hs.seen[k] = 1; *reinterpret_cast<int32_t*>(w + 0x648) = -1;
    const int legs = *reinterpret_cast<uint32_t*>(w + 0x1418) == 0x6891CC;   // "snake"
    reinterpret_cast<void (*)(unsigned char*, int, int, int)>(g_base + 0x57B770)(w, (k == g_hs.h ? 0 : 2) + legs, 0, 12);
}
void hs_act(unsigned char* w, int k) {               // hook B, before the action call
    if (g_hs_out[k] && (!hs_plays(w) || g_rv.force[k])) hs_back(w, k);
    if (!std::exchange(g_hs.enter[k], 0) || !g_hs.on) return;
    if (cqc_taken(w) || g_rv.force[k] || *reinterpret_cast<uint64_t*>(w + 0xC78)) { g_hs.gone = 1; return; }
    cqc_hands_empty(w, k); hs_file(w, k); cqc_set(w, reinterpret_cast<void*>(&hs_play));
}
void hs_place(int k, int n, float& x, float& z) {    // where player k is n ticks in
    const auto& a = g_hs_at[k == g_hs.h ? 0 : 1]; const auto& p = a[static_cast<size_t>(std::clamp(n, 0, static_cast<int>(a.size()) - 1))];
    const float s = sin4096(g_hs.yaw), c = sin4096(g_hs.yaw + 1024);
    x = g_hs.mid[0] + p[0] * c + p[1] * s; z = g_hs.mid[1] - p[0] * s + p[1] * c;
}
void hs_move(unsigned char* w) {                     // 0x521593: his step, before the control update (as cqc_move)
    const int k = g_hs.on ? rv_player(w) : -1;
    if (k < 0 || !hs_plays(w)) return;
    float x, z; hs_place(k, g_hs.n, x, z); int yaw = (g_hs.yaw + (k == g_hs.h ? 0 : 2048)) & 0xFFF;
    if (g_hs.n < kHsEase) {
        float q = static_cast<float>(g_hs.n + 1) / static_cast<float>(kHsEase); q = q * q * (3.0f - 2.0f * q);
        x = g_hs.p0[k][0] + (x - g_hs.p0[k][0]) * q; z = g_hs.p0[k][1] + (z - g_hs.p0[k][1]) * q;
        const int d = ((yaw - g_hs.y0[k] + 2048) & 0xFFF) - 2048; yaw = (g_hs.y0[k] + d * std::min(g_hs.n + 1, kHsEase) / kHsEase) & 0xFFF;
    }
    const auto* p = reinterpret_cast<const float*>(w + 0x60); const int16_t f = static_cast<int16_t>(yaw);
    *reinterpret_cast<float*>(w + 0x70) = x - p[0]; *reinterpret_cast<float*>(w + 0x78) = z - p[2];
    std::memcpy(w + 0x82, &f, 2); std::memcpy(w + 0x8A, &f, 2);
}
const char* hs_refuse(int k, unsigned char* const w[2], bool answer) {   // why player k cannot ask (answer) now
    if (!hs_agreed()) return "the motion is not the same on both copies, or too early in this area";
    if (g_hs.cool > 0 || g_cqc.on) return "just now";
    for (int i = 0; i < 2; ++i) {
        if (rv_action(w[i]) != 0x51A790 || *reinterpret_cast<int16_t*>(w[i] + 0x13D0)) return "not both standing";
        if ((i == k || answer) && pv_in_hand(w[i])) return "a weapon in the hand";
    }
    if (const auto* b = state_block(); b && *reinterpret_cast<const uint16_t*>(b + 0x11A)) return "an alert";
    return cqc_refuse(k, false, w, &kHsRules);
}
bool hs_room(unsigned char* const w[2]) {            // floor and no wall wherever the two go
    const auto* a = reinterpret_cast<const float*>(w[0] + 0x60); const float base = pv_floor(w[0]), from[3] = {g_hs.mid[0], a[1], g_hs.mid[1]};
    for (int n = 0; n < kHsLen; n += 40) for (int k = 0; k < 2; ++k) {
        float x, z, fy = 0; hs_place(k, n, x, z); const float dx = x - from[0], dz = z - from[2], l = std::max(std::sqrt(dx * dx + dz * dz), 1.0f), to[3] = {x + dx / l * 250.0f, a[1], z + dz / l * 250.0f};
        if (!cqc_floor(w[0], x, a[1], z, fy) || std::fabs(fy - base) > 120.0f || qa_ray(*reinterpret_cast<const uint32_t*>(w[0] + 0x124), from, to, nullptr)) return false;
    }
    return true;
}
void hs_eye(int a, int dist, float* e);
void hs_pick(unsigned char* const w[2]) {            // the side to watch from: the first with nothing between it and the two; none: the screens stay as they are
    Shake& S = g_hs; const uint32_t map = *reinterpret_cast<const uint32_t*>(w[0] + 0x124); S.dist = 0;
    for (int dist : {2100, 1750, 1400}) for (int a : {1024, -1024, 800, -800, 1248, -1248}) {
        float e[3], x[3], t[3]; hs_eye(a, dist + 250, x); hs_eye(a, dist, e);
        bool clear = true;
        for (int i = 0; i < 4 && clear; ++i) {       // the middle at two heights, then either one's place
            t[0] = S.mid[0]; t[1] = S.floor + (i ? 1050.0f : 500.0f); t[2] = S.mid[1];
            if (i > 1) hs_place(i - 2, 0, t[0], t[2]);
            clear = !qa_ray(map, t, x, nullptr);
        }
        if (clear) { S.cam = a; S.dist = dist; return; }
    }
}
void hs_link(int h, unsigned char* const w[2]) {     // the two agree
    Shake& S = g_hs; const auto* a = reinterpret_cast<const float*>(w[h] + 0x60); const auto* b = reinterpret_cast<const float*>(w[h ^ 1] + 0x60);
    S.ask[0] = S.ask[1] = S.pend[0] = S.pend[1] = 0; S.h = h; S.mid[0] = (a[0] + b[0]) * 0.5f; S.mid[1] = (a[2] + b[2]) * 0.5f;
    float best = -1.0e9f; for (int f = 0; f < 4096; ++f) { const float d = (b[0] - a[0]) * sin4096(f) + (b[2] - a[2]) * sin4096(f + 1024); if (d > best) { best = d; S.yaw = f; } }
    if (!hs_room(w)) { S.cool = 45; g_hs_no = "no room"; toast("NOT ENOUGH ROOM HERE"); logf("handshake: no room at (%.0f %.0f %.0f), tick %u", S.mid[0], a[1], S.mid[1], g_ls_T); return; }
    for (int k = 0; k < 2; ++k) { std::memcpy(&S.p0[k][0], w[k] + 0x60, 4); std::memcpy(&S.p0[k][1], w[k] + 0x68, 4); S.y0[k] = *reinterpret_cast<int16_t*>(w[k] + 0x82); S.enter[k] = 1; S.seen[k] = 0; }
    S.on = 1; S.n = S.hug = S.gone = 0; S.floor = pv_floor(w[0]); hs_pick(w);
    logf("handshake: P%d with P%d, picture %d at %d, %.0f apart, tick %u", h + 1, (h ^ 1) + 1, S.dist, S.cam, std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[2] - a[2]) * (b[2] - a[2])), g_ls_T);
}
int hs_tick(uint32_t T, const unsigned char* host, const unsigned char* guest) {   // ls_pads, after cqc_tick, every tick on both copies: the players whose pads are dead
    Shake& S = g_hs; uint32_t b[2], press[2]; std::memcpy(&b[0], host + 4, 4); std::memcpy(&b[1], guest + 4, 4);
    for (int k = 0; k < 2; ++k) { press[k] = b[k] & ~S.prev[k]; S.prev[k] = b[k]; }
    unsigned char* w[2] = {at<unsigned char*>(kPlayerWorkRva), g_p2};
    if (!w[0] || !w[1] || *reinterpret_cast<uint64_t*>(g_p2 + 8) == reinterpret_cast<uint64_t>(g_base + 0x0A8800)) { hs_stop("a player is gone"); S.ask[0] = S.ask[1] = 0; return 0; }
    if (S.on) { if (!g_handshake || g_pvp.on) hs_stop("off"); else if (const char* why = cqc_cut(w, true)) hs_stop(why); }
    if (!T || g_rv.upd_epoch[0] != g_ls_epoch || g_rv.upd_epoch[1] != g_ls_epoch || g_rv.upd_tick[0] != T - 1 || g_rv.upd_tick[1] != T - 1) return 0;   // the world stands still
    if (S.push > 0) --S.push;
    if (S.cool > 0) --S.cool;
    if (S.on) {
        ++S.n;
        const auto* blk = state_block();
        for (int k = 0; k < 2 && S.on; ++k) {
            float x, z; hs_place(k, S.n - 1, x, z); const auto* p = reinterpret_cast<const float*>(w[k] + 0x60);
            if (S.gone || (S.n > 2 && !hs_plays(w[k])) || g_rv.downed[k]) hs_stop("a player was taken out of it");
            else if (S.n > 20 && (press[k] & 0xE0)) hs_stop("a button");   // Circle, Cross, Square
            else if (S.n > kHsEase + 10 && (x - p[0]) * (x - p[0]) + (z - p[2]) * (z - p[2]) > 350.0f * 350.0f) hs_stop("a player is not in his place");
        }
        if (S.on && blk && *reinterpret_cast<const uint16_t*>(blk + 0x11A)) hs_stop("an alert");
        if (S.on && S.n == kHsHugAt) S.hug = (b[0] & b[1] & kRvButton) != 0;
        if (S.on && S.n >= (S.hug ? kHsLen - 2 : kHsShake)) hs_stop("done");
    } else if (g_handshake && !g_pvp.on) for (int k = 0; k < 2; ++k) {
        if (S.ask[k] > 0) --S.ask[k];
        if (press[k] & kRvButton) S.pend[k] = kHsWait;        // the game goes first: a door, a locker or a ladder takes him out of his stand
        if (S.pend[k] == 0 || --S.pend[k]) continue;
        const bool answer = S.ask[k ^ 1] > 0;
        if (const char* why = hs_refuse(k, w, answer)) { g_hs_no = why; continue; }
        if (answer) { hs_link(k ^ 1, w); break; }
        S.ask[k] = kHsAsk;
        logf("handshake: P%d asks, tick %u", k + 1, T);
    }
    return hs_plays(w[0]) || hs_plays(w[1]) || S.on ? 3 : 0;
}
uint32_t hs_fp() {
    static_assert(sizeof(Shake) % 4 == 0);
    const uint32_t v[] = {fnv(&g_hs, sizeof g_hs), static_cast<uint32_t>(hs_agreed()), static_cast<uint32_t>(g_hs_out[0] | g_hs_out[1] << 1)};
    return fnv(v, sizeof v);
}
const char* hs_notice() {                            // display only
    const Shake& S = g_hs; const int me = rv_local(); static char s[96];
    if (!g_ls_active) return nullptr;
    if (S.on) return S.n >= kHsClasp && S.n < kHsHugAt ? "HOLD TRIANGLE TO HUG" : nullptr;
    if (S.ask[me ^ 1] > 0) {
        const unsigned char* w = cqc_work(me);
        std::snprintf(s, sizeof s, w && pv_in_hand(w) ? "%s WANTS TO SHAKE HANDS: PUT YOUR WEAPON AWAY, THEN TRIANGLE" : "%s WANTS TO SHAKE HANDS: TRIANGLE", rv_name(me ^ 1));
        return s;
    }
    return S.ask[me] > 0 ? "YOU HOLD OUT YOUR HAND" : nullptr;
}
Value hs_value() {
    const Shake& S = g_hs; Value v = Value::object();
    v.set("read", static_cast<int>(g_hs_read)); v.set("own", static_cast<int>(g_hs_own)); v.set("peer", static_cast<int>(g_hs_peer)); v.set("agreed", hs_agreed());
    v.set("on", S.on != 0); v.set("n", S.n); v.set("hug", S.hug != 0); v.set("by", S.h + 1); v.set("dist", S.dist); v.set("cam", S.cam); v.set("ask1", S.ask[0]); v.set("ask2", S.ask[1]); v.set("refused", std::string(g_hs_no)); v.set("ended", std::string(g_hs_end));
    return v;
}
// The picture: both screens show the two from the side, close (display only; no wall in between: hs_pick). The guest's drawn view, and
// the host's as while down (downview: P2's view), get this eye and target for the draw.
bool hs_shot() { return g_hs.on && g_hs.dist && g_hs.n > 0 && g_ls_active; }
void hs_eye(int a, int dist, float* e) { e[0] = g_hs.mid[0] + sin4096(g_hs.yaw + a) * static_cast<float>(dist); e[1] = g_hs.floor + 1450.0f; e[2] = g_hs.mid[1] + sin4096(g_hs.yaw + a + 1024) * static_cast<float>(dist); }
void hs_camera(float* v) {
    if (!hs_shot()) return;
    hs_eye(g_hs.cam, g_hs.dist - g_hs.dist * std::min(g_hs.n, kHsLen) / (8 * kHsLen), v);   // slowly nearer
    v[4] = g_hs.mid[0]; v[5] = g_hs.floor + 1050.0f; v[6] = g_hs.mid[1];
}
