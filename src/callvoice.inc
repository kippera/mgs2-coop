// ---- CALLS WITH LINES OF OUR OWN CHOICE ----
// A forced call (see "the silent call": g_cp) whose script is a list of lines here: who speaks, the words shown, and the pieces of the game's own
// recordings that make them up. The recordings are read from this copy's own installed game (us/vox/<name>.sdt) and never kept in the mod:
// chunks {type, size, time (1/300 s), used}: 0x40001 the sound (a head "AMWX", then xWMA packets), 5 the speaker's face: which track, how many joints,
// and for each joint the parts of its turn and place that changed.
// When a line starts, ends or is passed over is simulation (ticks). The sound and the face are only shown: each copy makes them itself, and a copy
// that cannot read or decode the recordings shows the words alone.
#include "extras_calls.h"
#include "extras_sound.h"
struct CvPart { const char* file; float from, to; int bark; };   // from a recording, from .. to in seconds; no file: the bark in this pitch (0..3, 4: as it is), or nothing for "to" seconds
struct CvLine { int side; const char* text; float gap; int n; CvPart part[3]; };   // side 0: left (the caller), 1: right (the player)
constexpr CvLine kCvTanker[] = {
    {0, "Snake, wait! Don't move!", 0.30f, 1, {{"vc003201", 0.06f, 2.20f, -1}}},
    {1, "What?", 0.35f, 1, {{"vc003202", 0.06f, 0.60f, -1}}},
    {0, "Hey, Snake, you found Doug!", 0.35f, 2, {{"vc009401", 0.06f, 1.43f, -1}, {nullptr, 0, 0, 0}}},
    {1, "Doug..? Who is he?", 0.35f, 3, {{nullptr, 0, 0, 1}, {nullptr, 0, 0.12f, -1}, {"vc080101", 11.08f, 11.80f, -1}}},
    {0, "Nothing, it's nothing...", 0.45f, 1, {{"vc012501", 2.56f, 3.90f, -1}}},
    {1, "...okay. If you say so.", 0.40f, 1, {{"vc022801", 19.94f, 21.80f, -1}}},
    {0, "Don't leave it behind.\nThree more and we're done.", 0.35f, 3, {{"vc017202", 4.40f, 5.75f, -1}, {nullptr, 0, 0.30f, -1}, {"vc010803", 1.45f, 2.68f, -1}}},
    {1, "Got it.", 0.60f, 1, {{"vc050302", 42.86f, 43.42f, -1}}},
};
constexpr CvLine kCvPlant[] = {
    {0, "Raiden, I see you found Doug.", 0.35f, 2, {{"vc265241", 0.06f, 1.36f, -1}, {nullptr, 0, 0, 2}}},
    {1, "Doug..? Who is it?", 0.40f, 3, {{nullptr, 0, 0, 3}, {nullptr, 0, 0.12f, -1}, {"vc113601", 34.44f, 35.29f, -1}}},
    {0, "He's not one of ours.", 0.40f, 1, {{"vc113631", 2.58f, 4.00f, -1}}},
    {1, "Colonel, what are you not telling me?", 0.40f, 1, {{"vc113631", 13.02f, 15.35f, -1}}},
    {0, "Raiden, forget about that guy.", 0.40f, 1, {{"vc265261", 0.06f, 1.95f, -1}}},
    {1, "Is that everything you know --\nor everything I need to know?", 0.45f, 1, {{"vc113631", 19.68f, 23.60f, -1}}},
    {0, "Exactly...", 0.60f, 1, {{"vc265361", 18.98f, 19.82f, -1}}},
    {0, "There's more -- Sweep the area.", 0.40f, 3, {{"vc115101", 86.86f, 87.90f, -1}, {nullptr, 0, 0.10f, -1}, {"vc263161", 3.52f, 4.72f, -1}}},
    {1, "...Understood.", 0.60f, 1, {{"vc113631", 51.88f, 52.88f, -1}}},
};
constexpr CvLine kCvOwn[] = {   // the third: only the bark, and nothing to say to it (the text is UTF-8; the game's font has the kana in every language)
    {0, "Woof! Woof!", 1.10f, 1, {{nullptr, 0, 0, 4}}},
    {1, "...?", 1.30f, 0, {}},
    {0, "Woof! Woof!", 0.25f, 1, {{nullptr, 0, 0, 4}}},
    {0, "Woof! Woof! シミュレーション", 0.90f, 3, {{nullptr, 0, 0, 4}, {nullptr, 0, 0.10f, -1}, {nullptr, 0, 0, 4}}},
    {1, "......", 1.80f, 0, {}},
    {0, "Woof! Woof!", 0.80f, 1, {{nullptr, 0, 0, 4}}},
};
struct CvCall { const char* name; uint32_t freq, id; uint32_t who[2]; const CvLine* line; int n; };
constexpr CvCall kCvCall[3] = {{"the Tanker's", 14112, 17433158, {0x4AB569, 0x28DCE6}, kCvTanker, static_cast<int>(std::size(kCvTanker))},
                               {"the Plant's", 14085, 17847105, {0x64B3F4, 0x9B1527}, kCvPlant, static_cast<int>(std::size(kCvPlant))},
                               {"his own", 14009, kCpCall, {1, 0x9B1527}, kCvOwn, static_cast<int>(std::size(kCvOwn))}};
