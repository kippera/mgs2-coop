// ---- P2's places by hand in the cutscenes ------------------------------------------------------------------------
// A scene's P2 can have a place, a way to face, a delay or another motion by hand for a range of frames instead of cs_place's
// automatic one. Kept per stream file (p014_03_p02 ..): the table built into the mod (scene_edits.inc), or
// plugins/mgs2coop_scenes.json when it is there. Only a picture, as all of P2 in the scenes.
// The stream (.sdt) is chunks {type, size, time, -}: type 2 = one frame of records.
struct StSdt {
    std::string name; std::vector<unsigned char> mem; unsigned char* b = nullptr; size_t size = 0;
    std::vector<unsigned char*> f;            // each frame's first record
    std::vector<unsigned char> cut;           // the camera jumps in this frame
    struct Fx { int start, life; unsigned char* rec; };
    std::vector<std::pair<int, unsigned char*>> fades;   // the screen's colour: from +0x20, to +0x30, end +0x40, start +0x44
    std::vector<Fx> things; std::map<uint64_t, std::vector<std::pair<int, unsigned char*>>> orders;   // orders: by type and first value
    std::map<uint32_t, std::vector<std::pair<int, int>>> vis;   // show / hide messages: actor -> (frame, value)
};
std::wstring st_game_dir() { wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH); std::wstring d(exe); return d.substr(0, d.find_last_of(L"\\/")); }
uint32_t st_u32(const unsigned char* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
std::string st_base(std::string p) {   // "us/demo/_bp/p014_03_p02.sdt" -> "p014_03_p02"
    if (auto k = p.find_last_of("/\\"); k != std::string::npos) p = p.substr(k + 1);
    if (auto k = p.find('.'); k != std::string::npos) p = p.substr(0, k);
    for (auto& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return p;
}
std::shared_ptr<StSdt> st_open(const std::string& name) {
    std::vector<unsigned char> d;
    for (const char* dir : {"demo\\_bp", "demo2\\_bp", "demo", "demo2"}) {
        for (const std::string reg : {std::string(region_dir()), std::string("us")}) {
            const std::string rel = reg + "\\" + dir + "\\" + name + ".sdt";
            FILE* f = _wfopen((st_game_dir() + L"\\" + std::wstring(rel.begin(), rel.end())).c_str(), L"rb");
            if (!f) continue;
            _fseeki64(f, 0, SEEK_END); const auto n = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
            if (n > 0 && n < 400ll << 20) { d.resize(static_cast<size_t>(n)); if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear(); }
            std::fclose(f);
            if (!d.empty()) break;
        }
        if (!d.empty()) break;
    }
    if (d.empty()) return nullptr;
    auto S = std::make_shared<StSdt>(); S->name = name;
    size_t total = 0;   // the frames only (the sound is most of the file)
    for (size_t o = 0; o + 16 <= d.size();) { const uint32_t t = st_u32(&d[o]), s = st_u32(&d[o + 4]); if (s < 16 || o + s > d.size()) break; if (t == 2) total += (s + 15u) & ~15u; o += s; }
    S->mem.resize(total + 32); S->b = reinterpret_cast<unsigned char*>((reinterpret_cast<uintptr_t>(S->mem.data()) + 15) & ~static_cast<uintptr_t>(15)); S->size = total;
    float eye[3] = {}; bool have = false; size_t w = 0;
    for (size_t o = 0; o + 16 <= d.size();) {
        const uint32_t t = st_u32(&d[o]), s = st_u32(&d[o + 4]); if (s < 16 || o + s > d.size()) break;
        if (t == 2 && s > 24) {
            unsigned char* r = S->b + w; std::memcpy(r, &d[o + 16], s - 16); w += (s + 15u) & ~15u;
            const int fr = static_cast<int>(S->f.size()); S->f.push_back(r); S->cut.push_back(0);
            bool cam = false;
            for (unsigned char *q = r, *end = r + s - 16; q + 8 <= end;) {
                const uint32_t ty = st_u32(q), len = st_u32(q + 4), k = ty & 0xFFFF;
                if (k < 2 || len < 8 || q + len > end) break;
                if (k == 2 && len >= 0x1C && st_u32(q + 0x10) == 0) S->vis[st_u32(q + 0x14)].push_back({fr, static_cast<int>(st_u32(q + 0x18))});
                if (k == 6 && len >= 0x24) {
                    if (st_u32(q + 0x14) == 1) S->things.push_back({fr, static_cast<int>(st_u32(q + 0x20)), q});
                    else if (st_u32(q + 0x10) == 0x1000008 && len >= 0x48) S->fades.push_back({fr, q});
                    else S->orders[static_cast<uint64_t>(st_u32(q + 0x10)) << 32 | st_u32(q + 0x20)].push_back({fr, q});
                }
                if (k == 3 && len >= 0x40 && !cam) {
                    cam = true; float e[3]; std::memcpy(e, q + 0x20, 12);
                    if (!have || std::fabs(e[0] - eye[0]) + std::fabs(e[1] - eye[1]) + std::fabs(e[2] - eye[2]) > 400.0f) S->cut.back() = 1;
                    std::memcpy(eye, e, 12); have = true;
                }
                q += len;
            }
        }
        o += s;
    }
    if (S->f.empty()) return nullptr;
    S->cut[0] = 1;
    return S;
}
std::string st_live_name() {   // the live scene's stream file
    auto* sc = at<unsigned char*>(0x16CB588);
    if (!sc) return {};
    const char* s = reinterpret_cast<const char* (*)(uint32_t)>(g_base + 0x7DE20)(cs_w<uint32_t>(sc, 0x4A54));
    return s && readable(reinterpret_cast<uint64_t>(s), 4) ? st_base(s) : std::string();
}

// ---- a motion from another part of the film, for P2 --------------------------------------------------------------
struct StTrack { int first, n; };
struct StClip { std::vector<StTrack> tr; std::vector<std::vector<float>> f; bool round = false; };   // as CsFrame::v: root xyz-, turn (4 shorts), -, -, then 8 floats a joint
float st_half(uint16_t h) {
    const uint32_t s = static_cast<uint32_t>(h & 0x8000) << 16, e = h >> 10 & 31, m = h & 1023; float v;
    if (e == 0) { v = static_cast<float>(m) / 16777216.0f; return s ? -v : v; }
    const uint32_t b = s | (e == 31 ? 255u : e + 112u) << 23 | m << 13; std::memcpy(&v, &b, 4); return v;
}
void st_decode(const unsigned char* r, uint32_t actor, StClip& C, std::vector<float>& v) {   // one motion record (0x1F3170's reading of it) onto the tracks' last values
    const int n = static_cast<int>(st_u32(r + 0x10));
    for (int i = 0; i < n; ++i) {
        const unsigned char* e = r + 0x20 + i * 12;
        if (st_u32(e) != actor) continue;
        uint16_t fl, off; std::memcpy(&fl, e + 4, 2); std::memcpy(&off, e + 8, 2);
        const int first = e[6], cnt = e[7]; size_t at_ = 0; bool found = false;
        for (auto& t : C.tr) { if (t.first == first && t.n == cnt) { found = true; break; } at_ += 8 + static_cast<size_t>(t.n) * 8; }
        if (!found) { at_ = v.size(); C.tr.push_back({first, cnt}); v.resize(at_ + 8 + static_cast<size_t>(cnt) * 8, 0.0f); for (int j = 0; j < cnt; ++j) v[at_ + 8 + j * 8 + 3] = v[at_ + 8 + j * 8 + 7] = 1.0f; }
        const unsigned char* q = r + off;
        if (fl & 1) { std::memcpy(&v[at_], q, 16); q += 16; }
        if (fl & 2) { std::memcpy(&v[at_ + 4], q, 8); q += 8; }
        for (int j = 0; j < cnt;) {
            uint16_t m; std::memcpy(&m, q, 2); q += 2;
            float* o = &v[at_ + 8 + j * 8];
            const int rep = std::max(m & 0xFF, 1);   // the same values for this many joints; what is left out stays each joint's own
            for (int b = 0; b < 7; ++b) if (!(m >> (8 + b) & 1)) {
                uint16_t x; std::memcpy(&x, q, 2); q += 2; const float y = b < 4 ? static_cast<float>(static_cast<int16_t>(x)) / at<float>(0x73F530) : st_half(x) * 128.0f;
                for (int k = 0; k < rep && j + k < cnt; ++k) o[k * 8 + b] = y;
            }
            j += rep;
        }
    }
}
std::shared_ptr<StClip> st_clip(const StSdt& S, uint32_t actor, int from, int to) {
    auto C = std::make_shared<StClip>(); std::vector<float> v;
    to = std::clamp(to, 0, static_cast<int>(S.f.size()) - 1); from = std::clamp(from, 0, to);
    for (int f = 0; f <= to; ++f) {
        for (unsigned char* q = S.f[f];; q += st_u32(q + 4)) { const uint32_t k = st_u32(q) & 0xFFFF; if (k < 2 || st_u32(q + 4) < 8) break; if (k == 7) st_decode(q, actor, *C, v); }
        if (f >= from) C->f.push_back(v);
    }
    if (C->tr.empty() || C->f.empty()) return nullptr;
    for (auto& x : C->f) x.resize(v.size(), 0.0f);
    return C;
}

// A motion of the game itself ("mar:raiden", number n): assets/mar/us/raiden.mar. 'MARa', joints, count, the data's start, then {offset, 0,
// size, 0} each. One: +0xC frames, +0x10 the keys' start, +0x18 / +0x20 the end of all / of the turns (in shorts), +0x30 each joint's start.
// The hips: 3 halves, then {frames since the last (a byte), 3 halves the place / 128, 3 halves the slope}; a joint: {frames, the turn as
// 4 x 12 bits, once more}. go: the way a frame for the ones made on the spot. The joints are the cutscenes' first 21.
std::shared_ptr<StClip> st_mar(const std::string& name, uint32_t n, int from, int to, const float* go) {
    if (name.empty() || name.find_first_of("/\\.:") != std::string::npos) return nullptr;
    FILE* f = _wfopen((st_game_dir() + L"\\assets\\mar\\us\\" + std::wstring(name.begin(), name.end()) + L".mar").c_str(), L"rb");
    if (!f) return nullptr;
    std::vector<unsigned char> d; unsigned char b[65536]; for (size_t k; (k = std::fread(b, 1, sizeof b, f)) > 0;) d.insert(d.end(), b, b + k);
    std::fclose(f); d.resize(d.size() + 16);
    const size_t N = d.size() - 16; if (N < 32 || std::memcmp(d.data(), "MARa", 4) != 0) return nullptr;
    const uint32_t joints = st_u32(&d[4]); if (joints < 21 || joints > 64 || n >= st_u32(&d[8]) || 32 + 16ull * n > N) return nullptr;
    const size_t q = static_cast<size_t>(st_u32(&d[12])) + st_u32(&d[16 + 16 * n]); if (q + 0x30 + 4 * joints > N) return nullptr;
    const int frames = static_cast<int>(st_u32(&d[q + 0xC])); const size_t base = q + st_u32(&d[q + 0x10]), end = base + 2ull * st_u32(&d[q + 0x20]);
    if (frames < 1 || frames > 20000 || end > N || base + 6 > N) return nullptr;
    struct Key { int t; float v[4]; };
    std::vector<std::vector<Key>> K(22);
    auto half = [&](size_t o) { return st_half(static_cast<uint16_t>(d[o] | d[o + 1] << 8)); };
    K[21].push_back({0, {half(base), half(base + 2), half(base + 4), 0}});
    for (uint32_t j = 0; j < 22; ++j) {
        const bool hips = j == 21; size_t o = hips ? base + 6 : base + 2ull * st_u32(&d[q + 0x30 + 4 * j]); int t = 0;
        const size_t e = hips ? base + 2ull * st_u32(&d[q + 0x30]) : j + 1 < joints ? base + 2ull * st_u32(&d[q + 0x34 + 4 * j]) : end;
        for (; o + 13 <= std::min(e, N) && t < frames; o += 13) {
            Key k{}; k.t = t += d[o];
            if (hips) for (int i = 0; i < 3; ++i) k.v[i] = half(o + 1 + 2 * i);
            else { uint64_t v = 0; for (int i = 5; i >= 0; --i) v = v << 8 | d[o + 1 + i]; for (int i = 0; i < 4; ++i) { const int c = static_cast<int>(v >> 12 * i & 0xFFF); k.v[i] = static_cast<float>(c & 0x800 ? c - 4096 : c) / 2047.0f; } }
            K[j].push_back(k);
        }
        if (K[j].empty()) return nullptr;
    }
    auto C = std::make_shared<StClip>(); StTrack T{}; T.first = 0; T.n = 21; C->tr.push_back(T);
    to = std::clamp(to, 0, frames); from = std::clamp(from, 0, to); std::vector<size_t> at(22, 0);
    for (int t = 0; t <= to; ++t) {
        std::vector<float> v(8 + 21 * 8, 0.0f);
        for (size_t j = 0; j < 22; ++j) {
            auto& k = K[j]; while (at[j] + 1 < k.size() && k[at[j] + 1].t <= t) ++at[j];
            const Key &a = k[at[j]], &c = k[std::min(at[j] + 1, k.size() - 1)]; const float w = c.t > a.t ? std::clamp(static_cast<float>(t - a.t) / static_cast<float>(c.t - a.t), 0.0f, 1.0f) : 0.0f;
            if (j == 21) { for (int i = 0; i < 3; ++i) v[8 + 4 + i] = (a.v[i] + (c.v[i] - a.v[i]) * w) * 128.0f; continue; }
            const float s = a.v[0] * c.v[0] + a.v[1] * c.v[1] + a.v[2] * c.v[2] + a.v[3] * c.v[3] < 0 ? -w : w; float l = 0, *o = &v[8 + j * 8];
            for (int i = 0; i < 4; ++i) { o[i] = a.v[i] * (1.0f - w) + c.v[i] * s; l += o[i] * o[i]; }
            l = l > 1e-6f ? 1.0f / std::sqrt(l) : 1.0f; for (int i = 0; i < 4; ++i) o[i] *= l;
            o[7] = 1.0f;
        }
        v[0] = go[0] * static_cast<float>(t); v[2] = go[1] * static_cast<float>(t); v[3] = 1.0f;
        if (t >= from) C->f.push_back(std::move(v));
    }
    float most = 0; for (size_t j = 0; j < 21; ++j) { const float *a = &C->f.front()[8 + j * 8], *c = &C->f.back()[8 + j * 8]; most = std::max(most, 1.0f - std::fabs(a[0] * c[0] + a[1] * c[1] + a[2] * c[2] + a[3] * c[3])); }
    C->round = C->f.size() > 2 && most < 0.012f && std::fabs(C->f.front()[8 + 5] - C->f.back()[8 + 5]) < 40.0f;   // made to go round: the last pose is the first
    return C;
}

// ---- P2's places by hand -------------------------------------------------------------------------------------------
// mode: "follow" beside the hero by pos (the scene's axes); "path" the hero's way from the block's first frame on (base: where
// he is then), from pos beside him and turned by yaw; "stay" in place at pos (its y: the ground) facing yaw, going along with
// the motion's own steps when travel is on; "hide". end: the place at the block's end (glides there). delay: frames behind
// the hero (-1: the setting). fade: frames to blend in from the pose before. clip: another motion (its actor and frames; loop;
// speed), on P2's place.
enum { CE_AUTO, CE_FOLLOW, CE_PATH, CE_STAY, CE_HIDE };
struct CsEdit {
    int from = 0, to = 0, mode = CE_AUTO, delay = -1, fade = 0; uint32_t hero = 0; float pos[3] = {}, end[3] = {}, base[4] = {}, yaw = 0; bool glide = false, travel = false;
    std::string clip; uint32_t clip_actor = 0; int clip_from = 0, clip_to = 0; bool clip_loop = true; float clip_go[2] = {}; int clip_at = -1; float clip_speed = 1; std::shared_ptr<StClip> motion; bool tried = false;
};
std::map<std::string, std::vector<CsEdit>> g_cs_edits; bool g_cs_edits_read = false;
unsigned char* g_ce_scene = nullptr; std::string g_ce_name; std::vector<CsEdit>* g_ce = nullptr;   // the live scene's
bool ce_parse_scene(const std::string& name, const Value& list, std::string& err) {
    std::vector<CsEdit> v;
    for (auto& b : list.items()) {
        CsEdit e; const std::string m = b.get("mode").asString("follow");
        e.mode = m == "follow" ? CE_FOLLOW : m == "path" ? CE_PATH : m == "stay" ? CE_STAY : m == "hide" ? CE_HIDE : m == "auto" ? CE_AUTO : -1;
        if (e.mode < 0) { err = "no such mode: " + m; return false; }
        e.from = static_cast<int>(b.get("from").asNumber(0)); e.to = static_cast<int>(b.get("to").asNumber(0)); e.hero = static_cast<uint32_t>(b.get("hero").asNumber(0));
        if (e.to <= e.from) { err = "an empty block in " + name; return false; }
        e.delay = static_cast<int>(b.get("delay").asNumber(-1)); if (e.delay > 120) e.delay = 120;
        e.fade = std::clamp(static_cast<int>(b.get("fade").asNumber(0)), 0, 120); e.yaw = static_cast<float>(b.get("yaw").asNumber(0));
        auto vec = [&](const char* k, float* o) { const auto& x = b.get(k); if (!x.isArray() || x.items().size() != 3) return false; for (int i = 0; i < 3; ++i) o[i] = static_cast<float>(x.items()[i].asNumber(0)); return true; };
        vec("pos", e.pos); vec("base", e.base); e.base[3] = static_cast<float>(b.get("baseYaw").asNumber(0)); e.travel = b.get("travel").asBool(false); e.glide = vec("end", e.end);
        if (const auto& c = b.get("clip"); c.isObject()) {
            e.clip = st_base(c.get("scene").asString("")); e.clip_actor = static_cast<uint32_t>(c.get("actor").asNumber(0));
            e.clip_from = static_cast<int>(c.get("from").asNumber(0)); e.clip_to = static_cast<int>(c.get("to").asNumber(0));
            if (const auto& g = c.get("go"); g.isArray() && g.items().size() == 2) for (int i = 0; i < 2; ++i) e.clip_go[i] = static_cast<float>(g.items()[static_cast<size_t>(i)].asNumber(0));
            e.clip_loop = c.get("loop").asBool(true); e.clip_at = static_cast<int>(c.get("at").asNumber(-1)); e.clip_speed = static_cast<float>(c.get("speed").asNumber(1));
        }
        v.push_back(std::move(e));
    }
    std::sort(v.begin(), v.end(), [](const CsEdit& a, const CsEdit& b) { return a.from < b.from; });
    if (v.empty()) g_cs_edits.erase(name); else g_cs_edits[name] = std::move(v);
    g_ce_scene = nullptr;
    return true;
}
bool ce_parse(const std::string& text, std::string& err) {
    Value v;
    if (!coopbridge::json::parse(text, v, err)) return false;
    for (auto& [name, s] : v.get("scenes").members()) if (!ce_parse_scene(st_base(name), s.get("blocks"), err)) return false;
    return true;
}
const char kCsEditsBuiltIn[] =
#ifdef MGS2COOP_STUDIO
    "{\"version\":1,\"scenes\":{}}"   // the editor brings its own
#else
#include "scene_edits.inc"
#endif
;
void ce_read() {
    if (g_cs_edits_read) return;
    g_cs_edits_read = true;
    std::string err;
    if (!ce_parse(kCsEditsBuiltIn, err)) logf("sceneedits: the built-in table does not read: %s", err.c_str());
    const size_t own = g_cs_edits.size();
    if (FILE* f = _wfopen((st_game_dir() + L"\\plugins\\mgs2coop_scenes.json").c_str(), L"rb")) {
        std::string t; char buf[4096]; size_t n; while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) t.append(buf, n);
        std::fclose(f);
        if (!ce_parse(t, err)) logf("sceneedits: mgs2coop_scenes.json does not read: %s", err.c_str());
        else logf("sceneedits: mgs2coop_scenes.json read");
    }
    logf("sceneedits: %zu scene(s) built in, %zu with P2 placed by hand in all", own, g_cs_edits.size());
}
std::string st_studio_name(); int st_frame_override();   // the studio's frame, -1: the game plays the scene itself
int ce_frame() {
    if (const int f = st_frame_override(); f >= 0) return f;
    auto* sc = at<unsigned char*>(0x16CB588); auto* c = sc ? cs_w<unsigned char*>(sc, 0x4A58) : nullptr;
    return c ? cs_w<int32_t>(c, -8) / 5 : -1;
}
void ce_motion(CsEdit& e) {   // the block's own motion, once
    if (e.clip.empty() || e.tried) return;
    e.tried = true;
    if (e.clip.rfind("mar:", 0) == 0) e.motion = st_mar(e.clip.substr(4), e.clip_actor, e.clip_from, e.clip_to, e.clip_go);
    else if (auto S = st_open(e.clip)) e.motion = st_clip(*S, e.clip_actor, e.clip_from, e.clip_to);
    logf("sceneedits: motion %s, actor %X, frames %d..%d %s", e.clip.c_str(), e.clip_actor, e.clip_from, e.clip_to, e.motion ? "read" : "could not be read: the hero's own");
}
bool g_ce_other = false;   // ce_now: the block is for the other copy
CsEdit* ce_now(int* frame = nullptr, unsigned char* copy = nullptr) {   // the block for this frame of the live scene (and this copy of P2: a scene can hold the hero twice); none: automatic
    auto* sc = at<unsigned char*>(0x16CB588); g_ce_other = false;
    if (!sc) return nullptr;
    if (sc != g_ce_scene) {
        std::string n = st_studio_name(); if (n.empty()) n = st_live_name();
        if (n.empty()) return nullptr;   // its stream is not open yet
        ce_read(); g_ce_scene = sc; g_ce_name = n; auto it = g_cs_edits.find(g_ce_name); if (it == g_cs_edits.end() && n == "p010_01_p01n") it = g_cs_edits.find("p010_01_p01g");   /* the same scene in other clothes */ g_ce = it == g_cs_edits.end() ? nullptr : &it->second;
        if (g_ce) { for (auto& e : *g_ce) ce_motion(e); logf("sceneedits: %s: %zu block(s) for P2", g_ce_name.c_str(), g_ce->size()); }   // read as the scene starts, not in the middle of it
    }
    if (!g_ce) return nullptr;
    const int f = ce_frame(); if (frame) *frame = f;
    for (auto& e : *g_ce) if (f >= e.from && f < e.to) {
        if (e.hero && copy && e.mode != CE_HIDE && cs_w<uint32_t>(copy, 0x350) != e.hero)   // meant for the other copy, while that one is in the picture
            for (auto& p : g_cs_p2s) if (cs_w<uint32_t>(p.a, 0x350) == e.hero && !cs_hidden(p.hero)) { g_ce_other = true; return nullptr; }
        ce_motion(e);
        return e.mode == CE_AUTO ? nullptr : &e;
    }
    return nullptr;
}
// Where a body is: the hips' place and the way they face (degrees, 0 = +z, 90 = +x). A track's root is the ground under the
// person or the hips themselves, scene by scene; its first joint has the rest.
struct CeBody { float x, y, z, yaw; };
float ce_turn(float d) { d = std::fmod(d, 360.0f); return d > 180.0f ? d - 360.0f : d < -180.0f ? d + 360.0f : d; }
float ce_joint_yaw(const float* q) { return std::atan2(2 * (q[0] * q[2] + q[3] * q[1]), 1 - 2 * (q[0] * q[0] + q[1] * q[1])) * 57.29578f; }
void ce_rot(float yaw, float x, float z, float& ox, float& oz) { const float c = std::cos(yaw * 0.017453293f), s = std::sin(yaw * 0.017453293f); ox = x * c + z * s; oz = -x * s + z * c; }
CeBody ce_body(const float* o) {   // o: a track from +0x20 on
    const float t = static_cast<float>(reinterpret_cast<const int16_t*>(o + 4)[1]) * 360.0f / 4096.0f; float x, z; ce_rot(t, o[8 + 4], o[8 + 6], x, z);
    return {o[0] + x, o[1] + o[8 + 5], o[2] + z, ce_turn(t + ce_joint_yaw(o + 8))};
}
void ce_put(float* o, float x, float z, float yaw) {   // the hips there, facing there
    const float t = yaw - ce_joint_yaw(o + 8); float dx, dz; ce_rot(t, o[8 + 4], o[8 + 6], dx, dz);
    o[0] = x - dx; o[2] = z - dz; reinterpret_cast<int16_t*>(o + 4)[1] = static_cast<int16_t>(std::lround(ce_turn(t) * 4096.0f / 360.0f));
}
float ce_ground(const float* o, const CsLeg& L) { const float s = cs_sole(o + 8, L); return o[1] + o[8 + 5] + (std::isfinite(s) ? std::clamp(s, -1700.0f, 0.0f) : -1050.0f); }   // the lowest sole's height
const float* ce_first(const StClip& M, const std::vector<float>& f) { size_t off = 0; for (auto& t : M.tr) { if (t.first == 0) return &f[off]; off += 8 + static_cast<size_t>(t.n) * 8; } return nullptr; }
// P2's tracks hold the delayed motion of the hero (cs_delay); this puts the block's motion and place in.
void ce_apply(const CsEdit& e, int frame, CsP2& p, std::vector<std::pair<unsigned char*, int>>& tr, const float* hero_now) {
    float* o = reinterpret_cast<float*>(tr[0].first + 0x20);
    CeBody ref = {e.base[0], e.base[1], e.base[2], e.base[3]}, hero = ce_body(o); float way[2] = {}, rise = 0; const bool clip = e.motion && ce_first(*e.motion, e.motion->f[0]);
    if (clip) {
        const auto& M = *e.motion; const int n = static_cast<int>(M.f.size());
        hero = ce_body(hero_now);
        float t = static_cast<float>(std::max(frame - (e.clip_at >= 0 ? e.clip_at : e.from), 0)) * e.clip_speed, rounds = 0;
        const int join = e.clip_loop && !M.round ? std::min(18, n / 4) : 0, period = n - (M.round && e.clip_loop ? 1 : join);   // a round starts blended out of the end of the one before
        if (e.clip_loop && period > 1) { rounds = std::floor(t / static_cast<float>(period)); t -= rounds * static_cast<float>(period); }
        t = std::clamp(t, 0.0f, static_cast<float>(n - 1));
        const int i0 = static_cast<int>(t), i1 = std::min(i0 + 1, n - 1); const float w = t - static_cast<float>(i0);
        const auto &A = M.f[static_cast<size_t>(i0)], &B = M.f[static_cast<size_t>(i1)];
        const float *a0 = ce_first(M, A), *f0 = ce_first(M, M.f[0]), *f1 = ce_first(M, M.f.back());
        ref = ce_body(f0); const CeBody last = ce_body(e.clip_loop && period > 1 ? ce_first(M, M.f[static_cast<size_t>(period)]) : f1);
        const std::vector<float>* tail = rounds > 0 && t < static_cast<float>(join) ? &M.f[static_cast<size_t>(std::min(period + i0, n - 1))] : nullptr; float tw = join ? t / static_cast<float>(join) : 1.0f; tw = tw * tw * (3 - 2 * tw);
        way[0] = (last.x - ref.x) * rounds; way[1] = (last.z - ref.z) * rounds;
        std::memcpy(o, a0, 32); rise = a0[1] - f0[1];
        for (auto& t2 : tr) {
            float* j = reinterpret_cast<float*>(t2.first + 0x40); const int first = cs_w<int>(t2.first, 0x18);
            for (int k = 0; k < t2.second; ++k, j += 8) {
                size_t off = 0; int in = -1; const int joint = first + k;
                for (auto& s : M.tr) { if (joint >= s.first && joint < s.first + s.n) { in = joint - s.first; break; } off += 8 + static_cast<size_t>(s.n) * 8; }
                if (in < 0 || (joint >= 22 && joint <= 25) || (joint >= 34 && joint <= 37) || (joint >= 42 && joint <= 44)) { if (joint > 20) { std::memset(j, 0, 32); j[3] = j[7] = 1.0f; } continue; }   // P2's face rests
                const float *a = &A[off + 8 + static_cast<size_t>(in) * 8], *b = &B[off + 8 + static_cast<size_t>(in) * 8];
                const float sg = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0 ? -w : w; float l = 0;
                for (int m = 0; m < 4; ++m) { j[m] = a[m] * (1.0f - w) + b[m] * sg; l += j[m] * j[m]; }
                if (l > 1e-6f) { l = 1.0f / std::sqrt(l); for (int m = 0; m < 4; ++m) j[m] *= l; }
                for (int m = 4; m < 8; ++m) j[m] = a[m] + (b[m] - a[m]) * w;
                if (tail) {
                    const float* c = &(*tail)[off + 8 + static_cast<size_t>(in) * 8]; const float s2 = c[0] * j[0] + c[1] * j[1] + c[2] * j[2] + c[3] * j[3] < 0 ? -1.0f : 1.0f; l = 0;
                    for (int m = 0; m < 4; ++m) { j[m] = c[m] * s2 * (1.0f - tw) + j[m] * tw; l += j[m] * j[m]; }
                    if (l > 1e-6f) { l = 1.0f / std::sqrt(l); for (int m = 0; m < 4; ++m) j[m] *= l; }
                    for (int m = 4; m < 7; ++m) if (joint || m == 5) j[m] = c[m] + (j[m] - c[m]) * tw;   // (the hips' place along the ground goes on by itself)
                }
            }
        }
    }
    const CeBody b = ce_body(o);   // the motion's own place now
    const float fl = cs_float(p.a, tr[0].first), g = e.glide ? std::clamp(static_cast<float>(frame - e.from) / static_cast<float>(std::max(e.to - 1 - e.from, 1)), 0.0f, 1.0f) : 0.0f;
    float at_[3]; for (int i = 0; i < 3; ++i) at_[i] = e.pos[i] + (e.glide ? (e.end[i] - e.pos[i]) * g : 0.0f);
    float x = 0, z = 0;
    if (e.mode == CE_FOLLOW) {
        ce_put(o, hero.x + at_[0], hero.z + at_[2], clip ? hero.yaw + e.yaw + ce_turn(b.yaw - ref.yaw) : b.yaw + e.yaw);
        o[1] = hero_now[1] + rise + at_[1] - fl; return;
    }
    if (e.mode == CE_PATH && !clip) {
        ce_rot(e.yaw, b.x - ref.x, b.z - ref.z, x, z);
        ce_put(o, ref.x + x + at_[0], ref.z + z + at_[2], b.yaw + e.yaw);
        o[1] = hero_now[1] + at_[1] - fl; return;
    }
    const float face = e.mode == CE_PATH ? e.base[3] + e.yaw : e.yaw;
    if (e.travel) ce_rot(face - ref.yaw, b.x + way[0] - ref.x, b.z + way[1] - ref.z, x, z);
    if (e.mode == CE_PATH) { x += e.base[0]; z += e.base[2]; }
    ce_put(o, at_[0] + x, at_[2] + z, face + ce_turn(b.yaw - ref.yaw));
    if (e.mode == CE_PATH) { o[1] = hero_now[1] + rise + at_[1] - fl; return; }
    CsLeg L; if (!cs_legs(p.a, L)) L = cs_tanker() ? kLegSnake : kLegRaiden;
    o[1] += at_[1] - ce_ground(o, L);   // the feet on the ground
}
// From one block to the next inside a shot: the pose before, blended out over the block's fade frames.
void ce_blend(const CsEdit* e, CsP2& p, std::vector<std::pair<unsigned char*, int>>& tr, bool cut, bool still) {
    const int id = e ? e->from : -1; size_t n = 0; for (auto& t : tr) n += 8 + t.second * 8u;
    if (id != p.block) { const int f = e && e->fade > 0 ? e->fade : p.fade; p.fade = e ? e->fade : 0; p.block = id; if (!cut && f > 0 && p.last.size() == n) { p.before = p.last; p.left = p.span = f; } else p.left = 0; }
    if (cut) p.left = 0;
    if (p.left > 0 && p.before.size() == n) {
        const float x = 1.0f - static_cast<float>(p.left) / static_cast<float>(p.span + 1), w = x * x * (3 - 2 * x); n = 0;
        for (auto& t : tr) {
            float* o = reinterpret_cast<float*>(t.first + 0x20); const float* a = &p.before[n];
            for (int k = 0; k < 3; ++k) o[k] = a[k] + (o[k] - a[k]) * w;
            auto* ot = reinterpret_cast<int16_t*>(o + 4); const auto* at4 = reinterpret_cast<const int16_t*>(a + 4);
            for (int k = 0; k < 3; ++k) { int d = (ot[k] - at4[k]) % 4096; if (d > 2048) d -= 4096; if (d < -2048) d += 4096; ot[k] = static_cast<int16_t>(at4[k] + std::lround(static_cast<float>(d) * w)); }
            for (int k = 0; k < t.second; ++k) {
                float* c = o + 8 + k * 8; const float* b = a + 8 + k * 8; const float sg = c[0] * b[0] + c[1] * b[1] + c[2] * b[2] + c[3] * b[3] < 0 ? -1.0f : 1.0f; float l = 0;
                for (int m = 0; m < 4; ++m) { c[m] = b[m] * (1.0f - w) + c[m] * sg * w; l += c[m] * c[m]; }
                if (l > 1e-6f) { l = 1.0f / std::sqrt(l); for (int m = 0; m < 4; ++m) c[m] *= l; }
                for (int m = 4; m < 7; ++m) c[m] = b[m] + (c[m] - b[m]) * w;
            }
            n += 8 + t.second * 8u;
        }
        if (!still) --p.left;
    }
    p.last.resize(n = [&] { size_t s = 0; for (auto& t : tr) s += 8 + t.second * 8u; return s; }()); n = 0;
    for (auto& t : tr) { std::memcpy(&p.last[n], t.first + 0x20, (8 + t.second * 8u) * 4); n += 8 + t.second * 8u; }
}

#ifdef MGS2COOP_STUDIO
#include "scene_studio.inc"
#else   // the editor's part is only in the editor's own build
struct { bool hold = false, place = false, chain = false; int quiet = 0, cur = -1; std::map<std::pair<int, size_t>, std::array<float, 4>> auto_; } g_studio;
bool studio_on() { return false; }
bool studio_drives() { return false; }
int st_frame_override() { return -1; }
std::string st_studio_name() { return {}; }
int st_cut_of(int) { return 0; }
void ce_scene_gone() { g_ce_scene = nullptr; g_ce = nullptr; }   // a new scene's constructor: it can get the old one's address
#endif
