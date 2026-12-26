// ---- DOUG (an easter egg: a friend's dog) ----
// He is hidden in the places of kDougSpots, some on the Tanker and some on the Plant. A player's shot at him does him no harm: he goes along, as an
// item of both players: item 28, "RAZOR", which the game names but has no picture, no list entry and no script for. He shows in the item window next
// to the dog tags, with how many of the chapter's were found, and equips as they do (nothing happens, his face is on the screen). Snake and
// Raiden have item lists of their own, so each counts his own chapter's. Which ones were found is a bit each in the list's last place, which no item uses,
// and goes with the save; he lies in a place again only while one of the two players has not found him there.
// The model (doug_data.h, from the owner's Blender file) is built in memory as the game's own files are: a kms (one object, one mesh of
// four points that nobody sees) and its HD mesh (.cmdl), registered under a name of ours. His picture is a texture of ours behind a texture
// block of ours (see LookPic), so nothing of it is registered with the game. Load, body and hit are simulation: the same tick on both copies.
#include "extras_data.h"
#include "extras_icon.h"
#include "extras_sound.h"
#include "extras_icon2.h"
constexpr int kDougItem = 28;
constexpr float kDougR = 340.0f, kDougUp = 150.0f;   // the ball a shot has to pass through: its size, its middle above his feet
const char kDougText[] = "Doug, Doug, the favoured chug.\nDoug, Doug, pissing on the rug.\nDoug, Doug, the fabled pisser.\nDoug, Doug, quite the kisser.";
const char kEarsText[] = "The ears of the favoured chug.\nOne up, one down.\nFor those who found every Doug.";
struct DougSpot { const char* area; bool snake; int bit; float at[3]; int yaw; };
DougSpot g_doug_spots[] = {   // no more than kDougHere to an area; a place's bit never changes (saves)
    {"w25a", false, 0, {18080, 5000, -179650}, 3810},      // the corner of the raised rim round the far strut's roof, under the drone: only a scope finds him
    {"w25a", false, 1, {-365, -1000, -154650}, 2048},      // behind the second tank on the same bridge
    {"w20a", false, 2, {43330, -4500, -86000}, 1024},      // Strut E, parcel room: in the crawlway downstairs, in front of the item box
    {"w22a", false, 3, {47250, 0, -21800}, 2560},          // Strut F, warehouse: the nook between two stacks of crates upstairs
    {"w16a", false, 4, {-47150, 1500, -105230}, 0},        // Strut C: a shelf of the pantry
    {"w24c", false, 5, {-2500, -8496, -50500}, 3072},      // Shell 1 B1: under a table among the hostages
    {"w25c", false, 6, {38233, 3500, -202030}, 3394},      // Strut L's bridge: on top of the doorway, where the gulls sit
    {"w31c", false, 7, {-18250, -6950, -258600}, 1024},    // Shell 2 B1: an open locker in Emma's room
    {"w01f", true, 0, {8700, 2060, -19735}, 0},            // crew lounge: the shelf above the wine glasses
    {"w04a", true, 1, {1300, -17000, -1500}, 2048},      // the marines' hold: beside the lectern, at the Commandant's speech
    {"w00a", true, 2, {4970, 3000, -21560}, 0},            // the first deck, in the rain: on top of a mooring post
    {"w02a", true, 3, {15284, -4950, -21681}, 3640},       // engine room: in the open crate beside the lockers with the toy
};
constexpr int kDougBits = 47, kDougHere = 2;   // the item list has 48 places, its items end long before
struct DougOne { DougSpot* s = nullptr; int on = 0, hit = 0; unsigned char *actor = nullptr, *model = nullptr; };
struct DougSim { uint32_t epoch = ~0u; int tries = 0; bool done = false; DougOne one[kDougHere]; bool any() const { return one[0].on || one[1].on; } };
DougSim g_doug;
LookPic g_doug_pic[3]; ID3D11Device* g_doug_dev = nullptr;   // his coat, his face for the item window
uint64_t g_doug_found = 0; bool g_doug_menu = false; std::string g_doug_why = "not tried";
uint32_t doug_key(int which = 0) { static const uint32_t k[2] = {h24("coop_doug"), h24("coop_dougears")}; return k[which]; }
// The DOUG EARS (the owner's idea): whoever finishes the game with every Doug found, the Tanker's and the Plant's, gets them for good
// (mgs2coop_extras.txt next to the mod; the host's word counts in a session: dougears). Item 40, "WIG D", which the game names and lists but
// never gives and has no wig for. They are his own two ears, cut out of his model, on the head of whoever has the item equipped.
constexpr int kEarsItem = 40;
bool g_doug_ears = false, g_doug_ears_own = false, g_doug_ears_cfg = false;   // in this session / earned on this PC / the config line (tests)
struct DougEars { uint32_t epoch = ~0u; int tries = 0; bool done = false; unsigned char *actor[2] = {}, *model[2] = {}; };
DougEars g_ears;