constexpr int kCvLead = 16;   // ticks from a line's start (the words) to its first sound: a recording starts a packet or two early, unheard
constexpr float kCvBark = static_cast<float>(dougdata::kPitched) / 22050.0f;
float cv_len(const CvPart& p) { return p.file ? p.to - p.from : p.bark >= 0 ? kCvBark : p.to; }
int cv_ticks(const CvLine& l) { float s = l.gap; for (int i = 0; i < l.n; ++i) s += cv_len(l.part[i]); return kCvLead + static_cast<int>(s * 60.0f + 0.5f); }

// ---- the recordings ----
struct CvKey { float at; int ease; std::array<float, 32 * 8> j; };   // a pose of the face: turn (4), place (3), 1
struct CvClip {
    std::vector<unsigned char> data; std::vector<UINT32> seek; WAVEFORMATEX fmt{}; float skip = 0, len = 0;   // the packets, how much of them comes before the piece
    std::vector<CvKey> face[2];                                                                             // the speaker's tracks: the face, the head and shoulders
};
std::vector<unsigned char> cv_read(const char* name) {
    std::vector<unsigned char> d;
    for (const std::string reg : {std::string("us"), std::string(region_dir())}) {
        const std::string rel = reg + "\\vox\\" + name + ".sdt";
        FILE* f = _wfopen((st_game_dir() + L"\\" + std::wstring(rel.begin(), rel.end())).c_str(), L"rb");
        if (!f) continue;
        _fseeki64(f, 0, SEEK_END); const auto n = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
        if (n > 0 && n < 64ll << 20) { d.resize(static_cast<size_t>(n)); if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear(); }
        std::fclose(f);
        if (!d.empty()) break;
    }
    return d;
}
float cv_half(uint16_t v) {
    uint32_t e = v & 0x7C00u, m = v & 0x3FFu, r = static_cast<uint32_t>(v & 0x8000u) << 16;
    if (e) e = (e + 0x1DC00u) << 13;   // as the game does it (0x67E8EB)
    r |= e | m << 13; float f; std::memcpy(&f, &r, 4); return f;
}
bool cv_clip(CvClip& c, const std::vector<unsigned char>& d, uint32_t who, float from, float to) {
    std::array<float, 32 * 8> st[2]; for (auto& s : st) for (int j = 0; j < 32; ++j) for (int k = 0; k < 8; ++k) s[j * 8 + k] = k == 3 || k == 7 ? 1.0f : 0.0f;
    float scale; std::memcpy(&scale, g_base + 0x76B7A4, 4);
    std::vector<unsigned char> all; std::vector<UINT32> cum; bool head = false;
    for (size_t o = 0; o + 16 <= d.size();) {
        const uint32_t t = st_u32(&d[o]), s = st_u32(&d[o + 4]), tm = st_u32(&d[o + 8]), used = st_u32(&d[o + 12]);
        if (s < 16 || o + s > d.size()) break;
        const unsigned char* p = &d[o + 16]; const size_t n = s - 16;
        if (t == 0x40001 && !head) {
            if (n < 0x36 || std::memcmp(p, "AMWX", 4)) return false;
            std::memcpy(&c.fmt, p + 0x20, 18); const uint32_t k = st_u32(p + 0x32); if (k > 100000 || 0x36 + 4ull * k > n || !c.fmt.nBlockAlign || !c.fmt.nSamplesPerSec || !c.fmt.nChannels) return false;
            cum.resize(k); std::memcpy(cum.data(), p + 0x36, 4ull * k); c.fmt.cbSize = 0; head = true;
        } else if (t == 0x40001) all.insert(all.end(), p, p + std::min<size_t>(used, n));
        else if (t == 5 && n >= 0x20 && (st_u32(p) & 0xFFFF) == 0x1000 && scale > 1.0f) {
            const uint32_t cnt = st_u32(p + 12); const size_t base = 16 + 12ull * cnt;
            for (uint32_t i = 0; i < cnt && base <= n; ++i) {
                const unsigned char* e = p + 16 + 12 * i; const uint32_t h = st_u32(e); const int tr = h == who ? 0 : h == who + 1 ? 1 : -1; const int joints = e[7];
                if (tr < 0 || joints > 32) continue;
                size_t q = base + (e[8] | e[9] << 8); auto u16 = [&](size_t at) { return at + 2 <= n ? static_cast<uint16_t>(p[at] | p[at + 1] << 8) : uint16_t{0}; };
                uint16_t ctl = u16(q); int run = ctl & 0xFF; auto& S = st[tr];
                for (int j = 0; j < joints; ++j) {
                    size_t r = q + 2;
                    for (int k = 0; k < 7; ++k) if (!(ctl >> (8 + k) & 1)) { const uint16_t v = u16(r); r += 2; S[j * 8 + k] = k < 4 ? static_cast<float>(static_cast<int16_t>(v)) / scale : cv_half(v); }
                    if (--run <= 0) { q = r; ctl = u16(q); run = ctl & 0xFF; }   // else: the same again for the next joint
                }
                const float at = static_cast<float>(tm) / 300.0f;
                if (at > from - 0.25f && at < to + 0.05f) c.face[tr].push_back({at - from, std::max<int>(1, e[10] | e[11] << 8), S});
            }
        }
        o += s;
    }
    if (!head || cum.empty()) return false;
    const size_t packets = std::min(cum.size(), all.size() / c.fmt.nBlockAlign); const float rate = static_cast<float>(c.fmt.nSamplesPerSec) * 2.0f * c.fmt.nChannels;
    size_t a = 0, b = 0; while (a < packets && static_cast<float>(cum[a]) / rate <= from) ++a;
    while (b < packets && static_cast<float>(cum[b]) / rate < to) ++b;
    if (a) --a;   // one packet more in front: the decoder's first block has nothing before it
    b = std::min(b + 2, packets); if (a >= b) return false;
    const uint32_t before = a ? cum[a - 1] : 0;
    c.skip = from - static_cast<float>(before) / rate; c.len = to - from;
    c.data.assign(all.begin() + static_cast<ptrdiff_t>(a * c.fmt.nBlockAlign), all.begin() + static_cast<ptrdiff_t>(b * c.fmt.nBlockAlign));
    for (size_t i = a; i < b; ++i) c.seek.push_back(cum[i] - before);
    return true;
}

