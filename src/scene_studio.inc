// ---- the cutscene editor's side of the mod ("studio.*" on the bridge); only in the editor's build (MGS2COOP_STUDIO) ----
// Never in a session, off until the bridge asks: plays a scene from its file with an own clock (any speed, pause, any frame).
//   Motion records hold only what changed, so a frame is reached by playing the motion up to it: forward from here, or from
//   the nearest kept copy of the tracks (one each kStKeep frames). Effect records (slot 6) say at +0x14 what they are: 1 a
//   thing with a life (+0x20 frames), 0 an order (fade, light, a named place). At a jump the things that do not live in that
//   frame go, the missing ones are made, and the last order of each kind before it is given again.
constexpr int kStKeep = 120;
struct StKeep { std::vector<unsigned char*> t; std::vector<unsigned char> d; };
struct Studio {
    bool on = false, pause = false, hold = false, failed = false; unsigned char* scene = nullptr; std::shared_ptr<StSdt> s;
    bool chain = false; int cur = -1, seek = -1, phase = 0, wait = 0, quiet = 0; double pos = 0; float speed = 1; bool place = false;
    std::set<const unsigned char*> made; std::map<unsigned char*, std::vector<unsigned char*>> alive; std::map<uint64_t, unsigned char*> ordered; std::vector<int> scan; size_t scan_n = 0; std::array<uint32_t, 4> fade = {1, 1, 1, 0xFFFF}; std::deque<std::array<uint32_t, 32>> fades; std::map<int, StKeep> keep; std::map<uint32_t, int> vis;
    std::map<std::pair<int, size_t>, std::array<float, 4>> auto_;   // the automatic place found for (cut, P2): offset, out
    std::string want, stage; uint64_t ticks = 0;
} g_studio;
bool studio_on() { return g_studio.on; }
void ce_scene_gone() { g_ce_scene = nullptr; g_ce = nullptr; g_studio.scene = nullptr; }   // a new scene's constructor: it can get the old one's address
bool studio_drives() { return g_studio.on && !at<uint32_t>(0x1540058) && g_studio.scene && g_studio.scene == at<unsigned char*>(0x16CB588) && g_studio.s && g_studio.cur >= 0; }
int st_frame_override() { return studio_drives() ? g_studio.cur : -1; }
std::string st_studio_name() { return studio_drives() ? g_studio.s->name : std::string(); }
int st_cut_of(int f) { const auto& c = g_studio.s->cut; f = std::clamp(f, 0, static_cast<int>(c.size()) - 1); while (f > 0 && !c[static_cast<size_t>(f)]) --f; return f; }
void st_each_track(unsigned char* ctx, const std::function<void(unsigned char*, size_t)>& fn) {
    const int n = std::clamp(cs_w<int>(ctx, 0x18), 0, 256);
    for (int i = 0; i < n; ++i) if (auto* t = cs_w<unsigned char*>(ctx, 0x18E0 + static_cast<size_t>(i) * 0x10 + 8); t && cs_w<int>(t, 0x14) == 3) fn(t, 0x20 + static_cast<size_t>(std::clamp(cs_w<int>(t, 0x1C), 0, 128)) * 32);
}
void st_keep(unsigned char* ctx, int f) {
    if (f % kStKeep || g_studio.keep.count(f)) return;
    StKeep k; st_each_track(ctx, [&](unsigned char* t, size_t n) { k.t.push_back(t); k.d.insert(k.d.end(), t + 0x20, t + 0x20 + n); });
    g_studio.keep[f] = std::move(k);
}
void st_stand_still(unsigned char*) {}
// Some effects (0x692A00) share one helper, [0x16ECAF0], which is made the child of each and goes with the first of them that ends: 0x6D8F20
// then reads address 0x7FB4 for the others. Here it is nobody's child: it stays until the area ends.
void st_effect(unsigned char* ctx, unsigned char* rec) {
    reinterpret_cast<CsRec*>(g_base + 0x94F3C0)[6](ctx, rec);
    auto* m = at<unsigned char*>(0x16ECAF0); if (!m) return;
    auto* h = cs_w<unsigned char*>(m, 0x40);
    if (!h || cs_w<unsigned char*>(h, 0x38) != m) return;
    cs_w<unsigned char*>(h, 0x38) = nullptr; cs_w<uint32_t>(h, 0x10) &= ~0x40u;
    cs_w<unsigned char*>(m, 0x40) = nullptr; cs_w<uint32_t>(m, 0x10) &= ~0x30u;
}
void st_thing(unsigned char* ctx, unsigned char* rec) {   // makes it; its life is counted by the scene's frames here, not by ticks
    if (g_studio.alive.count(rec)) return;
    if (cs_w<int>(ctx, 0x1C) > 480) return;
    const int n0 = cs_w<int>(ctx, 0x1C); st_effect(ctx, rec);
    auto& v = g_studio.alive[rec];
    for (int i = n0; i < cs_w<int>(ctx, 0x1C); ++i) if (auto* h = cs_w<unsigned char*>(ctx, 0x28E8 + static_cast<size_t>(i) * 0x10)) { cs_w<uint64_t>(h, 8) = reinterpret_cast<uint64_t>(&st_stand_still); v.push_back(h); }
}
void st_things_end(unsigned char* ctx, const std::function<bool(const StSdt::Fx&)>& keep) {
    bool any = false;
    for (auto& x : g_studio.s->things) {
        auto it = g_studio.alive.find(x.rec);
        if (it == g_studio.alive.end() || keep(x)) continue;
        for (auto* h : it->second) {
            reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8B30)(h); any = true;
            for (int i = 0; i < cs_w<int>(ctx, 0x1C); ++i) if (cs_w<unsigned char*>(ctx, 0x28E8 + static_cast<size_t>(i) * 0x10) == h) {   // out of the scene's list
                const int n = --cs_w<int>(ctx, 0x1C); std::memmove(ctx + 0x28E0 + static_cast<size_t>(i) * 0x10, ctx + 0x28E0 + static_cast<size_t>(i + 1) * 0x10, static_cast<size_t>(n - i) * 0x10); break;
            }
        }
        g_studio.alive.erase(it);
    }
    (void)any;
}
void st_fx_to(unsigned char* ctx, int f) {   // the effects as they are before frame f's own records
    st_things_end(ctx, [&](const StSdt::Fx& x) { return (x.start < f || (x.start == f && x.life >= 600)) && x.start + x.life > f; });   // a long one is not made anew: some own a part of a person's model
    for (auto& x : g_studio.s->things) { if (x.start >= f) break; if (x.start + x.life > f) st_thing(ctx, x.rec); }
    std::vector<std::pair<int, std::pair<uint64_t, unsigned char*>>> v;
    for (auto& [key, l] : g_studio.s->orders) {
        auto it = std::lower_bound(l.begin(), l.end(), f, [](const auto& a, int b) { return a.first < b; });
        if (it == l.begin()) continue;
        --it; if (auto o = g_studio.ordered.find(key); o != g_studio.ordered.end() && o->second == it->second) continue;
        v.push_back({it->first, {key, it->second}});
    }
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& x : v) { st_effect(ctx, x.second.second); g_studio.ordered[x.second.first] = x.second.second; }
}
// The screen's fades by the scene's frame, not by time: each new shade is given as a fade that is over at once.
void st_fade(unsigned char* ctx, int f) {
    Studio& S = g_studio; unsigned char* rec = nullptr; int at_ = 0;
    for (auto& x : S.s->fades) { if (x.first > f) break; rec = x.second; at_ = x.first; }
    if (!rec) return;
    const int len = std::max(static_cast<int>(st_u32(rec + 0x40) - st_u32(rec + 0x44)), 1); const float w = std::clamp(static_cast<float>(f - at_) / static_cast<float>(len), 0.0f, 1.0f);
    std::array<uint32_t, 4> c; for (int i = 0; i < 4; ++i) { const float a = static_cast<float>(st_u32(rec + 0x20 + i * 4)), b = static_cast<float>(st_u32(rec + 0x30 + i * 4)); c[static_cast<size_t>(i)] = static_cast<uint32_t>(std::lround(a + (b - a) * w)); }
    if (c == S.fade) return;
    S.fade = c; S.fades.emplace_back(); auto* q = reinterpret_cast<unsigned char*>(S.fades.back().data());
    if (S.fades.size() > 64) S.fades.pop_front();
    std::memcpy(q, rec, std::min<size_t>(st_u32(rec + 4), 128)); std::memcpy(q + 0x20, c.data(), 16); std::memcpy(q + 0x30, c.data(), 16);
    const uint32_t start = st_u32(q + 0x44) + 1; std::memcpy(q + 0x40, &start, 4);
    reinterpret_cast<CsRec*>(g_base + 0x94F3C0)[6](ctx, q);
}
void st_run(unsigned char* ctx, int f, bool show, bool motion_only) {   // one frame's records, as 0x1E0FA0 walks them
    auto* t = reinterpret_cast<CsRec*>(g_base + 0x94F3C0); Studio& S = g_studio;
    if (!motion_only) { std::memset(ctx + 0xC, 0, 8); st_things_end(ctx, [&](const StSdt::Fx& x) { return x.start <= f && x.start + x.life > f; }); }   // the end-of-frame mark and the camera list
    for (unsigned char* q = S.s->f[static_cast<size_t>(f)];; q += st_u32(q + 4)) {
        const uint32_t ty = st_u32(q), k = ty & 0xFFFF;
        if (k < 2 || k >= 8 || st_u32(q + 4) < 8) break;
        if (motion_only ? k != 7 : !show && !(ty >> 31)) continue;
        if (k == 2) {
            if (st_u32(q + 0x10) == 0) S.vis[st_u32(q + 0x14)] = static_cast<int>(st_u32(q + 0x18));
            else if (!S.made.insert(q).second) continue;
        }
        if ((k == 4 || k == 5) && !S.made.insert(q).second) continue;
        if (k == 6 && st_u32(q + 4) >= 0x24) {
            if (st_u32(q + 0x14) == 1) { st_thing(ctx, q); continue; }
            if (st_u32(q + 0x10) == 0x1000008) continue;   // st_fade
            S.ordered[static_cast<uint64_t>(st_u32(q + 0x10)) << 32 | st_u32(q + 0x20)] = q;
        }
        if (k == 6) st_effect(ctx, q); else t[k](ctx, q);
    }
    if (!motion_only) { cs_w<int>(ctx, 8) = 0; at<int>(0x94E098) = f; }
    st_keep(ctx, f);
}
void st_tracks_to(unsigned char* ctx, int f) {   // the tracks as they are after frame f
    auto it = g_studio.keep.upper_bound(f);
    if (it == g_studio.keep.begin()) return;
    --it;
    if (g_studio.cur > f || g_studio.cur < it->first) {
        size_t o = 0;
        for (auto* t : it->second.t) { const size_t n = 0x20 + static_cast<size_t>(std::clamp(cs_w<int>(t, 0x1C), 0, 128)) * 32; std::memcpy(t + 0x20, &it->second.d[o], n); o += n; }
        g_studio.cur = it->first;
    }
    for (int k = g_studio.cur + 1; k <= f; ++k) st_run(ctx, k, false, true);
    g_studio.cur = f;
}
void st_vis_to(int f) {   // who is shown in frame f
    for (auto& [id, v] : g_studio.s->vis) {
        int x = !v[0].second;   // no message yet: the other way from its first
        for (auto& e : v) { if (e.first > f) break; x = e.second; }
        if (auto it = g_studio.vis.find(id); it != g_studio.vis.end() && it->second == x) continue;
        g_studio.vis[id] = x; reinterpret_cast<void (*)(uint32_t, int)>(g_base + 0x1E5830)(id, x);
    }
}
void cs_delay(CsP2& p, bool cut); void cs_undelay(CsP2& p);
void st_passed(int f) {   // a frame that is run but not shown: P2's late motion needs it too
    for (auto& p : g_cs_p2s) { cs_delay(p, g_studio.s->cut[static_cast<size_t>(f)] != 0); cs_undelay(p); }
}
void st_seek_tick(unsigned char* ctx) {
    Studio& S = g_studio; const int T = std::clamp(S.seek, 0, static_cast<int>(S.s->f.size()) - 1), c = st_cut_of(T);
    if (S.phase == 0) {
        bool known = true;
        for (size_t i = 0; i < g_cs_p2s.size(); ++i) known = known && S.auto_.count({c, i});
        if (known) S.phase = 2;
        else { st_tracks_to(ctx, c > 0 ? c - 1 : 0); st_vis_to(c); st_fx_to(ctx, c); st_run(ctx, c, true, false); S.cur = c; S.phase = 1; S.wait = 3; S.quiet = 9; for (auto& p : g_cs_p2s) { p.d = CsDelay{}; } return; }
    }
    if (S.phase == 1) { if (--S.wait > 0) { S.hold = true; return; } S.hold = true; S.place = true; S.phase = 2; return; }   // the view follows the camera record a tick later: then P2 is placed
    // the frames before: P2's lateness as if the scene had been playing
    const int from = std::max(T - 200, 0);
    st_tracks_to(ctx, from);
    for (auto& p : g_cs_p2s) { p.d = CsDelay{}; p.last.clear(); p.left = 0; }
    st_passed(from);
    for (int f = from + 1; f < T; ++f) { st_run(ctx, f, false, true); S.cur = f; st_passed(f); }
    st_vis_to(T); st_fx_to(ctx, T); st_run(ctx, T, true, false);
    for (size_t i = 0; i < g_cs_p2s.size(); ++i) if (auto it = S.auto_.find({c, i}); it != S.auto_.end()) { std::memcpy(g_cs_p2s[i].off, it->second.data(), 12); g_cs_p2s[i].out = it->second[3] != 0; g_cs_p2s[i].ok = true; }
    S.cur = T; S.pos = T; S.seek = -1; S.phase = 0; S.quiet = 4; S.chain = false;
}
uint64_t g_st_stream = 0;   // the held stream's own update
void st_stream_still(unsigned char* st) {   // asked to end (+0x98, by a load: 0x7E0F0): it does that itself, and the load waits for it
    if (!cs_w<int>(st, 0x98)) return;
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x081F90)(st + 0x58);   // the sound's pause ends
    cs_w<uint64_t>(st, 8) = g_st_stream; reinterpret_cast<void (*)(unsigned char*)>(g_st_stream)(st);
}
SafetyHookInline g_scene_upd_hook;
void st_update(unsigned char* sc);
void hooked_scene_update(unsigned char* sc) { st_update(sc); if (studio_drives()) st_fade(sc + 0x58, g_studio.cur); }
void st_update(unsigned char* sc) {
    Studio& S = g_studio;
    if (!S.on) { g_scene_upd_hook.call<void>(sc); return; }
    if (at<uint32_t>(0x1540058)) return;   // on the way to another area: this scene is over
    if (sc != S.scene) {
        S.scene = sc; S.s = nullptr; S.failed = false; S.cur = -1; S.seek = -1; S.phase = 0; S.pos = 0; S.made.clear(); S.keep.clear(); S.vis.clear(); S.auto_.clear(); S.quiet = 0; S.alive.clear(); S.ordered.clear(); S.scan.clear(); S.place = false; S.fade = {1, 1, 1, 0xFFFF};
        const std::string n = st_live_name();
        S.s = st_open(n);
        logf("studio: scene %s: %s (%zu frames)", n.c_str(), S.s ? "read" : "its file could not be read: the game plays it", S.s ? S.s->f.size() : size_t{0});
        S.failed = !S.s;
        if (S.s) if (auto* st = reinterpret_cast<unsigned char* (*)(uint32_t)>(g_base + 0x7DDE0)(cs_w<uint32_t>(sc, 0x4A54))) {   // its sound and subtitles: the page plays them
            g_st_stream = cs_w<uint64_t>(st, 8); cs_w<uint64_t>(st, 8) = reinterpret_cast<uint64_t>(&st_stream_still);   // it stays (its end is the scene's end and the script's next step) but does nothing more
            reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x081FB0)(st + 0x58);   // sound that has begun: paused
        }
    }
    if (!S.s) { g_scene_upd_hook.call<void>(sc); return; }
    if (at<uint32_t>(0x17DBC7C) & 0x20) return;
    ++S.ticks;
    at<uint32_t>(0x17B4944) = cs_w<uint32_t>(sc, 0x4A44); at<uint32_t>(0x17DE420) = 0; at<uint32_t>(0x16CB5D0) = 0; at<uint32_t>(0x17DBC7C) &= ~8u; at<uint32_t>(0x16CB590) = 0;
    unsigned char* ctx = sc + 0x58; const int last = static_cast<int>(S.s->f.size()) - 1;
    S.hold = false; S.place = false;
    if (S.cur < 0) { st_run(ctx, 0, true, false); S.cur = 0; S.pos = 0; return; }
    if (S.seek < 0 && !S.pause && S.speed < 0) { S.pos = std::max(S.pos + S.speed, 0.0); if (static_cast<int>(S.pos) != S.cur) S.seek = static_cast<int>(S.pos); if (S.pos <= 0) S.pause = true; const double p = S.pos; if (S.seek >= 0) { st_seek_tick(ctx); if (S.seek < 0) S.pos = p; return; } }
    if (S.seek < 0 && S.scan_n < S.scan.size()) {   // where P2 goes in each shot, for the page: one look at each
        S.seek = S.scan[S.scan_n++]; S.phase = 0; S.chain = S.scan_n > 1;
    }
    if (S.seek >= 0) { st_seek_tick(ctx); return; }
    if (S.pause) { S.hold = true; return; }
    S.pos = std::min(S.pos + S.speed, static_cast<double>(last));
    int to = static_cast<int>(S.pos);
    if (to <= S.cur) { S.hold = true; if (S.cur >= last) S.pause = true; return; }
    for (int f = S.cur + 1; f < to; ++f) if (S.s->cut[static_cast<size_t>(f)]) { to = f; S.pos = f; break; }   // P2 is placed on the shot's first frame
    for (int f = S.cur + 1; f < to; ++f) { st_run(ctx, f, false, false); S.cur = f; st_passed(f); }
    st_run(ctx, to, true, false); S.cur = to;
}
void bgm_stop_before_load(); extern unsigned char* g_menu_drv; extern uint64_t g_menu_drv_frame; unsigned char* gcl_v0(); extern bool g_lobby_open, g_lobby_suppress;
bool stage_file_exists(const std::string& area); bool main_menu_idle();
// An area with the story at a given point: from the idle title menu, or from a scene / area the studio started.
std::string studio_go(const std::string& stage, const std::string& pack, const Value& vars) {
    if (g_ls_role) return "not in a co-op session";
    const bool title = main_menu_idle();
    if (!title && !g_studio.on) return "the title menu is not idle";
    auto* blk = state_block(); unsigned char* v0 = gcl_v0();
    if (!blk || !v0) return "the game is not ready";
    if (at<uint32_t>(0x1540058) || reinterpret_cast<int (*)()>(g_base + 0x06A5A0)()) return "a load is already on its way";
    if (stage.empty() || stage.size() > 15 || stage.find_first_of("/\\.") != std::string::npos || GetFileAttributesW((st_game_dir() + L"\\eu\\stage\\" + std::wstring(stage.begin(), stage.end())).c_str()) == INVALID_FILE_ATTRIBUTES) return "no such area";   // (w32b has its files but w32a's script)
    if (auto* sc = at<unsigned char*>(0x16CB588))   // who waits for the scene's end (the script: calls, the next part) hears nothing: the area goes
        for (auto* c = cs_w<unsigned char*>(sc, 0x38); c && readable(reinterpret_cast<uint64_t>(c), 0x60); c = cs_w<unsigned char*>(c, 0x48)) cs_w<uint64_t>(c, 0x50) = 0;
    g_studio = Studio{}; g_studio.on = true; g_studio.stage = stage;
    bgm_stop_before_load();
    std::memset(v0, 0, 0x1C00);
    for (auto& x : vars.items()) {
        const auto off = static_cast<uint32_t>(x.get("off").asNumber(0)); const auto val = static_cast<int32_t>(x.get("value").asNumber(0)); const auto n = static_cast<uint32_t>(x.get("size").asNumber(2));
        if (off + 4 <= 0x1C00 && n >= 1 && n <= 4) std::memcpy(v0 + off, &val, n);
    }
    std::memmove(blk + 0xC8, blk + 0xC4, 0xC);
    uint32_t cur; std::memcpy(&cur, blk + 0xBC, 4);
    std::memcpy(blk + 0xC4, &cur, 4); std::memcpy(blk + 0xD4, &cur, 4);
    reinterpret_cast<void (*)(uint32_t, const char*)>(g_base + 0x069D10)(cur, stage.c_str());
    reinterpret_cast<void (*)(const char*)>(g_base + 0x069B20)(pack.c_str());
    for (uint32_t f : {0x1Cu, 0x2Cu}) { size_t n = strnlen(reinterpret_cast<const char*>(blk + f), 15); std::memset(blk + f + n, 0, 16 - n); }
    reinterpret_cast<void (*)(uint32_t)>(g_base + 0x0A5BC0)(0x180720);
    at<uint32_t>(0x1540058) = 0x11;
    if (title) { reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8B30)(g_menu_drv); g_menu_drv_frame = 0; g_lobby_open = false; g_lobby_suppress = true; }
    logf("studio: %s with %s from %s", stage.c_str(), pack.c_str(), title ? "the title" : "the area before");
    return "";
}
Value st_vec(const float* f, int n = 3) { Value a = Value::array(); for (int i = 0; i < n; ++i) a.push(static_cast<double>(std::isfinite(f[i]) ? f[i] : 0.0f)); return a; }
void studio_register(coopbridge::Server& s) {
    s.Register("studio.open", [](const Value& p) {
        const std::string why = studio_go(p.get("stage").asString(""), p.get("pack").asString("r_plt0"), p.get("vars"));
        Value v = Value::object(); v.set("ok", why.empty()); v.set("why", why); return v;
    });
    s.Register("studio.play", [](const Value& p) {   // {speed, pause, frame, step}
        if (p.get("speed").isNumber()) g_studio.speed = std::clamp(static_cast<float>(p.get("speed").asNumber(1)), -16.0f, 16.0f);
        if (p.get("pause").isBool()) g_studio.pause = p.get("pause").asBool();
        if (studio_drives()) {
            if (p.get("frame").isNumber()) { const int f = static_cast<int>(p.get("frame").asNumber(0)); g_studio.seek = std::clamp(f, 0, static_cast<int>(g_studio.s->f.size()) - 1); g_studio.phase = 0; }
            if (p.get("step").isNumber()) { g_studio.pause = true; g_studio.seek = std::clamp(g_studio.cur + static_cast<int>(p.get("step").asNumber(0)), 0, static_cast<int>(g_studio.s->f.size()) - 1); g_studio.phase = 0; }
        }
        if (studio_drives() && p.get("scan").isBool()) {
            g_studio.scan.clear(); g_studio.scan_n = 0; g_studio.auto_.clear(); int last = -100;
            for (int i = 0; i < static_cast<int>(g_studio.s->f.size()); ++i) if (g_studio.s->cut[static_cast<size_t>(i)] && i - last >= 10) { g_studio.scan.push_back(i); last = i; }
            if (g_studio.scan.size() > 160) g_studio.scan.clear(); else g_studio.scan.push_back(0);
        }
        Value v = Value::object(); v.set("frame", static_cast<double>(g_studio.cur)); return v;
    });
    s.Register("studio.shots", [](const Value&) {   // the cuts, and where P2 goes by itself after each
        Value v = Value::object(), c = Value::array(), a = Value::array();
        if (studio_drives()) {
            for (size_t i = 0; i < g_studio.s->cut.size(); ++i) if (g_studio.s->cut[i]) c.push(static_cast<double>(i));
            for (auto& [k, x] : g_studio.auto_) { Value o = Value::object(); o.set("cut", static_cast<double>(k.first)); o.set("p2", static_cast<double>(k.second)); o.set("off", st_vec(x.data())); o.set("out", x[3] != 0); a.push(o); }
        }
        v.set("cuts", c); v.set("auto", a); return v;
    });
    s.Register("studio.path", [](const Value& p) {   // an actor's way through the scene: hips x y z, facing, ground, each `step` frames
        Value v = Value::object(), a = Value::array(); const int step = std::max(static_cast<int>(p.get("step").asNumber(5)), 1); const auto id = static_cast<uint32_t>(p.get("actor").asNumber(0));
        std::shared_ptr<StSdt> S = p.get("scene").isString() ? st_open(st_base(p.get("scene").str())) : g_studio.s;
        if (S) {
            StClip C; std::vector<float> x; const CsLeg L = p.get("snake").asBool(false) ? kLegSnake : kLegRaiden;
            for (int f = 0; f < static_cast<int>(S->f.size()); ++f) {
                for (unsigned char* q = S->f[static_cast<size_t>(f)];; q += st_u32(q + 4)) { const uint32_t k = st_u32(q) & 0xFFFF; if (k < 2 || st_u32(q + 4) < 8) break; if (k == 7) st_decode(q, id, C, x); }
                if (f % step) continue;
                const float* t = x.empty() ? nullptr : ce_first(C, x);
                if (!t) { a.push(Value(nullptr)); continue; }
                const CeBody b = ce_body(t); float o[5] = {b.x, b.y, b.z, b.yaw, t[1]};
                for (auto& s : C.tr) if (s.first == 0 && s.n >= 20) o[4] = ce_ground(t, L);
                a.push(st_vec(o, 5));
            }
        }
        v.set("step", static_cast<double>(step)); v.set("at", a); return v;
    });
    s.Register("studio.edits", [](const Value& p) {   // {scene, blocks}: P2's places in one scene from now on
        ce_read(); std::string err; const bool ok = ce_parse_scene(st_base(p.get("scene").asString("")), p.get("blocks"), err);
        Value v = Value::object(); v.set("ok", ok); v.set("why", err); return v;
    });
    s.Register("studio.state", [](const Value&) {
        extern bool g_lobby_open; Value v = Value::object(); char area[16] = {}; current_area(area);
        v.set("on", g_studio.on); v.set("area", std::string(area)); v.set("title", main_menu_idle()); v.set("loading", at<uint32_t>(0x1540058) != 0); v.set("live", at<void*>(0x16CB588) != nullptr);
        const bool d = studio_drives(); v.set("scene", d ? g_studio.s->name : std::string());
        if (!d) { v.set("failed", g_studio.failed); return v; }
        v.set("frame", static_cast<double>(g_studio.cur)); v.set("frames", static_cast<double>(g_studio.s->f.size())); v.set("speed", static_cast<double>(g_studio.speed)); v.set("pause", g_studio.pause); v.set("seeking", g_studio.seek >= 0 || g_studio.scan_n < g_studio.scan.size()); v.set("scan", static_cast<double>(g_studio.scan.size() - g_studio.scan_n)); v.set("ticks", static_cast<double>(g_studio.ticks));
        const float* m = &at<float>(0x1552320); Value cam = Value::object();
        cam.set("right", st_vec(m)); cam.set("up", st_vec(m + 4)); cam.set("fwd", st_vec(m + 8)); cam.set("eye", st_vec(m + 12)); cam.set("px", static_cast<double>(at<float>(0x15522A0 + 0xC0))); cam.set("py", static_cast<double>(at<float>(0x15522A0 + 0xD4))); cam.set("ox", static_cast<double>(at<float>(0x15522A0 + 0xE0))); cam.set("oy", static_cast<double>(at<float>(0x15522A0 + 0xE4)));
        v.set("cam", cam);
        auto place = [](unsigned char* a, Value& o) {   // the drawn hips and head, the way it faces and the ground under the feet
            auto* md = cs_w<unsigned char*>(a, cs_w<int32_t>(a, 0x35C) != 0 ? 0x310 : 0x310);
            if (!md || !readable(reinterpret_cast<uint64_t>(md) + 0x110, 0x100)) return;
            const float* h = &cs_w<float>(md, 0x110);   // joint 0's matrix: rows, then the place at 0x140
            o.set("hips", st_vec(h + 12)); o.set("yaw", static_cast<double>(std::atan2(h[8], h[10]) * 57.29578f));
            if (cs_w<int16_t>(md, 0x64) > 19) { const float *l = &cs_w<float>(md, 0x140 + 15 * 0x180), *r = &cs_w<float>(md, 0x140 + 19 * 0x180), *hd = &cs_w<float>(md, 0x140 + 12 * 0x180); o.set("feet", static_cast<double>(std::min(l[1], r[1]))); o.set("head", st_vec(hd)); }
        };
        Value ps = Value::array();
        const bool fresh = g_cs_scene && at<void*>(0x16CB588) == g_cs_scene;   // else the lists are still the last scene's
        if (fresh) for (auto& p : g_cs_p2s) {
            Value o = Value::object(); const uint32_t hero = cs_w<uint32_t>(p.a, 0x350);
            o.set("hero", static_cast<double>(hero)); o.set("hidden", cs_hidden(p.a)); o.set("heroHidden", cs_hidden(p.hero)); o.set("out", p.out); o.set("late", static_cast<double>(p.d.late)); o.set("off", st_vec(p.off));
            if (const float* r = cs_root(hero)) { const CeBody b = ce_body(r); const float x[5] = {b.x, b.y, b.z, b.yaw, ce_ground(r, cs_tanker() ? kLegSnake : kLegRaiden)}; o.set("heroNow", st_vec(x, 5)); }
            if (p.last.size() >= 16) { CsLeg L; if (!cs_legs(p.a, L)) L = cs_tanker() ? kLegSnake : kLegRaiden; const CeBody b = ce_body(p.last.data()); const float x[5] = {b.x, b.y, b.z, b.yaw, ce_ground(p.last.data(), L)}; o.set("now", st_vec(x, 5)); }
            place(p.a, o); Value hv = Value::object(); place(p.hero, hv); o.set("heroBody", hv);
            ps.push(o);
        }
        v.set("p2", ps);
        Value bs = Value::array();
        if (fresh) for (auto& b : g_cs_bodies) { Value o = Value::object(); o.set("id", static_cast<double>(b.id)); o.set("hidden", cs_hidden(b.a)); o.set("face", b.face); if (const float* r = cs_root(b.id)) o.set("root", st_vec(r)); place(b.a, o); bs.push(o); }
        v.set("people", bs);
        if (CsEdit* e = ce_now()) v.set("block", static_cast<double>(e->from));
        return v;
    });
    s.Register("studio.off", [](const Value&) { g_studio = Studio{}; return Value::object(); });
}