// ---- his pictures ----
void doug_pic_fields(LookPic& p, int w, int h) {   // the block and the object without a texture yet: the renderer draws nothing then (0x53D07)
    lp_put<void*>(p.obj, 0x00, g_base + 0x72F508); lp_put<int>(p.obj, 0x58, w); lp_put<int>(p.obj, 0x5C, h);
    lp_put<int>(p.obj, 0x60, 1); lp_put<int>(p.obj, 0x64, 1);
    lp_put<float>(p.block, 0x08, 1.0f); lp_put<float>(p.block, 0x0C, 1.0f);
    lp_put<void*>(p.block, 0x20, p.obj); lp_put<uint64_t>(p.block, 0x50, 5); lp_put<uint64_t>(p.block, 0x80, 0x44);
}
void doug_coat_fields(LookPic& p) {   // what a model's texture block has besides (read from the bridge's own): the registers' names and a picture used whole
    lp_put<uint64_t>(p.block, 0x40, 0x7000000000008001ull); lp_put<uint64_t>(p.block, 0x48, 0x0FFFEEEEull);
    lp_put<uint64_t>(p.block, 0x58, 8); lp_put<uint64_t>(p.block, 0x60, 0x80080A0001304000ull); lp_put<uint64_t>(p.block, 0x68, 0x16);
    lp_put<uint64_t>(p.block, 0x70, 0x00080A061D40C000ull); lp_put<uint64_t>(p.block, 0x78, 6); lp_put<uint64_t>(p.block, 0x88, 0x42); lp_put<uint64_t>(p.block, 0x98, 0x7F);
    const float whole[6] = {-0.5f, -0.5f, 1.0f, 1.0f, 0.5f, 0.5f};   // uv = (uv - middle) * scale + middle: zeros squeeze it into one point
    std::memcpy(p.block + 0xA0, whole, sizeof whole);
    p.obj[0x40] = p.obj[0x44] = 0x80;   // the picture's lowest and highest alpha: with 0 the model's draw takes it for invisible (0x61F7)
}
void doug_icon_fields(LookPic& p) {   // the item window takes a picture's size from its block (0x83210: 2 ^ TW * u scale, 2 ^ TH * v scale): 72 x 48, as all of them
    lp_put<uint64_t>(p.block, 0x70, 0x00080A061D40C000ull & ~(0xFFull << 26) | 7ull << 26 | 6ull << 30);
    lp_put<float>(p.block, 0x08, 72.0f / 128.0f); lp_put<float>(p.block, 0x0C, 48.0f / 64.0f); p.obj[0x44] = 0x80;
}
bool doug_alive(const std::vector<unsigned char*>& live, unsigned char* a, unsigned char* m) {   // the actor of ours that holds this model is still there (an area's end takes them)
    return a && m && std::find(live.begin(), live.end(), a) != live.end() && *reinterpret_cast<unsigned char**>(a + 8) == g_base + 0x3930 && *reinterpret_cast<unsigned char**>(a + 0x68) == m;
}
void doug_set_id() {   // drawing only: the game draws its models set of textures by set of textures (0x9C680: obj+0x90 against the loaded sets); he has none of his own, so he goes along with one that is loaded
    const int n = std::min(at<int>(0x15520E4), 256);
    std::pair<unsigned char*, unsigned char*> all[] = {{g_doug.one[0].actor, g_doug.one[0].model}, {g_doug.one[1].actor, g_doug.one[1].model}, {g_ears.actor[0], g_ears.model[0]}, {g_ears.actor[1], g_ears.model[1]}};
    if (std::none_of(std::begin(all), std::end(all), [](auto& x) { return x.second != nullptr; })) return;
    const auto live = all_actors();
    for (auto& [actor, model] : all) {
    if (!doug_alive(live, actor, model)) continue;
    auto* own = reinterpret_cast<uint32_t*>(model + 0x90); uint32_t first = 0; bool there = false;
    for (int i = 0; i < n; ++i) {
        auto* e = at<unsigned char*>(0x17D4DC0 + static_cast<uint32_t>(i) * 8); auto* d = e ? *reinterpret_cast<unsigned char**>(e + 0x418) : nullptr;
        if (!d || (d[0x14] & 6)) continue;
        const uint32_t k = *reinterpret_cast<uint32_t*>(e + 0x408);
        if (k == *own) { there = true; break; }
        if (!first) first = k;
    }
    if (!there) *own = first;
    }
}
void doug_pic_make(LookPic& p, ID3D11Device* dev, int w, int h, std::vector<uint8_t> px, bool mips) {   // px: b, g, r, a (0x80: solid)
    p.tried = true;
    std::vector<std::vector<uint8_t>> L{std::move(px)}; std::vector<std::pair<int, int>> S{{w, h}};
    while (mips && (S.back().first > 1 || S.back().second > 1)) {
        const auto [a, b] = S.back(); const int c = std::max(1, a / 2), d = std::max(1, b / 2); const auto& s = L.back(); std::vector<uint8_t> t(static_cast<size_t>(c * d * 4));
        for (int y = 0; y < d; ++y) for (int x = 0; x < c; ++x) for (int k = 0; k < 4; ++k) {
            const int x0 = std::min(a - 1, x * 2), x1 = std::min(a - 1, x * 2 + 1), y0 = std::min(b - 1, y * 2), y1 = std::min(b - 1, y * 2 + 1);
            t[static_cast<size_t>((y * c + x) * 4 + k)] = static_cast<uint8_t>((s[static_cast<size_t>((y0 * a + x0) * 4 + k)] + s[static_cast<size_t>((y0 * a + x1) * 4 + k)] + s[static_cast<size_t>((y1 * a + x0) * 4 + k)] + s[static_cast<size_t>((y1 * a + x1) * 4 + k)] + 2) / 4);
        }
        L.push_back(std::move(t)); S.push_back({c, d});
    }
    D3D11_TEXTURE2D_DESC d{}; d.Width = static_cast<UINT>(w); d.Height = static_cast<UINT>(h); d.MipLevels = static_cast<UINT>(L.size()); d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<D3D11_SUBRESOURCE_DATA> sd; for (size_t i = 0; i < L.size(); ++i) sd.push_back({L[i].data(), static_cast<UINT>(S[i].first * 4), 0});
    HRESULT hr = dev->CreateTexture2D(&d, sd.data(), &p.tex);
    if (SUCCEEDED(hr)) hr = dev->CreateShaderResourceView(p.tex, nullptr, &p.srv);
    if (FAILED(hr)) { logf("extras: texture failed (%08lX)", static_cast<unsigned long>(hr)); if (p.tex) p.tex->Release(); p.tex = nullptr; p.srv = nullptr; return; }
    p.w = w; p.h = h; lp_put<void*>(p.obj, 0x50, p.tex); lp_put<void*>(p.obj, 0x88, p.srv);
}
void doug_ears_earned() {   // every frame: the credits' area with every Doug in the save
    if (!g_ls_role) g_doug_ears = g_doug_ears_own || g_doug_ears_cfg;
    static uint64_t next = 0; const uint64_t now = GetTickCount64();
    if (g_doug_ears_own || now < next || !state_block()) return;
    next = now + 500; char area[16]; current_area(area);
    if (std::strcmp(area, "ending")) return;
    int want[2] = {}, have[2] = {};
    for (auto& s : g_doug_spots) want[s.snake] |= 1 << s.bit;
    for (int k = 0; k < 2; ++k) have[k] = *reinterpret_cast<int16_t*>(state_block() + (k ? 0x1EC : 0x33C) + kDougBits * 2);
    if ((have[0] & want[0]) != want[0] || (have[1] & want[1]) != want[1] || have[0] < 0 || have[1] < 0) return;
    g_doug_ears_own = true;
    if (FILE* f = _wfopen((g_plugin_dir + L"\\mgs2coop_extras.txt").c_str(), L"w")) { std::fputs("ears 1\n", f); std::fclose(f); }
    toast("EVERY DOUG FOUND: THE DOUG EARS ARE YOURS"); logf("extras: finished with all of them: earned");
}
void doug_frame() {   // every frame, before the draw: his pictures on the game's device (drawing only)
    if (!g_base) return;
    doug_set_id();
    if (g_doug_menu) { at<void*>(0x16CBBC0 + kDougItem * 8) = g_doug_pic[1].block; at<void*>(0x16CBBC0 + kEarsItem * 8) = g_doug_pic[2].block; }
    doug_ears_earned();
    auto* r = at<unsigned char*>(0x13D5280); auto* dev = r ? *reinterpret_cast<ID3D11Device**>(r + 0x298) : nullptr;
    if (!dev) return;
    if (dev != g_doug_dev) {
        for (auto& p : g_doug_pic) { lp_put<void*>(p.obj, 0x50, nullptr); lp_put<void*>(p.obj, 0x88, nullptr); if (p.srv) p.srv->Release(); if (p.tex) p.tex->Release(); p.srv = nullptr; p.tex = nullptr; p.tried = false; }
        g_doug_dev = dev;
    }
    if (!g_doug_pic[0].tried && (g_doug.any() || g_ears.model[0])) {
        using namespace dougdata; std::vector<uint8_t> px(static_cast<size_t>(kTexW * kTexH * 4));
        for (size_t i = 0; i < static_cast<size_t>(kTexW * kTexH); ++i) { const uint8_t* c = kPal + kPix[i] * 3; px[i * 4] = c[2]; px[i * 4 + 1] = c[1]; px[i * 4 + 2] = c[0]; px[i * 4 + 3] = 0x80; }
        doug_pic_make(g_doug_pic[0], dev, kTexW, kTexH, std::move(px), true);
    }
    if (!g_doug_pic[1].tried) doug_pic_make(g_doug_pic[1], dev, 144, 96, std::vector<uint8_t>(dougdata::kIcon, dougdata::kIcon + sizeof dougdata::kIcon), false);
    if (!g_doug_pic[2].tried) doug_pic_make(g_doug_pic[2], dev, 144, 96, std::vector<uint8_t>(dougdata::kEarsIcon, dougdata::kEarsIcon + sizeof dougdata::kEarsIcon), false);
}