// ---- the sound: a thread of its own, from the ring to the end of the call ----
struct CvSound {
    int call = 0; std::vector<std::array<CvClip, 3>> clip; std::atomic<int> state{0};   // 1: read, 2: with sound, -1: nothing could be read
    std::atomic<int> want{-1}; std::atomic<bool> quit{false};                            // want: line * 4 + part, set at the tick its lead begins
    std::atomic<int> played{0}, bad{0};
};
std::shared_ptr<CvSound> g_cvs; std::string g_cvs_why = "not used";
float g_cv_volume = 0.21f;   // as loud as the same voices in the game's own calls (measured: 13.5 dB below the recordings)
void cv_thread(std::shared_ptr<CvSound> S) {
    const CvCall& C = kCvCall[S->call]; int got = 0, need = 0;
    std::vector<std::array<CvClip, 3>> clip(static_cast<size_t>(C.n));
    { std::map<std::string, std::vector<unsigned char>> files;
      for (int l = 0; l < C.n; ++l) for (int i = 0; i < C.line[l].n; ++i) if (const CvPart& p = C.line[l].part[i]; p.file) {
          auto [it, fresh] = files.try_emplace(p.file); if (fresh) it->second = cv_read(p.file);
          ++need; if (cv_clip(clip[l][i], it->second, C.who[C.line[l].side], p.from, p.to)) ++got; else { clip[l][i] = CvClip{}; S->bad = l * 4 + i + 1; }
      } }
    S->clip = std::move(clip); S->state = got || !need ? 1 : -1;
    logf("extras: the call's recordings: %d of %d read", got, need);
    const HRESULT ci = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    using Create = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
    HMODULE m = GetModuleHandleW(L"XAudio2_9.dll"); if (!m) m = LoadLibraryW(L"XAudio2_9.dll");
    auto create = m ? reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(m, "XAudio2Create"))) : nullptr;
    IXAudio2* x = nullptr; IXAudio2MasteringVoice* out = nullptr;
    struct Voice { IXAudio2SourceVoice* v = nullptr; float skip = 0, len = 0; uint32_t rate = 1; int st = 0; }; std::vector<Voice> V(static_cast<size_t>(C.n) * 4);
    if (create && SUCCEEDED(create(&x, 0, XAUDIO2_DEFAULT_PROCESSOR)) && SUCCEEDED(x->CreateMasteringVoice(&out))) {
        for (int l = 0; l < C.n; ++l) for (int i = 0; i < C.line[l].n; ++i) {
            Voice& v = V[l * 4 + i]; const CvPart& p = C.line[l].part[i]; XAUDIO2_BUFFER b{}; b.Flags = XAUDIO2_END_OF_STREAM; HRESULT hr = E_FAIL;
            if (p.file) {
                CvClip& c = S->clip[l][i]; if (c.data.empty()) continue;
                b.AudioBytes = static_cast<UINT32>(c.data.size()); b.pAudioData = c.data.data(); const XAUDIO2_BUFFER_WMA w{c.seek.data(), static_cast<UINT32>(c.seek.size())};
                if (SUCCEEDED(hr = x->CreateSourceVoice(&v.v, &c.fmt))) { v.v->SetVolume(0.0f); hr = v.v->SubmitSourceBuffer(&b, &w); }
                v.skip = c.skip; v.len = c.len; v.rate = c.fmt.nSamplesPerSec;
            } else if (p.bark >= 0) {
                WAVEFORMATEX f{WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0}; b.AudioBytes = sizeof dougdata::kBarkPitched[0]; b.pAudioData = p.bark < 4 ? reinterpret_cast<const BYTE*>(dougdata::kBarkPitched[p.bark]) : reinterpret_cast<const BYTE*>(dougdata::kBark) + 44;
                if (SUCCEEDED(hr = x->CreateSourceVoice(&v.v, &f))) hr = v.v->SubmitSourceBuffer(&b);
                v.len = kCvBark + 1.0f; v.rate = 22050; if (v.v) v.v->SetVolume(0.55f * g_cv_volume);
            } else continue;
            if (FAILED(hr)) { logf("extras: no voice for line %d part %d (%08lX)", l, i, static_cast<unsigned long>(hr)); if (v.v) v.v->DestroyVoice(); v = Voice{}; }
        }
        if (got || !need) S->state = 2;
        int have = -1;
        while (!S->quit) {
            const int w = S->want.load();
            if (w != have) {
                if (w < 0 || w / 4 != have / 4 || have < 0) for (auto& v : V) if (v.v && v.st == 1) { v.v->Stop(); v.st = 2; }   // the line was passed over
                have = w;
                if (w >= 0 && V[w].v && !V[w].st) { V[w].v->Start(); V[w].st = 1; ++S->played; }
            }
            for (auto& v : V) if (v.v && v.st == 1 && v.skip > 0) {
                XAUDIO2_VOICE_STATE s{}; v.v->GetState(&s); const float at = static_cast<float>(s.SamplesPlayed) / static_cast<float>(v.rate) + 0.010f;   // the next block
                v.v->SetVolume(at >= v.skip && at < v.skip + v.len ? g_cv_volume : 0.0f);
                if (at > v.skip + v.len + 0.03f) { v.v->Stop(); v.st = 2; }
            }
            Sleep(2);
        }
        for (auto& v : V) if (v.v) v.v->DestroyVoice();
    } else logf("extras: no sound for the call: the words alone");
    if (out) out->DestroyVoice();
    if (x) x->Release();
    if (SUCCEEDED(ci)) CoUninitialize();
}

// ---- the speaker's face ----
void hs_mix(float* a, const float* b, float w);
SafetyHookInline g_cvpose_hook;   // 0x67EC40: the pose of a track in the streams that are playing
struct { uint32_t id[2] = {}; bool on = false; int ease[2] = {}, key[2] = {-1, -1}; const CvClip* clip = nullptr; std::shared_ptr<CvSound> keep; alignas(16) unsigned char rec[2][0x40 + 32 * 32]; } g_cvface;
unsigned char* hooked_cv_pose(uint32_t id) {
    if (g_cvface.on) for (int k = 0; k < 2; ++k) if (id == g_cvface.id[k] && g_cvface.key[k] >= 0) return g_cvface.rec[k];
    return g_cvpose_hook.call<unsigned char*>(id);
}
void cv_face(const CvClip* c, uint32_t who, float now) {   // once a tick of the call: the pose at this moment of the piece, eased as the game does it (0x67E1C2)
    auto& F = g_cvface;
    if (!c || now > c->len + 0.05f) { F.on = false; F.clip = nullptr; return; }
    if (F.clip != c || F.id[0] != who) {
        F.clip = c; F.id[0] = who; F.id[1] = who + 1; std::memset(F.rec, 0, sizeof F.rec);
        for (int k = 0; k < 2; ++k) {
            F.key[k] = -1; F.ease[k] = 0; unsigned char* r = F.rec[k]; const uint32_t joints = k ? 0x15 : 0x20;
            cs_w<uint32_t>(r, 4) = (joints + 2) * 32; cs_w<uint32_t>(r, 0x10) = F.id[k]; cs_w<uint32_t>(r, 0x14) = 3; cs_w<uint32_t>(r, 0x1C) = joints;
            std::memcpy(r + 0x20, g_base + 0x948170, 16); cs_w<uint64_t>(r, 0x30) = at<uint64_t>(0x15521F0);
        }
    }
    F.on = true;
    for (int k = 0; k < 2; ++k) {
        const auto& K = c->face[k]; int n = F.key[k]; const bool first = n < 0;
        while (n + 1 < static_cast<int>(K.size()) && K[n + 1].at <= now) ++n;
        if (n < 0) continue;
        if (n != F.key[k]) { F.key[k] = n; F.ease[k] = first ? 1 : K[n].ease; }
        if (F.ease[k] <= 0) continue;
        const float w = 1.0f / static_cast<float>(F.ease[k]--); float* r = reinterpret_cast<float*>(F.rec[k] + 0x40); const float* t = K[n].j.data();
        for (int j = 0; j < (k ? 0x15 : 0x20); ++j, r += 8, t += 8) { hs_mix(r, t, w); for (int i = 4; i < 8; ++i) r[i] += (t[i] - r[i]) * w; }
    }
}