void doug_bark() {   // both screens hear him (Windows' own player: the game has no such sound, and its volume in the mixer counts)
    using Play = BOOL (WINAPI*)(const char*, HMODULE, DWORD);
    static const Play play = [] { HMODULE m = LoadLibraryA("winmm.dll"); return m ? reinterpret_cast<Play>(reinterpret_cast<void*>(GetProcAddress(m, "PlaySoundA"))) : nullptr; }();
    const bool ok = play && play(reinterpret_cast<const char*>(dougdata::kBark), nullptr, 0x0004 | 0x0001 | 0x0002);   // from memory, not waiting, silence if it cannot
    logf("extras: sound %s", ok ? "played" : "not played");
}

// ---- his files ----
struct DougOut { std::vector<unsigned char> d; void be(uint32_t v) { for (int i = 24; i >= 0; i -= 8) d.push_back(static_cast<unsigned char>(v >> i)); } void bf(float f) { uint32_t v; std::memcpy(&v, &f, 4); be(v); }
    template <class T> void le(T v) { const size_t n = d.size(); d.resize(n + sizeof v); std::memcpy(d.data() + n, &v, sizeof v); } };
uint16_t doug_half(float f) {   // 0..1 only
    if (f < 6.2e-5f) return 0;
    int e = 15; while (f < 1.0f) { f *= 2.0f; --e; }
    while (f >= 2.0f) { f *= 0.5f; ++e; }
    return static_cast<uint16_t>(e << 10 | static_cast<int>((f - 1.0f) * 1024.0f));
}
struct DougMesh { std::vector<float> pos, uv; std::vector<uint32_t> nrm; std::vector<uint16_t> idx; };
constexpr int kEarsTri = 168, kEarsTris = 36;                    // his ears in the model: two pieces of 18
constexpr float kEarsFrom[3] = {45, 250, 60}, kEarsTo[3] = {0, 94, 8}, kEarsSize = 1.45f;   // the middle between them on his head -> on a player's (the head joint: up y, forward z, about 158 wide, the crown at 135)
const DougMesh& doug_mesh(int which) {
    static const DougMesh all = [] { using namespace dougdata; DougMesh m; m.pos.assign(kPos, kPos + kVerts * 3); m.uv.assign(kUv, kUv + kVerts * 2); m.nrm.assign(kNrm, kNrm + kVerts); m.idx.assign(kIdx, kIdx + kTris * 3); return m; }();
    static const DougMesh ears = [] {
        DougMesh m; std::vector<int> to(dougdata::kVerts, -1);
        for (int i = kEarsTri * 3; i < (kEarsTri + kEarsTris) * 3; ++i) {
            const int v = dougdata::kIdx[i];
            if (to[v] < 0) {
                to[v] = static_cast<int>(m.nrm.size()); m.nrm.push_back(dougdata::kNrm[v]); m.uv.push_back(dougdata::kUv[v * 2]); m.uv.push_back(dougdata::kUv[v * 2 + 1]);
                for (int k = 0; k < 3; ++k) m.pos.push_back((dougdata::kPos[v * 3 + k] - kEarsFrom[k]) * kEarsSize + kEarsTo[k]);
            }
            m.idx.push_back(static_cast<uint16_t>(to[v]));
        }
        return m;
    }();
    return which ? ears : all;
}
void doug_box(const DougMesh& m, float lo[3], float hi[3]) {
    for (size_t k = 0; k < 3; ++k) { lo[k] = hi[k] = m.pos[k]; for (size_t i = 1; i < m.nrm.size(); ++i) { lo[k] = std::min(lo[k], m.pos[i * 3 + k]); hi[k] = std::max(hi[k], m.pos[i * 3 + k]); } }
}
std::vector<unsigned char> doug_kms(const DougMesh& mesh) {
    std::vector<unsigned char> k(0x140); float lo[3], hi[3]; doug_box(mesh, lo, hi);
    auto put = [&](size_t o, auto v) { std::memcpy(k.data() + o, &v, sizeof v); };
    put(0x00, 0xC81371u); put(0x04, 1u); put(0x08, 1u);
    put(0x40, 1u); put(0x44, 1u);   // an ordinary prop (0x108: a piece of the scenery, not drawn from here)
    for (size_t i = 0; i < 3; ++i) { put(0x1C + i * 4, lo[i]); put(0x28 + i * 4, hi[i]); put(0x48 + i * 4, lo[i]); put(0x54 + i * 4, hi[i]); }
    put(0x6C, -1); put(0x70, uint64_t{0x90});
    put(0x90, 0x48u); put(0x94, 4u);   // the texture's name stays 0: nothing is looked up (0x8AE56), doug_load puts the block in
    put(0xB0, uint64_t{0xF0}); put(0xB8, uint64_t{0x110}); put(0xC0, uint64_t{0x130});
    static const uint16_t v[4][4] = {{0, 0, 0, 0x1000}, {16, 0, 0, 0x1000}, {0, 16, 0, 0x1000}, {16, 16, 0, 0x1000}}, n[4][4] = {{0, 0, 0xF000, 0x8FFF}, {0, 0, 0xF000, 0x8FFF}, {0, 0, 0xF000, 0x0FFF}, {0, 0, 0xF000, 0x0FFF}};
    std::memcpy(k.data() + 0xF0, v, sizeof v); std::memcpy(k.data() + 0x110, n, sizeof n);
    return k;
}
std::vector<unsigned char> doug_cmdl(const DougMesh& mesh) {
    const auto &kPos = mesh.pos, &kUv = mesh.uv; const auto& kNrm = mesh.nrm; const auto& kIdx = mesh.idx;
    DougOut o, b; const uint32_t V = static_cast<uint32_t>(kNrm.size()); const int kTris = static_cast<int>(kIdx.size() / 3);
    struct Ch { const char* m; uint16_t t; uint32_t size, off; } ch[4] = {{"0SOP", 2, V * 16, 0}, {"0MRN", 9, V * 4, 0}, {"0XET", 5, V * 4, 0}, {"XDIO", 10, V * 4, 0}};
    b.le<uint32_t>(4);
    uint32_t at0 = 4 + 4 * 0x20;
    for (auto& c : ch) { at0 = (at0 + 15) & ~15u; c.off = at0; at0 += c.size; }
    for (auto& c : ch) { for (int i = 0; i < 4; ++i) b.d.push_back(static_cast<unsigned char>(c.m[i])); b.le<uint16_t>(c.t); b.le<uint16_t>(2); b.le<uint32_t>(c.off); b.le<uint32_t>(0); b.le<uint32_t>(c.size); for (int i = 0; i < 3; ++i) b.le<uint32_t>(0); }
    for (int c = 0; c < 4; ++c) {
        b.d.resize(ch[c].off, 0xFF);
        for (uint32_t i = 0; i < V; ++i) {
            if (c == 0) { b.le(kPos[i * 3]); b.le(kPos[i * 3 + 1]); b.le(kPos[i * 3 + 2]); b.le(1.0f); }
            if (c == 1) b.le(kNrm[i]);
            if (c == 2) { b.le(doug_half(kUv[i * 2])); b.le(doug_half(kUv[i * 2 + 1])); }
            if (c == 3) b.le<uint32_t>(0);
        }
    }
    for (int i = 0; i < 4; ++i) o.d.push_back(static_cast<unsigned char>("MODL"[i]));
    o.be(1); o.be(static_cast<uint32_t>(b.d.size())); o.d.insert(o.d.end(), b.d.begin(), b.d.end());
    o.be(kTris * 3); for (int i = 0; i < kTris * 3; ++i) o.be(kIdx[i]);
    o.be(0); o.be(1);
    float lo[3], hi[3]; doug_box(mesh, lo, hi);
    for (float f : lo) o.bf(f);
    for (float f : hi) o.bf(f);
    o.d.push_back(0xFF); o.d.push_back(0xFF); o.d.push_back(0); o.be(0); o.be(V); o.be(0); o.be(kTris * 3);
    o.be(0); o.d.insert(o.d.end(), 8, 0x80); o.d.insert(o.d.end(), 12, 0);
    return o.d;
}
std::string doug_load(int which = 0) {   // as wig_load: heap 2, the HD mesh, the kms; "READY" when it is there
    const uint32_t key = 0x0A000000u | doug_key(which);
    if (cache_find(key)) return "READY";
    if (!stage_loader_idle()) return "stage loader busy";
    static const std::vector<unsigned char> kf[2] = {doug_kms(doug_mesh(0)), doug_kms(doug_mesh(1))}, cf[2] = {doug_cmdl(doug_mesh(0)), doug_cmdl(doug_mesh(1))};
    const auto &kms = kf[which], &cmdl = cf[which];
    if (std::string b = look_budget_check(look_blk(kms.size()), "extras"); !b.empty()) return b;
    if (std::string b = cache_room(1, "extras"); !b.empty()) return b;
    auto* kb = static_cast<unsigned char*>(reinterpret_cast<void* (*)(int, void**, uint64_t, int)>(g_base + 0x0AAEA0)(2, nullptr, kms.size(), 0x80));
    if (!kb) return "no memory";
    std::memcpy(kb, kms.data(), kms.size());
    char area[16], k8[16]; current_area(area); std::snprintf(k8, sizeof k8, "%08x", doug_key(which));
    const std::string folder = std::string(region_dir()) + "/stage/" + area + "/cache/", name = folder + "_win/" + k8 + ".cmdl";
    std::vector<unsigned char> copy(cmdl);
    const uint64_t pend0 = at<uint64_t>(0xAAA478);
    reinterpret_cast<void* (*)(intptr_t, const char*, const char*, void*, int)>(g_base + 0x017F90)(0, name.c_str(), which ? "coop_dougears.cmdl" : "coop_doug.cmdl", copy.data(), static_cast<int>(copy.size()));
    reinterpret_cast<void (*)(intptr_t, const char*)>(g_base + 0x025530)(0, folder.c_str());
    const int rk = reinterpret_cast<int (*)(void*, uint32_t, int)>(g_base + 0x0AEB40)(kb, key, 1);
    reinterpret_cast<void (*)()>(g_base + 0x025550)();
    if (rk != 1 || cache_find(key) != kb) {
        const HeapBlk bl[] = {{kb, kms.size(), key}}; heap_unload(bl, 1, nullptr, 0); hd_pending_clear(pend0, "extras");
        return "registration failed";
    }
    lp_put<void*>(kb, 0x98, g_doug_pic[0].block);
    return "READY";
}