// ---- the call itself: simulation ----
struct CvRun { int call = -1, line = 0, t = 0; bool open = false; } g_cvr;   // which one is running
struct CvAsk { uint32_t nonce = 0; int call = -1, wait = 0; } g_cva;          // which one is to come
void cv_ask(int call) { g_cva.nonce = g_session_nonce; g_cva.call = call; g_cva.wait = 0; }
void cv_line_text(unsigned char* c, const char* s) { void* t = c + 0x110; reinterpret_cast<void (*)(void*, const char*)>(g_base + 0x1D6C20)(t, s); reinterpret_cast<void (*)(void*)>(g_base + (s ? 0x1D6F50 : 0x1D6E50))(t); }
void cv_close() { if (g_cvs) g_cvs->quit = true; g_cvs.reset(); g_cvface.on = false; g_cvface.clip = nullptr; g_cvface.keep.reset(); g_cvr = CvRun{}; }
bool cv_talk(unsigned char* c) {   // the talk handler is about to run, the pictures are up; false: the last word is said
    const CvCall& C = kCvCall[g_cvr.call]; const CvLine& L = C.line[g_cvr.line]; CvRun& R = g_cvr;
    const uint32_t press = at<uint32_t>(0x167D7B8);   // the call's own pad (see skipvote): Triangle or Square hangs up, a confirm goes on to the next line
    if (press & 0x90u) { cv_line_text(c, nullptr); if (g_cvs) g_cvs->want = -1; g_cvface.on = false; return false; }
    if (!R.t) {
        cv_line_text(c, L.text);
        for (int s = 0; s < 2; ++s) reinterpret_cast<void (*)(int, uint32_t)>(g_base + 0x1D96F0)(s, C.who[L.side]);   // whose mouth it is
    }
    const auto S = g_cvs; const bool ready = S && S->state.load() > 0; const float now = static_cast<float>(R.t - kCvLead) / 60.0f; float s = 0; const CvClip* face = nullptr; float face_at = 0; int want = -1;
    for (int i = 0; i < L.n; s += cv_len(L.part[i]), ++i) {
        const CvClip* k = ready && L.part[i].file ? &S->clip[g_cvr.line][i] : nullptr;
        if ((k || L.part[i].bark >= 0) && now >= s - (k ? k->skip : 0.0f)) want = g_cvr.line * 4 + i;
        if (k && !k->data.empty() && now >= s && now < s + cv_len(L.part[i])) { face = k; face_at = now - s; }
    }
    if (S && want >= 0) S->want = want;
    g_cvface.keep = S; cv_face(face, C.who[L.side], face_at);
    if (++R.t < cv_ticks(L) && !(R.t > 8 && (press & 0xC0060u))) return true;
    if (S && (press & 0xC0060u)) S->want = -1;
    g_cvface.on = false; R.t = 0;
    if (++R.line < C.n) return true;
    R.line = C.n - 1; cv_line_text(c, nullptr); return false;
}
Value cv_value() {
    Value v = Value::object(); v.set("call", g_cvr.call); v.set("line", g_cvr.line); v.set("t", g_cvr.t); v.set("asked", g_cva.call); v.set("waited", g_cva.wait);
    v.set("sound", g_cvs ? g_cvs->state.load() : 0); v.set("played", g_cvs ? g_cvs->played.load() : 0); v.set("bad", g_cvs ? g_cvs->bad.load() : 0); v.set("hook", static_cast<bool>(g_cvpose_hook)); return v;
}