// ---- he himself ----
void doug_matrix(DougOne& o) {
    if (!o.model) return;
    const float s = sin4096(o.s->yaw), c = sin4096(o.s->yaw + 1024);
    const float m[16] = {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, o.s->at[0], o.s->at[1], o.s->at[2], 1};
    std::memcpy(o.model, m, sizeof m);
}
void doug_show(DougOne& d, bool on) {
    if (!d.model) return;
    for (uint32_t o : {0x58u, 0x1D0u}) { auto& f = *reinterpret_cast<uint32_t*>(d.model + o); f = on ? f & ~0x3000u : f | 0x3000u; }
}
unsigned char* doug_body(int which, unsigned char*& actor) {   // an actor that does nothing (update 0x3930: a ret) and takes the model away when it goes (0x2766A0, without a body)
    auto* m = reinterpret_cast<unsigned char* (*)(void*, int, int, void*)>(g_base + 0x08AD90)(cache_find(0x0A000000u | doug_key(which)), 0x12, 0, g_base + 0x748420);
    if (!m) return nullptr;
    auto* a = reinterpret_cast<unsigned char* (*)(int, int, int, int)>(g_base + 0x0A89E0)(8, 0x2000, 0x80, 0);
    if (!a) { reinterpret_cast<void (*)(void*)>(g_base + 0x08A3B0)(m); return nullptr; }
    reinterpret_cast<void (*)(unsigned char*, void*, void*)>(g_base + 0x0A9460)(a, g_base + 0x3930, g_base + 0x2766A0);
    *reinterpret_cast<uint32_t*>(a + 0x10) |= 0x80;
    *reinterpret_cast<uint64_t*>(a + 0x50) = reinterpret_cast<uint64_t>(g_base + 0x0A8AD0);
    std::memset(a + 0x38, 0, 0x18); std::memset(a + 0x58, 0, 0x28);
    *reinterpret_cast<unsigned char**>(a + 0x68) = m;
    reinterpret_cast<int (*)(void*)>(g_base + 0x089A80)(m);
    actor = a;
    return m;
}
bool doug_make(DougOne& o) { o.model = doug_body(0, o.actor); doug_matrix(o); return o.model != nullptr; }
bool doug_snake() { return (*reinterpret_cast<uint16_t*>(state_block() + 6) & 0x1000) != 0; }
int16_t* doug_slot(unsigned char* blk, bool max, int slot = kDougItem) {
    const bool snake = doug_snake();
    return reinterpret_cast<int16_t*>(blk + (max ? snake ? 0x24C : 0x39C : snake ? 0x1EC : 0x33C)) + slot;
}
int doug_all() { const bool snake = doug_snake(); int n = 0; for (auto& s : g_doug_spots) n += s.snake == snake; return n; }
bool doug_has(unsigned char* blk, const DougSpot& s) { const int16_t b = *doug_slot(blk, false, kDougBits); return b > 0 && (b >> s.bit & 1); }
void doug_add(unsigned char* blk, const DougSpot& s) {
    int16_t& b = *doug_slot(blk, false, kDougBits);
    b = static_cast<int16_t>((b > 0 ? b : 0) | 1 << s.bit);
    *doug_slot(blk, true) = static_cast<int16_t>(doug_all()); *doug_slot(blk, false) = static_cast<int16_t>(__builtin_popcount(static_cast<unsigned>(b)));
}
extern DougSpot g_doug_test; char g_doug_test_area[16]; uint32_t g_doug_test_at = 0;
void doug_ears_tick() {   // simulation: both have the item, two pairs are made in every area, hidden until worn
    if (g_ears.epoch != g_ls_epoch) { g_ears = DougEars{}; g_ears.epoch = g_ls_epoch; }
    if (!g_doug_ears || g_ears.done || g_ls_T < 32 || g_ls_T % 16) return;
    bool fresh = false;
    for (unsigned char* blk : {state_block(), g_p2_saved.block}) { fresh |= *doug_slot(blk, false, kEarsItem) <= 0; *doug_slot(blk, true, kEarsItem) = 1; *doug_slot(blk, false, kEarsItem) = 1; }
    if (fresh) { toast("THE DOUG EARS ARE WITH YOUR ITEMS"); logf("extras: both get the second one (tick %u)", g_ls_T); }
    const std::string r = doug_load(1);
    if (r != "READY") { if (++g_ears.tries >= 40) { g_ears.done = true; logf("extras: no second one here (%s)", r.c_str()); } return; }
    for (int k = 0; k < 2; ++k) if ((g_ears.model[k] = doug_body(1, g_ears.actor[k]))) for (uint32_t o : {0x58u, 0x1D0u}) *reinterpret_cast<uint32_t*>(g_ears.model[k] + o) |= 0x3000u;
    g_ears.done = true;
}
int g_ears_shown = 0;   // ls state for tests: 1 P1's, 2 P2's
void doug_ears_draw() {   // hooked_render, before the draw (drawing only): each pair on its wearer's head (joint 12), hidden where his head is
    if (!g_ears.model[0] && !g_ears.model[1]) return;
    g_ears_shown = 0; const auto live = all_actors();
    for (int k = 0; k < 2; ++k) {
        auto* m = g_ears.model[k];
        if (!doug_alive(live, g_ears.actor[k], m)) continue;
        uint32_t hide = 0x3000u; auto* w = k ? g_p2 : at<unsigned char*>(kPlayerWorkRva); auto* blk = k ? g_p2_saved.block : state_block();
        auto* body = w && g_p2 && blk && *reinterpret_cast<int16_t*>(blk + 0x106) == kEarsItem ? *reinterpret_cast<unsigned char**>(w + 0x290) : nullptr;
        if (body && *reinterpret_cast<int16_t*>(body + 0x64) > 12) {
            std::memcpy(m, body + 0x110 + 12 * 0x180, 64);
            hide = (*reinterpret_cast<uint32_t*>(body + 0x58) | *reinterpret_cast<uint32_t*>(body + 0x1D0 + 12 * 0x180)) & 0x3000u;
            if (hide != 0x3000u) g_ears_shown |= 1 << k;
        }
        for (uint32_t o : {0x58u, 0x1D0u}) { auto& f = *reinterpret_cast<uint32_t*>(m + o); f = (f & ~0x3000u) | hide; }
    }
}
void doug_tick() {   // before each lockstep tick, P1's globals live
    if (g_doug.epoch != g_ls_epoch) { g_doug = DougSim{}; g_doug.epoch = g_ls_epoch; g_doug_why = "not tried"; }
    if (!g_p2 || pvp_on() || !g_doug_menu) return;
    cv_tick();
    doug_ears_tick();
    if (g_doug_test_at && g_ls_T == g_doug_test_at) {   // test (doug.place)
        g_doug_test_at = 0; auto& o = g_doug.one[0]; g_doug_why = doug_load();
        if (g_doug_why == "READY") { o.s = &g_doug_test; o.on = doug_make(o) ? 1 : 0; }
    }
    if (!g_doug.done && g_ls_T >= 32 && g_ls_T % 16 == 0) {
        char area[16]; current_area(area); const bool snake = doug_snake(); DougSpot* want[kDougHere]; int n = 0, here = 0;
        for (auto& s : g_doug_spots) if (s.snake == snake && !std::strcmp(area, s.area)) { ++here; if (n < kDougHere && !(doug_has(state_block(), s) && doug_has(g_p2_saved.block, s))) want[n++] = &s; }
        if (!n) { g_doug.done = true; g_doug_why = here ? "both have him" : "another area"; return; }
        const std::string r = doug_load(); g_doug_why = r;
        if (r != "READY") { if (++g_doug.tries >= 40) g_doug.done = true; return; }
        for (int i = 0; i < n; ++i) { auto& o = g_doug.one[i]; o.s = want[i]; o.on = doug_make(o) ? 1 : 0; logf("extras: %s, place %d (tick %u)", o.on ? "he is here" : "no body", o.s->bit, g_ls_T); }
        g_doug.done = true;
    }
    for (auto& o : g_doug.one) if (o.on && o.hit) {
        const bool first = *doug_slot(state_block(), false, kDougBits) <= 0 && *doug_slot(g_p2_saved.block, false, kDougBits) <= 0;
        for (unsigned char* blk : {state_block(), g_p2_saved.block}) doug_add(blk, *o.s);
        const int have = std::max(*doug_slot(state_block(), false), *doug_slot(g_p2_saved.block, false)), all = doug_all();
        logf("extras: P%d found him in place %d, %d of %d (tick %u)", o.hit, o.s->bit, have, all, g_ls_T);
        doug_show(o, false); o.on = 0; o.hit = 0; g_doug_why = "found"; ++g_doug_found;
        char t[64]; std::snprintf(t, sizeof t, have >= all ? "YOU FOUND EVERY DOUG  %d/%d" : "YOU FOUND DOUG  %d/%d", have, all);
        toast(t); doug_bark();
        if (first) cv_ask(doug_snake() ? 0 : 1);   // the first of this chapter: somebody calls about him
    }
}
void doug_bullet(const float* m, int who) {   // a player's bullet is made (ff_bullet_mid, st_psg_mid): m its matrix: rows right, back, up, the place
    if (!m) return;
    for (auto& o : g_doug.one) {
        if (!o.on || o.hit) continue;
        const float* p = o.s->at; const float to[3] = {p[0] - m[12], p[1] + kDougUp - m[13], p[2] - m[14]}, f[3] = {-m[4], -m[5], -m[6]};
        const float ahead = to[0] * f[0] + to[1] * f[1] + to[2] * f[2], ff = f[0] * f[0] + f[1] * f[1] + f[2] * f[2];
        if (!(ahead > 0.0f) || !(ff > 0.5f)) continue;
        const float d2 = to[0] * to[0] + to[1] * to[1] + to[2] * to[2] - ahead * ahead / ff;
        if (d2 > kDougR * kDougR) continue;
        unsigned char* w = who == 2 ? g_p2 : g_p2_updating || g_p2h_active ? g_p1w_cache : at<unsigned char*>(kPlayerWorkRva);
        const float head[3] = {p[0], p[1] + 225.0f, p[2]};
        if (w && qa_ray_ok() && qa_ray(*reinterpret_cast<const uint32_t*>(w + 0x124), m + 12, head, nullptr)) continue;   // something is in the way
        o.hit = who;
    }
}

// ---- the item window ----
SafetyHookInline g_doug_desc_hook;
int g_doug_row[2] = {33, kDougItem};   // the row of the dog tags
void hooked_item_desc(int id) {   // 0x1E54A0: the description of the highlighted item
    if (id == kEarsItem) { reinterpret_cast<void (*)(const char*)>(g_base + 0x1E34A0)(kEarsText); return; }
    if (id != kDougItem) { g_doug_desc_hook.call<void>(id); return; }
    reinterpret_cast<void (*)(const char*)>(g_base + 0x1E34A0)(kDougText);
}
void doug_install() {
    for (auto& p : g_doug_pic) doug_pic_fields(p, 1, 1);
    doug_pic_fields(g_doug_pic[0], dougdata::kTexW, dougdata::kTexH); doug_pic_fields(g_doug_pic[1], 144, 96); doug_pic_fields(g_doug_pic[2], 144, 96);
    doug_coat_fields(g_doug_pic[0]); doug_icon_fields(g_doug_pic[1]); doug_icon_fields(g_doug_pic[2]);
    static const unsigned char desc[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0x83, 0xF9, 0x06};
    const char* name = at<const char*>(0x9474D0 + kDougItem * 8);
    const bool same = at<int>(0x94F680) == 1 && at<int*>(0x94F688) == reinterpret_cast<int*>(g_base + 0x94F53C) && at<int>(0x94F53C) == 33 && at<int>(0x94F4A0) == -1 && name && std::strcmp(name, "RAZOR") == 0 &&
                      at<int>(0x94E830 + kDougItem * 4) == 0 && std::memcmp(g_base + 0x1E54A0, desc, sizeof desc) == 0;
    if (!same) { logf("extras: the item tables differ: left out"); return; }
    g_doug_desc_hook = safetyhook::create_inline(g_base + 0x1E54A0, reinterpret_cast<void*>(&hooked_item_desc));
    if (!g_doug_desc_hook) { logf("extras: no description hook: left out"); return; }
    at<const char*>(0x9474D0 + kDougItem * 8) = "DOUG";
    at<int*>(0x94F688) = g_doug_row; at<int>(0x94F680) = 2;   // the menu by kind
    at<int>(0x94F4A0) = kDougItem;                            // the menu in one line: the list also ends where its table ends (0x94F4A4)
    at<void*>(0x16CBBC0 + kDougItem * 8) = g_doug_pic[1].block;   // his picture: 0x1E3300 fills the table and leaves an item without a name of a picture alone
    at<const char*>(0x9474D0 + kEarsItem * 8) = "DOUG EARS"; at<uint32_t>(0x94E830 + kEarsItem * 4) = 0; at<void*>(0x16CBBC0 + kEarsItem * 8) = g_doug_pic[2].block;
    if (FILE* f = _wfopen((g_plugin_dir + L"\\mgs2coop_extras.txt").c_str(), L"r")) { int v = 0; g_doug_ears_own = std::fscanf(f, "ears %d", &v) == 1 && v == 1; std::fclose(f); }
    g_doug_menu = true;
    logf("extras: ok");
}
Value doug_value() {
    Value v = Value::object(); auto& o = g_doug.one[0]; v.set("on", o.on); v.set("on2", g_doug.one[1].on); v.set("why", g_doug_why); v.set("tries", g_doug.tries); v.set("found", static_cast<int>(g_doug_found)); v.set("ears", g_doug_ears); v.set("earsShown", g_ears_shown); v.set("earsOwn", g_doug_ears_own); v.set("menu", g_doug_menu); v.set("tex", g_doug_pic[0].srv != nullptr); v.set("icon", g_doug_pic[1].srv != nullptr);
    if (o.s) { v.set("place", o.s->bit); v.set("x", o.s->at[0]); v.set("y", o.s->at[1]); v.set("z", o.s->at[2]); v.set("yaw", o.s->yaw); }
    if (g_p2 && state_block()) for (int k = 0; k < 2; ++k) { auto* b = k ? g_p2_saved.block : state_block(); v.set(k ? "p2" : "p1", static_cast<int>(*doug_slot(b, false))); v.set(k ? "bits2" : "bits1", static_cast<int>(*doug_slot(b, false, kDougBits))); }
    return v;
}
DougSpot g_doug_test{"", false, 14, {0, 0, 0}, 0};
Value doug_place(const Value& p) {   // test: ask it of both copies (the hit is simulation). "tick": he is made there if the area has none; else the first one moves
    auto& o = g_doug.one[0]; const float x = static_cast<float>(p.get("x").asNumber(0)), y = static_cast<float>(p.get("y").asNumber(0)), z = static_cast<float>(p.get("z").asNumber(0));
    DougSpot& s = o.s ? *o.s : g_doug_test; s.at[0] = x; s.at[1] = y; s.at[2] = z; s.yaw = static_cast<int>(p.get("yaw").asNumber(0));
    if (!o.s) { current_area(g_doug_test_area); s.area = g_doug_test_area; s.snake = doug_snake(); g_doug_test_at = static_cast<uint32_t>(p.get("tick").asNumber(0)); }
    doug_matrix(o); return doug_value();
}
