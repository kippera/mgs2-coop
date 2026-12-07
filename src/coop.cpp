// mgs2coop.asi: the co-op mod (prototype). Hooks the engine's actor-system tick and
//   - logs the area on every change and the player's position once per second
//     (plugins/mgs2coop.log), as the step-4 milestone;
//   - experiment: a second Raiden ("P2") spawned through the stage's chara table, with its own
//     pad (pad slot 1) and the player globals swapped around its init, update and die calls,
//     so the real player's globals keep pointing at player 1.
// Control and test methods go through a coop-anything bridge server (plugins/mgs2coop_endpoint.json);
// they run on the game thread, inside Pump() at the start of each actor-system tick.
//
// Addresses (this build only; see games/metal-gear-solid-2/NOTES.md):
//   0x0A8DE0  GV_ExecActorSystem, once per frame from the MGS2MAIN thread loop
//   0x0767C0  GM_GetCharaID(hash) -> constructor; player hash 0x128946
//   0x520F20  player update, 0x52B370 player die
//   0x0AC520  raw pad parser (out, pad, raw, len), 0x0AC6D0 pad copy (pad, parsed)
//   0x17DB938 GCL argument cursor (options are read from [[cursor]-8])
//   0x949340  -> state block (resident +0x1C, area +0x2C, int position +0xE8, health +0xFA)
//   0x17DF780 player work (float position +0x60, pad pointer +0xD00)

#include <winsock2.h>
#include <windows.h>

#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <coopbridge/server.h>
#include <safetyhook.hpp>

using coopbridge::json::Value;

namespace {

constexpr DWORD kTimestamp = 0x696EFC83;
constexpr uint32_t kFrameRva = 0x0A8DE0;
constexpr uint32_t kGetCharaIdRva = 0x0767C0;
constexpr uint32_t kPlayerCtorRva = 0x5340E0;
constexpr uint32_t kPlayerUpdateRva = 0x520F20;
constexpr uint32_t kPlayerDieRva = 0x52B370;
constexpr uint32_t kPadParseRva = 0x0AC520;
constexpr uint32_t kPadCopyRva = 0x0AC6D0;
constexpr uint32_t kGclArgCursorRva = 0x17DB938;
constexpr uint32_t kStateBlockPtrRva = 0x949340;
constexpr uint32_t kPlayerWorkRva = 0x17DF780;
constexpr uint32_t kPad1Rva = 0x167D738;
constexpr uint32_t kPlayerCharaHash = 0x128946;
constexpr uint32_t kDataRva = 0x7CD000, kDataSize = 16854176;
constexpr size_t kStateBlockSwap = 0x200;

// Globals the player init writes (own disassembly of 0x52F6A0 and 0x5332B0).
struct Global { uint32_t rva; uint32_t size; };
constexpr Global kPlayerGlobals[] = {
    {0x17DF780, 8}, {0x17DF7E8, 4}, {0x16E9010, 4}, {0x17DF8D8, 8}, {0x17DF8E0, 8}, {0x17DF8E8, 8}, {0x1552090, 8},
    // Player position vec4s found by searching .data for P1's position (0x16E9AE0: 418 readers;
    // 0x16E9B00: same x/z at foot height, 147 readers; 0x16E9AF0 between them).
    {0x16E9AE0, 0x30},
    // Player status flags (GM_PlayerStatus-like, 500 code refs; bit 37 = "player is Snake") and the
    // word after it (141 refs). Unswapped, P2's update overwrote P1's flags every tick, which left
    // P1 looping a locked door's "try the handle" animation on Strut A roof.
    {0x1552098, 8}, {0x15520A0, 8},
    // Found with diag.shared at a door on Strut A roof: per-player results the player update leaves
    // in globals, written by both P1's and P2's update: position copies (0x15401A0, 0x1551970,
    // 0x1693FA0, 0x16E9A10), transform matrices (0x1552210), and collision / nearest-object query
    // results (0x1693AA0 with heap pointers and counts, 0x16940C0, 0x16954D0 ending in FLT_MAX).
    // Unswapped, P1's door logic saw P2's values after P2's update and looped the door animation.
    {0x15401A0, 0x10}, {0x1551970, 0x10}, {0x1552210, 0x70}, {0x1693AA0, 0x64},
    {0x1693FA0, 0x20}, {0x16940C0, 0x40}, {0x16954C0, 0x48}, {0x16E9A10, 4},
    // Second diag.shared pass: more "current player" globals next to the player work pointer:
    // 0x17DF788 / 0x17DF790 (pointers into the current player's work and a related struct),
    // 0x17DF7C0 (flag), 0x17DF7F0 (0x5151 / 0x5454: INFERENCE, an action or animation state code),
    // 0x17B4950 (flags).
    {0x17DF788, 8}, {0x17DF790, 8}, {0x17DF7C0, 4}, {0x17DF7F0, 4}, {0x17B4950, 4},
    // Matrix stack (0x1675398..) and what looks like the current character's bone/world matrices
    // (0x1676390..0x16769A0, positions next to each player). Swapping them around P2's update makes
    // it invisible to everything after it, as if P2 had not run. With them shared, P1 vaulted a
    // railing he stops at without P2, and looped door animations.
    {0x1675380, 0x180}, {0x1676380, 0x900},
    // Pointers into the current player's work that P2's constructor set once at spawn and the
    // per-tick diagnostic could not see (found by scanning .data for pointers into P1's and P2's
    // work): [0x1552088] and [0x17B3D00] -> work+0x60 (the control/position struct; MGS1 calls the
    // equivalent GM_PlayerControl), [0x1551960] -> +0x350, [0x17DF660] -> +0x7D0, and on P1's side
    // [0x16E9B20] -> +0x390. Unrestored after the spawn, doors, ledges and traps used P2's control:
    // P1 looped door animations and vaulted a railing he stops at without P2.
    {0x1552088, 8}, {0x17B3D00, 8}, {0x1551960, 8}, {0x17DF660, 8}, {0x16E9B20, 8},
};

HMODULE g_self = nullptr;
unsigned char* g_base = nullptr;
FILE* g_log = nullptr;
SafetyHookInline g_frame_hook, g_update_hook, g_die_hook, g_ctor_hook;
coopbridge::Server* g_server = nullptr;
coopbridge::Adapter g_adapter;
uint64_t g_frames = 0;
ULONGLONG g_last_ms = 0;
char g_last_area[17] = {};

void logf(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t; GetLocalTime(&t);
    std::fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap; va_start(ap, fmt); std::vfprintf(g_log, fmt, ap); va_end(ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

template <class T> T& at(uint32_t rva) { return *reinterpret_cast<T*>(g_base + rva); }
unsigned char* state_block() { return at<unsigned char*>(kStateBlockPtrRva); }

uint32_t strcode(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) h = ((h >> 19) | (h << 5)) + static_cast<unsigned char>(*s);
    h &= 0xFFFFFF;
    return h ? h : 1;
}

// ---- .data diffs (diagnostics) ------------------------------------------------------------------
std::vector<uint32_t> g_snap;
void snap_data() { g_snap.resize(kDataSize / 4); std::memcpy(g_snap.data(), g_base + kDataRva, g_snap.size() * 4); }
size_t log_data_diff(const char* what, size_t max) {
    const uint32_t* live = reinterpret_cast<const uint32_t*>(g_base + kDataRva);
    size_t n = 0;
    for (size_t i = 0; i < g_snap.size(); ++i) {
        if (g_snap[i] == live[i]) continue;
        if (n < max) logf("  %s %08X: %08X -> %08X", what, kDataRva + static_cast<uint32_t>(i * 4), g_snap[i], live[i]);
        ++n;
    }
    logf("  %s: %zu dwords changed", what, n);
    return n;
}

// ---- P2: second player actor ------------------------------------------------------------------
struct Saved { unsigned char globals[8192]; unsigned char block[kStateBlockSwap]; };
unsigned char* g_p2 = nullptr;
Saved g_p1_saved, g_p2_saved;
int g_p2_diag_updates = 0;      // P2 updates left to diff
int g_p1_diag_updates = 0;      // P1 updates left to diff
uint64_t g_p2_updates = 0;

void save_globals(Saved& s) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(s.globals + o, g_base + gl.rva, gl.size); o += gl.size; }
    std::memcpy(s.block, state_block(), kStateBlockSwap);
}
void load_globals(const Saved& s) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, s.globals + o, gl.size); o += gl.size; }
    std::memcpy(state_block(), s.block, kStateBlockSwap);
}
void swap_in() { save_globals(g_p1_saved); load_globals(g_p2_saved); }
void swap_out() { save_globals(g_p2_saved); load_globals(g_p1_saved); }

// "Enemy view" experiment: run the whole actor-system tick with P2's player pointers in the
// globals (view 1), plus P2's position/facing in the state block (view 2), so every other actor
// sees P2 as "the player". P1's own update and die get P1's values back around them.
int g_view = 0;
bool g_view_active = false;
constexpr size_t kBlockPosOff = 0xE8, kBlockPosLen = 0x18;   // int position x,y,z, facing, ...
unsigned char g_p1_blockpos[kBlockPosLen], g_p2_blockpos[kBlockPosLen];
void save_ptrs(Saved& s) { size_t o = 0; for (auto& gl : kPlayerGlobals) { std::memcpy(s.globals + o, g_base + gl.rva, gl.size); o += gl.size; } }
void load_ptrs(const Saved& s) { size_t o = 0; for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, s.globals + o, gl.size); o += gl.size; } }
void view_enter() {   // globals: P1 -> P2
    save_ptrs(g_p1_saved); load_ptrs(g_p2_saved);
    if (g_view >= 2) {
        std::memcpy(g_p1_blockpos, state_block() + kBlockPosOff, kBlockPosLen);
        std::memcpy(state_block() + kBlockPosOff, g_p2_saved.block + kBlockPosOff, kBlockPosLen);
    }
}
void view_leave() {   // globals: P2 -> P1
    save_ptrs(g_p2_saved); load_ptrs(g_p1_saved);
    if (g_view >= 2) std::memcpy(state_block() + kBlockPosOff, g_p1_blockpos, kBlockPosLen);
}
// While the view is active, run a P1 call with P1's values, then put P2's back.
template <class F> void as_p1_in_view(F call) {
    view_leave();
    call();
    view_enter();
}
// While the view is active, run a P2 call: pointers are already P2's; swap the block around it.
template <class F> void as_p2_in_view(F call) {
    unsigned char cur[kStateBlockSwap];
    std::memcpy(cur, state_block(), kStateBlockSwap);
    std::memcpy(state_block(), g_p2_saved.block, kStateBlockSwap);
    call();
    std::memcpy(g_p2_saved.block, state_block(), kStateBlockSwap);
    std::memcpy(state_block(), cur, kStateBlockSwap);
    if (g_view >= 2) std::memcpy(state_block() + kBlockPosOff, g_p2_saved.block + kBlockPosOff, kBlockPosLen);
}

// P2's pad: a raw PS2-style report run through the engine's own parser into pad slot 1.
std::atomic<uint32_t> g_p2_buttons{0};
std::atomic<uint32_t> g_p2_sticks{0x80808080};   // bytes rx, ry, lx, ly
std::atomic<int> g_p2_pad_left{0};
void fill_p2_pad() {
    unsigned char raw[64] = {0, 0, 0xFF, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
    if (g_p2_pad_left.load() > 0) {
        g_p2_pad_left.fetch_sub(1);
        uint32_t m = g_p2_buttons.load();
        raw[3] &= static_cast<unsigned char>(~(m & 0xFF));
        raw[2] &= static_cast<unsigned char>(~((m >> 8) & 0xFF));
        raw[4] &= static_cast<unsigned char>(~((m >> 16) & 0xFF));
        uint32_t st = g_p2_sticks.load();
        std::memcpy(raw + 5, &st, 4);
    }
    alignas(16) unsigned char parsed[0x80] = {};
    using Parse = void (*)(void*, void*, unsigned char*, int);
    using Copy = void (*)(void*, void*);
    reinterpret_cast<Parse>(g_base + kPadParseRva)(parsed, g_base + kPad1Rva, raw, 9);
    reinterpret_cast<Copy>(g_base + kPadCopyRva)(g_base + kPad1Rva, parsed);
}

// The stage script's `chara` command for player 1 passes options (-m model, -a motion set, -p
// position, ...) through the GCL argument cursor. Record that cursor and a copy of the option
// bytes so P2 can be built from the same options.
bool g_spawning = false;
uint64_t g_p1_cursor = 0;
unsigned char g_p1_opts[96];
unsigned char* g_p1_opts_ptr = nullptr;

unsigned char* hooked_player_ctor(uint32_t name, uint32_t where) {
    if (!g_spawning) {
        g_p1_cursor = at<uint64_t>(kGclArgCursorRva);
        g_p1_opts_ptr = g_p1_cursor ? *reinterpret_cast<unsigned char**>(g_p1_cursor - 8) : nullptr;
        if (g_p1_opts_ptr) std::memcpy(g_p1_opts, g_p1_opts_ptr, sizeof g_p1_opts);
        char hex[3 * 48 + 1] = {};
        for (int i = 0; i < 48 && g_p1_opts_ptr; ++i) std::snprintf(hex + i * 3, 4, "%02X ", g_p1_opts[i]);
        logf("player ctor: name %06X, GCL cursor %llX, options at %p: %s", name, static_cast<unsigned long long>(g_p1_cursor), g_p1_opts_ptr, hex);
    }
    return g_ctor_hook.call<unsigned char*>(name, where);
}

// "diag.shared": for N ticks, record which .data dwords P1's update writes and which P2's update
// writes (inside its global swap), and log the ones both write that are not already swapped:
// per-player state the two players share by accident.
int g_sh_ticks = 0;
std::vector<uint32_t> g_sh_before;
std::map<uint32_t, std::pair<uint32_t, uint32_t>> g_sh_p1, g_sh_p2;   // rva -> (before, after), last seen
void sh_snap() { g_sh_before.resize(kDataSize / 4); std::memcpy(g_sh_before.data(), g_base + kDataRva, kDataSize); }
void sh_collect(std::map<uint32_t, std::pair<uint32_t, uint32_t>>& out) {
    const uint32_t* live = reinterpret_cast<const uint32_t*>(g_base + kDataRva);
    for (size_t i = 0; i < g_sh_before.size(); ++i)
        if (g_sh_before[i] != live[i]) out[kDataRva + static_cast<uint32_t>(i * 4)] = {g_sh_before[i], live[i]};
}
bool sh_swapped(uint32_t rva) {
    for (auto& gl : kPlayerGlobals) if (rva >= gl.rva && rva < gl.rva + gl.size) return true;
    if (auto* blk = state_block()) {
        uint32_t brva = static_cast<uint32_t>(blk - g_base);
        if (rva >= brva && rva < brva + kStateBlockSwap) return true;
    }
    return false;
}
void sh_report() {
    int n = 0;
    logf("diag.shared: P1 update wrote %zu dwords, P2 update %zu; written by both and not swapped:", g_sh_p1.size(), g_sh_p2.size());
    for (auto& [rva, p1] : g_sh_p1) {
        auto it = g_sh_p2.find(rva);
        if (it == g_sh_p2.end() || sh_swapped(rva)) continue;
        logf("  %08X  P1 %08X -> %08X   P2 %08X -> %08X", rva, p1.first, p1.second, it->second.first, it->second.second);
        if (++n >= 400) break;
    }
    logf("diag.shared: %d listed", n);
}

bool g_snd_sync = true;          // config "soundsync 0": no agreed sound state in lockstep
bool g_fp_sound = false;         // config "fpsound 1": include real-time sound state in the desync hash (diagnostic)
bool g_cam_twin = false;         // config "camtwin 1": slot-1 copies of the zone cameras, switched by P2's zone checks
bool g_p2_updating = false;     // true while P2's update runs (globals swapped to P2)

void hooked_player_update(unsigned char* actor) {
    if (g_sh_ticks > 0 && g_p2 && !g_view_active) {
        if (actor == g_p2) {
            swap_in(); sh_snap();
            g_update_hook.call<void>(actor);
            sh_collect(g_sh_p2); swap_out();
            ++g_p2_updates;
            if (--g_sh_ticks == 0) sh_report();
        } else {
            sh_snap();
            g_update_hook.call<void>(actor);
            sh_collect(g_sh_p1);
        }
        return;
    }
    if (g_view_active) {
        if (actor && actor == g_p2) { as_p2_in_view([&] { g_update_hook.call<void>(actor); }); ++g_p2_updates; }
        else as_p1_in_view([&] { g_update_hook.call<void>(actor); });
        return;
    }
    if (actor && actor == g_p2) {
        bool diag = g_p2_diag_updates > 0;
        if (diag) snap_data();
        // camtwin: P2's zone checks match the stage's player traps only under the player's trap
        // name (zone state +0x10, work+0x190), so lend P2 P1's name for its update; the script
        // filter below lets only the camera commands of those traps through.
        auto* p1w = at<unsigned char*>(kPlayerWorkRva);
        uint32_t p2_name = *reinterpret_cast<uint32_t*>(actor + 0x190);
        if (g_cam_twin && p1w) *reinterpret_cast<uint32_t*>(actor + 0x190) = *reinterpret_cast<uint32_t*>(p1w + 0x190);
        swap_in();
        g_p2_updating = true;
        g_update_hook.call<void>(actor);
        g_p2_updating = false;
        // the player writes its camera target into slot 0's entry of the per-slot table 0x15401A0
        // (16 bytes per slot, read by the camera objects of that slot); give it to slot 1
        if (g_cam_twin) std::memcpy(g_base + 0x15401B0, g_base + 0x15401A0, 16);
        swap_out();
        *reinterpret_cast<uint32_t*>(actor + 0x190) = p2_name;
        ++g_p2_updates;
        if (diag) { --g_p2_diag_updates; logf("P2 update %llu diff:", static_cast<unsigned long long>(g_p2_updates)); log_data_diff("p2upd", 120); }
        return;
    }
    if (g_p1_diag_updates > 0 && actor == at<unsigned char*>(kPlayerWorkRva)) {
        snap_data();
        g_update_hook.call<void>(actor);
        --g_p1_diag_updates;
        logf("P1 update diff:");
        log_data_diff("p1upd", 120);
        return;
    }
    g_update_hook.call<void>(actor);
}

void hooked_player_die(unsigned char* actor) {
    if (g_view_active) {
        if (actor && actor == g_p2) {
            logf("P2 die in view (after %llu updates)", static_cast<unsigned long long>(g_p2_updates));
            as_p2_in_view([&] { g_die_hook.call<void>(actor); });
            // Hand the globals back to P1 for the rest of the tick and forget P2.
            load_ptrs(g_p1_saved);
            if (g_view >= 2) std::memcpy(state_block() + kBlockPosOff, g_p1_blockpos, kBlockPosLen);
            g_view_active = false;
            g_p2 = nullptr;
        } else {
            as_p1_in_view([&] { g_die_hook.call<void>(actor); });
        }
        return;
    }
    if (actor && actor == g_p2) {
        logf("P2 die (after %llu updates)", static_cast<unsigned long long>(g_p2_updates));
        swap_in();
        g_die_hook.call<void>(actor);
        swap_out();
        g_p2 = nullptr;
        return;
    }
    g_die_hook.call<void>(actor);
}

Value p2_spawn(const Value& p) {
    if (g_p2) throw coopbridge::Error(-32000, "P2 already exists");
    if (!at<unsigned char*>(kPlayerWorkRva)) throw coopbridge::Error(-32000, "no player 1 in this stage");
    if (!g_update_hook || !g_die_hook) throw coopbridge::Error(-32000, "player hooks not installed");
    using GetCharaId = void* (*)(uint32_t);
    using Ctor = unsigned char* (*)(uint32_t, uint32_t);
    auto ctor = reinterpret_cast<Ctor>(reinterpret_cast<GetCharaId>(g_base + kGetCharaIdRva)(kPlayerCharaHash));
    if (!ctor) throw coopbridge::Error(-32000, "player chara not in this stage's table");
    uint32_t name = strcode(p.get("name").asString("player2").c_str());

    if (!g_p1_cursor || !g_p1_opts_ptr) throw coopbridge::Error(-32000, "player 1's constructor was not seen in this stage");
    if (std::memcmp(g_p1_opts_ptr, g_p1_opts, sizeof g_p1_opts) != 0)
        throw coopbridge::Error(-32000, "player 1's option bytes changed since its constructor ran; not spawning");
    // Refuse unless the -m model (token 0x55 'm', value type 0x06 = 24-bit hash) is in the
    // resource cache (lookup 0x0AEAE0, key = ('k' - 'a') << 24 | hash); a missing model crashes the init.
    uint32_t model = 0;
    for (size_t i = 0; i + 5 < sizeof g_p1_opts; ++i)
        if (g_p1_opts[i] == 0x55 && g_p1_opts[i + 1] == 'm' && g_p1_opts[i + 2] == 0x06) {
            model = g_p1_opts[i + 3] | (g_p1_opts[i + 4] << 8) | (g_p1_opts[i + 5] << 16);
            break;
        }
    using Lookup = void* (*)(uint32_t);
    if (!model || !reinterpret_cast<Lookup>(g_base + 0x0AEAE0)((('k' - 'a') << 24) | model))
        throw coopbridge::Error(-32000, "player 1's -m model is not in the resource cache; not spawning");
    // GCL_GetOption reads the option list from [[cursor]-8]; P1's cursor slot has been reused by
    // other script calls since, so point a holder of our own at P1's option bytes.
    static uint64_t holder[2];
    holder[0] = reinterpret_cast<uint64_t>(g_p1_opts_ptr);
    uint64_t old_cursor = at<uint64_t>(kGclArgCursorRva);

    snap_data();
    save_globals(g_p1_saved);
    // The init forces the player index [0x17DF7E8] to 0 (mov [0x17DF7E8], r14d at 0x52F72D) and
    // then creates a per-index helper actor (id 0x72EF36 + index) that refuses duplicates. For P2,
    // set the index first and skip that one store while the constructor runs.
    static const unsigned char idx_store[] = {0x44, 0x89, 0x35, 0xB4, 0x00, 0x2B, 0x01};
    constexpr uint32_t kIdxStoreRva = 0x52F72D;
    if (std::memcmp(g_base + kIdxStoreRva, idx_store, sizeof idx_store) != 0)
        throw coopbridge::Error(-32000, "player index store bytes differ; not spawning");
    uint32_t index = static_cast<uint32_t>(p.get("index").asNumber(1));
    DWORD oldp = 0;
    VirtualProtect(g_base + kIdxStoreRva, sizeof idx_store, PAGE_EXECUTE_READWRITE, &oldp);
    std::memset(g_base + kIdxStoreRva, 0x90, sizeof idx_store);
    FlushInstructionCache(GetCurrentProcess(), g_base + kIdxStoreRva, sizeof idx_store);
    at<uint32_t>(0x17DF7E8) = index;
    at<uint64_t>(kGclArgCursorRva) = reinterpret_cast<uint64_t>(&holder[1]);
    g_spawning = true;
    unsigned char* actor = ctor(name, 0);
    g_spawning = false;
    std::memcpy(g_base + kIdxStoreRva, idx_store, sizeof idx_store);
    FlushInstructionCache(GetCurrentProcess(), g_base + kIdxStoreRva, sizeof idx_store);
    VirtualProtect(g_base + kIdxStoreRva, sizeof idx_store, oldp, &oldp);
    at<uint64_t>(kGclArgCursorRva) = old_cursor;
    save_globals(g_p2_saved);
    load_globals(g_p1_saved);
    logf("P2 spawn: ctor %llX name %06X model %06X index %u -> actor %p", static_cast<unsigned long long>(reinterpret_cast<unsigned char*>(ctor) - g_base), name, model, index, actor);
    size_t changed = log_data_diff("spawn", 300);
    if (!actor) throw coopbridge::Error(-32000, "player constructor failed");
    g_p2 = actor;
    // Own pad: the update copies pad[work+0x1428] into the shared input block 0x17DF844 and points
    // work+0xD00 at that block, so the pad index is what selects P2's pad (slot 1 = 0x167D738).
    // 0x16E9010 mirrors it (init: [0x16E9010] = [work+0x1428]); it is in P2's swapped globals.
    int32_t pad_index = static_cast<int32_t>(p.get("pad").asNumber(1));
    std::memcpy(actor + 0x1428, &pad_index, 4);
    {
        size_t o = 0;
        for (auto& gl : kPlayerGlobals) { if (gl.rva == 0x16E9010) std::memcpy(g_p2_saved.globals + o, &pad_index, 4); o += gl.size; }
    }
    if (p.find("x")) {
        float pos[3] = {static_cast<float>(p.get("x").asNumber(0)), static_cast<float>(p.get("y").asNumber(0)), static_cast<float>(p.get("z").asNumber(0))};
        std::memcpy(actor + 0x60, pos, sizeof pos);
    }
    g_p2_diag_updates = static_cast<int>(p.get("diagUpdates").asNumber(2));
    Value v = Value::object();
    char b[32]; std::snprintf(b, sizeof b, "%p", static_cast<void*>(actor)); v.set("actor", b);
    v.set("dataChanged", static_cast<double>(changed));
    return v;
}

Value pos_value(unsigned char* work) {
    Value v = Value::array();
    if (!work) return v;
    float f[3]; std::memcpy(f, work + 0x60, sizeof f);
    for (float x : f) v.push(Value(static_cast<double>(x)));
    return v;
}

// ---- per-actor "view as P2" wrapper (camera experiment) ------------------------------------
// Actors are called through [actor+8]. For the actors selected by cam.wrap (a level, optionally one
// update RVA), the pointer is replaced by a thunk that loads P2's saved player globals (pointers and
// positions; not the state block), calls the original update, then restores this copy's values and
// discards whatever the actor wrote to them. Rendering-only actors (the camera) then follow P2
// while the simulation keeps P1's values.
int g_cw_level = -1; uint32_t g_cw_upd = 0; int g_cw_nth = -1;
bool g_cam_follow_p2 = false;   // config "camfollow 1": this copy's camera follows P2 (the guest's own player)
std::map<uint32_t, uint64_t> g_dual_p2data;              // dual camera pass: qword offset in .data -> P2-state value
uint64_t g_dual_passes = 0, g_dual_killed = 0;
std::vector<uint32_t> g_c6_changed;   // camfollow 6: .data qwords changed by showing P2's camera
uint64_t g_c6_shown = 0;
int g_cam_follow_mode = 0;       // 1: wrap the camera objects only (safe); 2: also run the camera director twice (experimental, desynced)
std::map<unsigned char*, uint64_t> g_cw_orig;   // actor -> original update pointer
unsigned char g_cw_save[8192];

void cw_thunk(unsigned char* actor) {
    auto it = g_cw_orig.find(actor);
    if (it == g_cw_orig.end()) return;
    auto fn = reinterpret_cast<void (*)(unsigned char*)>(it->second);
    if (!g_p2) { fn(actor); return; }
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_cw_save + o, g_base + gl.rva, gl.size); o += gl.size; }
    o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, g_p2_saved.globals + o, gl.size); o += gl.size; }
    // The state block's player position fields too (+0xE8..+0x100: int position, facing, ...).
    unsigned char blk_save[0x18];
    auto* blk = state_block();
    if (blk) { std::memcpy(blk_save, blk + 0xE8, 0x18); std::memcpy(blk + 0xE8, g_p2_saved.block + 0xE8, 0x18); }
    fn(actor);
    if (blk) std::memcpy(blk + 0xE8, blk_save, 0x18);
    o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, g_cw_save + o, gl.size); o += gl.size; }
}

// Camera director L7:0x074F60 (picks the active camera each tick through 0x014090, and also sets
// or clears bit 0x40 of the game-status word [0x1540048]). On a copy whose camera follows P2 it runs
// twice per tick: first normally with P1 (its game effects stay identical to the other copy), then
// with P2's player values and a separate copy of its own memory; from that second run only the
// camera choice ([0xAA9F70], [0xAA9F78]) is kept, every game global it could touch is restored.
std::map<unsigned char*, uint64_t> g_dir_orig;
std::map<unsigned char*, std::vector<unsigned char>> g_dir_p1mem, g_dir_p2mem;

void dir_thunk(unsigned char* actor) {
    auto it = g_dir_orig.find(actor);
    if (it == g_dir_orig.end()) return;
    auto fn = reinterpret_cast<void (*)(unsigned char*)>(it->second);
    uint32_t span; std::memcpy(&span, actor - 4, 4);
    if (span < 0x38 || span > 0x10000 || !g_p2) { fn(actor); return; }
    auto& m1 = g_dir_p1mem[actor]; auto& m2 = g_dir_p2mem[actor];
    if (m1.empty()) { m1.assign(actor + 0x38, actor + span); m2 = m1; }
    // run 1: P1, the real game run
    std::memcpy(actor + 0x38, m1.data(), m1.size());
    fn(actor);
    m1.assign(actor + 0x38, actor + span);
    // run 2: P2, camera choice only
    uint64_t sim_status; std::memcpy(&sim_status, g_base + 0x1540048, 8);
    uint32_t rng0 = at<uint32_t>(0x85278C), rng1 = at<uint32_t>(0x16CB9C4);
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_cw_save + o, g_base + gl.rva, gl.size); o += gl.size; }
    unsigned char blk_save[0x18]; auto* blk = state_block();
    if (blk) { std::memcpy(blk_save, blk + 0xE8, 0x18); std::memcpy(blk + 0xE8, g_p2_saved.block + 0xE8, 0x18); }
    o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, g_p2_saved.globals + o, gl.size); o += gl.size; }
    std::memcpy(actor + 0x38, m2.data(), m2.size());
    fn(actor);
    m2.assign(actor + 0x38, actor + span);
    std::memcpy(actor + 0x38, m1.data(), m1.size());           // the game keeps run 1's state
    o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, g_cw_save + o, gl.size); o += gl.size; }
    if (blk) std::memcpy(blk + 0xE8, blk_save, 0x18);
    std::memcpy(g_base + 0x1540048, &sim_status, 8);
    at<uint32_t>(0x85278C) = rng0; at<uint32_t>(0x16CB9C4) = rng1;
}

// Diagnostic: log every change of the current camera (0x014090(cam), cam = camera object + 0x40)
// with the calling code, to find what switches cameras between zones.
SafetyHookInline g_setcam_hook;
unsigned char* g_setcam_last = nullptr;
void hooked_setcam(unsigned char* cam) {
    if (cam != g_setcam_last) {
        uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0)) - reinterpret_cast<uint64_t>(g_base);
        auto* w = at<unsigned char*>(kPlayerWorkRva);
        float p[3] = {0, 0, 0}; if (w) std::memcpy(p, w + 0x60, 12);
        void* frames[24] = {};
        USHORT n = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
        char stack[400] = {}; size_t sl = 0;
        for (USHORT i = 0; i < n && sl < sizeof stack - 12; ++i) {
            auto a = reinterpret_cast<uint64_t>(frames[i]);
            if (a >= reinterpret_cast<uint64_t>(g_base) && a < reinterpret_cast<uint64_t>(g_base) + 0x018A5000)
                sl += std::snprintf(stack + sl, sizeof stack - sl, " %06llX", static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(g_base)));
        }
        logf("setcam stack:%s", stack);
        logf("setcam: %p -> %p from %08llX (frame %llu, P1 %.0f %.0f)", static_cast<void*>(g_setcam_last), static_cast<void*>(cam),
             static_cast<unsigned long long>(ret), static_cast<unsigned long long>(g_frames), p[0], p[2]);
        g_setcam_last = cam;
    }
    g_setcam_hook.call<void>(cam);
}

// Diagnostic: log camera registrations 0x080D70(cam, id, slot, layer, priority) with the call stack.
SafetyHookInline g_regcam_hook;
void hooked_regcam(unsigned char* cam, uint32_t id, int slot, int layer, uint32_t prio) {
    void* frames[16] = {};
    USHORT n = RtlCaptureStackBackTrace(0, 16, frames, nullptr);
    char stack[300] = {}; size_t sl = 0;
    for (USHORT i = 0; i < n && sl < sizeof stack - 12; ++i) {
        auto a = reinterpret_cast<uint64_t>(frames[i]);
        if (a >= reinterpret_cast<uint64_t>(g_base) && a < reinterpret_cast<uint64_t>(g_base) + 0x018A5000)
            sl += std::snprintf(stack + sl, sizeof stack - sl, " %06llX", static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(g_base)));
    }
    logf("regcam: cam %p id %06X slot %d layer %d prio %u (frame %llu) stack:%s", static_cast<void*>(cam), id, slot, layer, prio,
         static_cast<unsigned long long>(g_frames), stack);
    g_regcam_hook.call<void>(cam, id, slot, layer, prio);
}

// Diagnostic: log the GCL camera command 0x06C4F0(id) (switches a zone camera on/off by id) with the stack.
SafetyHookInline g_gclcam_hook;
std::vector<std::pair<unsigned char*, unsigned char*>> g_twin_pairs;   // (twin cam, source cam)
// Diagnostic: the GCL vector reader 0x0A6B60(out int[3]) when the camera command reads its eye box
// (return addresses 0x06CA30 / 0x06CA4C): raw script bytes and the result, P1's and P2's pass.
SafetyHookInline g_vecread_hook;
int64_t hooked_vecread(int32_t* out) {
    auto* cur = at<unsigned char*>(0x17DB920);
    unsigned char raw[24] = {}; if (cur) std::memcpy(raw, cur, sizeof raw);
    int64_t r = g_vecread_hook.call<int64_t>(out);
    auto ret = reinterpret_cast<unsigned char*>(__builtin_return_address(0));
    static int logs[2] = {0, 0};
    int who = g_p2_updating ? 1 : 0;
    if ((ret == g_base + 0x06CA30 || ret == g_base + 0x06CA4C) && logs[who] < 4) {
        ++logs[who];
        char hex[80] = {}; for (int i = 0; i < 24; ++i) std::snprintf(hex + i * 3, 4, "%02X ", raw[i]);
        logf("vecread %s: %d %d %d from %s(frame %llu)", who ? "P2" : "P1", out[0], out[1], out[2], hex, static_cast<unsigned long long>(g_frames));
    }
    return r;
}

uint64_t hooked_gclcam(uint32_t id) {
    void* frames[20] = {};
    USHORT n = RtlCaptureStackBackTrace(0, 20, frames, nullptr);
    char stack[300] = {}; size_t sl = 0;
    for (USHORT i = 0; i < n && sl < sizeof stack - 12; ++i) {
        auto a = reinterpret_cast<uint64_t>(frames[i]);
        if (a >= reinterpret_cast<uint64_t>(g_base) && a < reinterpret_cast<uint64_t>(g_base) + 0x018A5000)
            sl += std::snprintf(stack + sl, sizeof stack - sl, " %06llX", static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(g_base)));
    }
    auto* w = at<unsigned char*>(kPlayerWorkRva);
    float p[3] = {0, 0, 0}; if (w) std::memcpy(p, w + 0x60, 12);
    static int p2logs = 0;
    unsigned char* tw = g_p2_updating ? reinterpret_cast<unsigned char* (*)(uint32_t, int)>(g_base + 0x075560)(id, 1) : nullptr;
    float before[3] = {0, 0, 0}; if (tw) std::memcpy(before, tw + 0x50, 12);
    uint64_t r = g_gclcam_hook.call<uint64_t>(id);
    if (tw && p2logs < 6) {
        ++p2logs; float after[3]; std::memcpy(after, tw + 0x50, 12);
        float e[3]; std::memcpy(e, tw, 12);
        logf("gclcam P2: id %06X twin %p +50 before %.0f %.0f %.0f after %.0f %.0f %.0f eye %.0f %.0f %.0f (frame %llu)", id, static_cast<void*>(tw),
             before[0], before[1], before[2], after[0], after[1], after[2], e[0], e[1], e[2], static_cast<unsigned long long>(g_frames));
    }
    static int logs = 0;
    if (++logs > 20) return r;
    int on = r ? *reinterpret_cast<int*>(r + 0x2C) : -1, slot = r ? *reinterpret_cast<int*>(r + 0xA4) : -1;
    logf("gclcam: id %06X -> cam %llX slot %d on %d (frame %llu, P1 %.0f %.0f) stack:%s", id, static_cast<unsigned long long>(r), slot, on,
         static_cast<unsigned long long>(g_frames), p[0], p[2], stack);
    return r;
}

// ---- zone camera twins (camtwin 1) --------------------------------------------------------------
// The camera director keeps two player slots (0x080D70 registers a camera for one slot; 0x075560
// finds a camera by id and slot). Each player's own cameras are created for its slot, but the
// stage's zone cameras exist only in slot 0. Zone cameras are switched on by the stage script's
// camera command (0x06C4F0(id) -> lookup 0x075520(id), first match in the table 0x1540CE0), which the
// zone checks run from inside each player's control routine (0x0730D0 -> 0x0B2C10), P2's included.
// Twins: for every slot-0 zone camera, a copy registered for slot 1; while P2's update runs, the
// lookup answers with the slot-1 twin, so P2's zone checks switch P2's twins and leave P1's alone.
using CamLookup2 = unsigned char* (*)(uint32_t, int);
SafetyHookInline g_camlookup_hook;
uint64_t g_twin_redirects = 0;
unsigned char* hooked_camlookup(uint32_t id) {
    if (!g_cam_twin) return g_camlookup_hook.call<unsigned char*>(id);
    auto find = reinterpret_cast<CamLookup2>(g_base + 0x075560);
    if (g_p2_updating) { ++g_twin_redirects; return find(id, 1); }
    return find(id, 0);
}

int g_twins_made = 0;
int g_twin_drift_logs = 0;
bool g_twin_fix_once = false;
void cam_twin_watch() {
    for (auto& [t, src] : g_twin_pairs) {
        if (std::memcmp(t + 0x50, src + 0x50, 0x40) != 0 && g_twin_drift_logs < 12) {
            ++g_twin_drift_logs;
            float a[4], b[4]; std::memcpy(a, t + 0x50, 16); std::memcpy(b, src + 0x50, 16);
            logf("camtwin: drift %06X frame %llu twin +50 %.0f %.0f %.0f src %.0f %.0f %.0f (twin on %d, P2 slot pos %.0f %.0f)",
                 *reinterpret_cast<uint32_t*>(t + 0x9C), static_cast<unsigned long long>(g_frames), a[0], a[1], a[2], b[0], b[1], b[2],
                 *reinterpret_cast<int*>(t + 0x2C), at<float>(0x15401B0), at<float>(0x15401B8));
        }
        if (g_twin_fix_once) std::memcpy(t + 0x50, src + 0x50, 0x40);
    }
    g_twin_fix_once = false;
}
bool cam_registered(unsigned char* cam) {
    int n = at<int>(0x1540CD8);
    for (int i = 0; i < n && i < 256; ++i)
        if (reinterpret_cast<unsigned char**>(g_base + 0x1540CE0)[i] == cam) return true;
    return false;
}
void cam_twin_tick() {
    // twins die with their stage: forget the ones no longer registered
    g_twin_pairs.erase(std::remove_if(g_twin_pairs.begin(), g_twin_pairs.end(),
        [](auto& pr) { return !cam_registered(pr.first) || !cam_registered(pr.second); }), g_twin_pairs.end());
    cam_twin_watch();
    if (!g_cam_twin || !g_p2 || !at<unsigned char*>(0x1540C40)) return;
    auto find = reinterpret_cast<CamLookup2>(g_base + 0x075560);
    int n = at<int>(0x1540CD8);
    std::vector<unsigned char*> todo;
    for (int i = 0; i < n && i < 256; ++i) {
        auto* cam = reinterpret_cast<unsigned char**>(g_base + 0x1540CE0)[i];
        if (!cam) continue;
        int slot = *reinterpret_cast<int*>(cam + 0xA4), layer = *reinterpret_cast<int*>(cam + 0xA8);
        uint32_t id = *reinterpret_cast<uint32_t*>(cam + 0x9C);
        auto* obj = cam - 0x40;
        if (slot != 0 || layer == 2 || layer == 4) continue;   // layers 2 and 4: the players' own cameras
        if (*reinterpret_cast<uint64_t*>(obj + 8) != reinterpret_cast<uint64_t>(g_base + 0x06B5F0)) continue;
        if (find(id, 1)) continue;
        todo.push_back(cam);
    }
    for (auto* src : todo) {
        auto* sobj = src - 0x40;
        auto* obj = reinterpret_cast<unsigned char* (*)(int, uint32_t, int, int)>(g_base + 0x0A89E0)(
            7, *reinterpret_cast<uint32_t*>(sobj + 0x10), 0x150, *reinterpret_cast<uint16_t*>(sobj + 0x30));
        if (!obj) { logf("camtwin: allocation failed"); return; }
        auto* cam = obj + 0x40;
        std::memcpy(cam, src, 0x110);
        *reinterpret_cast<uint64_t*>(cam + 0x30) = 0;      // list link (set by the registration)
        *reinterpret_cast<uint64_t*>(cam + 0xD0) = 0;      // interpolation buffer: owned by the source
        *reinterpret_cast<int*>(cam + 0xD8) = 0;
        *reinterpret_cast<int*>(cam + 0x2C) = 0;           // off until P2's zone check asks for it
        *reinterpret_cast<uint16_t*>(obj + 0x32) = 7;
        reinterpret_cast<void (*)(unsigned char*, void*, void*)>(g_base + 0x0A9460)(obj, g_base + 0x06B5F0, g_base + 0x06B840);
        uint32_t id = *reinterpret_cast<uint32_t*>(src + 0x9C);
        int layer = *reinterpret_cast<int*>(src + 0xA8), prio = *reinterpret_cast<int*>(src + 0x28);
        reinterpret_cast<void (*)(unsigned char*, uint32_t, int, int, int)>(g_base + 0x080D70)(cam, id, 1, layer, prio);
        ++g_twins_made;
        g_twin_pairs.emplace_back(cam, src);
        logf("camtwin: %06X layer %d prio %d mode %d -> twin %p (source %p, +90 %llX +98 %llX)", id, layer, prio,
             *reinterpret_cast<int*>(src + 0x24), static_cast<void*>(cam), static_cast<void*>(src),
             static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(src + 0x90)), static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(src + 0x98)));
    }
}

// Script filter for P2's pass: the GCL dispatcher calls each command through its table entry
// {hash, fn} at 0x0A80F2 (call [rdi+8]). While P2's update runs with camtwin on, every command but
// "chara" (fn 0x07E930) and the interpreter's built-ins (0x0A8170.., e.g. "if") is pointed at a no-op entry, and "chara" runs only for the camera chara
// (0x06C4F0); its argument is peeked with the game's own reader and the cursor put back.
SafetyHookMid g_gcldisp_hook;
uint64_t g_p2_blocked = 0;
std::vector<uint32_t> g_p2_blocked_hashes;
int64_t gcl_noop(void*) { return 0; }
struct { uint32_t hash, pad; void* fn; } g_noop_entry{0, 0, reinterpret_cast<void*>(&gcl_noop)};
void note_blocked(uint32_t h) {
    ++g_p2_blocked;
    if (std::find(g_p2_blocked_hashes.begin(), g_p2_blocked_hashes.end(), h) == g_p2_blocked_hashes.end() && g_p2_blocked_hashes.size() < 64) {
        g_p2_blocked_hashes.push_back(h);
        logf("camtwin: P2 pass blocked script command %06X", h);
    }
}
void hooked_gcldisp(SafetyHookContext& ctx) {
    if (!g_p2_updating || !g_cam_twin) return;
    auto* entry = reinterpret_cast<unsigned char*>(ctx.rdi);
    auto* fn = *reinterpret_cast<unsigned char**>(entry + 8);
    if (fn == g_base + 0x07E930) return;                                  // chara (filtered by the chara lookup hook)
    if (fn >= g_base + 0x0A8000 && fn < g_base + 0x0A8400) return;        // the interpreter's own built-ins (if, ...)
    note_blocked(*reinterpret_cast<uint32_t*>(entry));
    ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_entry);
}
// GM_GetCharaID 0x0767C0(hash) -> the chara's command function. Called from the "chara" command
// (return address 0x07E942) during P2's pass, anything but the camera chara (0x06C4F0) gets a no-op.
SafetyHookInline g_charaid_hook;
int64_t chara_noop(uint32_t, uint32_t) { return 0; }
void* hooked_charaid(uint32_t h) {
    void* fn = g_charaid_hook.call<void*>(h);
    if (g_p2_updating && g_cam_twin && fn && fn != g_base + 0x06C4F0 &&
        __builtin_return_address(0) == g_base + 0x07E942) {
        note_blocked(0x1000000 | h);
        return reinterpret_cast<void*>(&chara_noop);
    }
    return fn;
}

// ---- guards see the nearer player (guardnear 1, default on) --------------------------------------
// Guards locate "the player" through the vec4s at 0x16E9AE0..0x16E9B10 (written by the player's
// update; P2's copy is kept in the per-player swap buffer). Around each guard update (0x138AF0,
// position at actor+0x60) the block holds the values of whichever player is nearer that guard.
// Deterministic (positions only), so lockstep-safe.
bool g_guard_near = true;
SafetyHookInline g_guard_hook;
uint64_t g_guard_calls = 0, g_guard_p2 = 0;
size_t saved_offset(uint32_t rva) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { if (gl.rva == rva) return o; o += gl.size; }
    return SIZE_MAX;
}
void hooked_guard(unsigned char* actor) {
    static const size_t off = saved_offset(0x16E9AE0);
    if (!g_guard_near || !g_p2 || off == SIZE_MAX) { g_guard_hook.call<void>(actor); return; }
    ++g_guard_calls;
    float g[3], a[3], b[3];
    std::memcpy(g, actor + 0x60, 12);
    std::memcpy(a, g_base + 0x16E9AE0, 12);
    std::memcpy(b, g_p2_saved.globals + off, 12);
    auto d2 = [&](const float* q) { float x = q[0] - g[0], y = q[1] - g[1], z = q[2] - g[2]; return x * x + y * y + z * z; };
    if (!(d2(b) < d2(a))) { g_guard_hook.call<void>(actor); return; }
    ++g_guard_p2;
    unsigned char keep[0x30];
    std::memcpy(keep, g_base + 0x16E9AE0, 0x30);
    std::memcpy(g_base + 0x16E9AE0, g_p2_saved.globals + off, 0x30);
    g_guard_hook.call<void>(actor);
    std::memcpy(g_base + 0x16E9AE0, keep, 0x30);
}

// Turn the director's slot 1 on or off: enable word (player slot data 0x15522A0 + 0x530, +0x304),
// director state flags (+0xC04 from [0x1540C40]; 0x10 = skip this slot, 0x01 = pick a camera again).
void cam_slot1_set(bool on) {
    auto* st = at<unsigned char*>(0x1540C40);
    at<uint32_t>(0x1552AD4) = on ? 1 : 0;
    if (!st) return;
    auto& fl = *reinterpret_cast<uint32_t*>(st + 0xBD0 + 0xC04);
    fl = on ? ((fl & ~0x10u) | 0x01u) : (fl | 0x10u);
}

// Per-slot viewport setup 0x0759C0(slot, interp state, chosen camera, state, x), called by the
// director for each enabled slot (slot 0 = the main screen, slot 1 = a picture-in-picture box).
// camtwin: slot 1 only runs its camera choice (both copies, so it stays in lockstep) and draws
// nothing; with camview 1 the main screen is set up from slot 1's choice (P2's zone camera).
bool g_cam_view_p2 = false;
SafetyHookInline g_slotview_hook;
uint64_t hooked_slotview(int slot, unsigned char* interp, unsigned char* chosen, unsigned char* st, uint64_t x) {
    return g_slotview_hook.call<uint64_t>(slot, interp, chosen, st, x);   // diagnostic pass-through
}

// camview 1, render-only: the frame is drawn by the level-11 static actor (0x084C90 -> 0x085400),
// last in the tick. Right before it, the main view (slot 0) is set up again from slot 1's director
// block with the game's own 0x0759C0; after the draw, everything that setup changed is put back, so
// no actor ever sees P2's view and the tick stays identical to the host's. What the setup writes is
// learned by diffing all of .data around it for the first frames (then only those ranges are
// saved and restored); the director's slot blocks and the twin camera object are saved whole.
SafetyHookInline g_render_hook;
std::vector<uint32_t> g_rv_full;                        // .data snapshot (learning frames)
std::vector<std::pair<uint32_t, uint32_t>> g_rv_ranges; // learned .data ranges (offset, length), 64-byte granules
std::vector<unsigned char> g_rv_saved;
int g_rv_learn = 0;   // config "viewlearn N": learn the ranges over N frames (diagnostic, slow frames)
void rv_default_ranges() {   // learned on the Plant roof: 15521C0+40 1552280+340 17D75C0+80
    if (!g_rv_ranges.empty()) return;
    g_rv_ranges = {{0x15521C0 - kDataRva, 0x40}, {0x1552280 - kDataRva, 0x340}, {0x17D75C0 - kDataRva, 0x80}};
}
uint64_t g_rv_frames = 0;
void rv_add_range(uint32_t off) {
    off &= ~63u;
    for (auto& r : g_rv_ranges) if (off >= r.first && off < r.first + r.second) return;
    for (auto& r : g_rv_ranges) if (off == r.first + r.second) { r.second += 64; return; }
    g_rv_ranges.emplace_back(off, 64);
}
uint64_t hooked_render(void* a) {
    auto* dir = at<unsigned char*>(0x1540C40);
    unsigned char* b1 = dir ? dir + 0x40 + 0xBD0 : nullptr;
    unsigned char* c1 = b1 ? *reinterpret_cast<unsigned char**>(b1 + 0xBB0) : nullptr;
    if (!(g_cam_twin && g_cam_view_p2 && g_p2 && c1 && cam_registered(c1) && *reinterpret_cast<int*>(c1 + 0xA4) == 1))
        return g_render_hook.call<uint64_t>(a);
    unsigned char dsave[0x40 + 2 * 0xBD0]; std::memcpy(dsave, dir, sizeof dsave);
    unsigned char csave[0x150]; std::memcpy(csave, c1 - 0x40, sizeof csave);
    auto* data = g_base + kDataRva;
    bool learn = g_rv_learn > 0;
    if (!learn) rv_default_ranges();
    if (learn) { g_rv_full.resize(kDataSize / 4); std::memcpy(g_rv_full.data(), data, g_rv_full.size() * 4); }
    else {
        size_t n = 0; for (auto& r : g_rv_ranges) n += r.second;
        g_rv_saved.resize(n); n = 0;
        for (auto& r : g_rv_ranges) { std::memcpy(g_rv_saved.data() + n, data + r.first, r.second); n += r.second; }
    }
    g_slotview_hook.call<uint64_t>(0, b1 + 0x990, c1, b1 + 0xAA0, *reinterpret_cast<uint64_t*>(b1 + 0xBC8));
    if (learn) {
        auto* live = reinterpret_cast<const uint32_t*>(data);
        for (size_t i = 0; i < g_rv_full.size(); ++i) if (live[i] != g_rv_full[i]) rv_add_range(static_cast<uint32_t>(i * 4));
    }
    uint64_t r = g_render_hook.call<uint64_t>(a);
    // put back what the view setup changed (the draw's own writes stay)
    if (learn) {
        for (auto& rg : g_rv_ranges) std::memcpy(data + rg.first, reinterpret_cast<unsigned char*>(g_rv_full.data()) + rg.first, rg.second);
        if (--g_rv_learn == 0) {
            std::string l; char b[32]; size_t tot = 0;
            for (auto& rg : g_rv_ranges) { std::snprintf(b, sizeof b, " %06X+%X", kDataRva + rg.first, rg.second); l += b; tot += rg.second; }
            logf("camview: view setup writes %zu ranges, %zu bytes:%s", g_rv_ranges.size(), tot, l.c_str());
            g_rv_full.clear(); g_rv_full.shrink_to_fit();
        }
    } else {
        size_t n = 0;
        for (auto& rg : g_rv_ranges) { std::memcpy(data + rg.first, g_rv_saved.data() + n, rg.second); n += rg.second; }
    }
    std::memcpy(dir, dsave, sizeof dsave);
    std::memcpy(c1 - 0x40, csave, sizeof csave);
    ++g_rv_frames;
    return r;
}

// Camera director L7:0x074F60. camtwin: slot 1 is switched on only while the director runs, so
// it picks P2's camera every tick but the renderer never sees the slot (no picture-in-picture box).
SafetyHookInline g_director_hook;
void hooked_director(unsigned char* actor) {
    if (!g_cam_twin || !g_p2) { g_director_hook.call<void>(actor); return; }
    uint32_t old = at<uint32_t>(0x1552AD4);
    auto& fl = *reinterpret_cast<uint32_t*>(actor + 0x40 + 0xBD0 + 0xBC4);
    if (fl & 0x10) fl = (fl & ~0x10u) | 0x01u;
    // Slot 1 is not told to pick again when its camera is released (e.g. P2's first-person camera
    // after R1): ask for a new pick whenever the chosen camera is no longer requested.
    auto* c1 = *reinterpret_cast<unsigned char**>(actor + 0x40 + 0xBD0 + 0xBB0);
    if (!c1 || !cam_registered(c1) || *reinterpret_cast<int*>(c1 + 0x2C) == 0) fl |= 0x01u;
    at<uint32_t>(0x1552AD4) = 1;
    g_director_hook.call<void>(actor);
    at<uint32_t>(0x1552AD4) = old;
}

Value cam_slots_value() {
    Value v = Value::object();
    auto* st = at<unsigned char*>(0x1540C40);
    if (!st) return v;
    for (int slot = 0; slot < 2; ++slot) {
        Value sv = Value::object();
        auto* chosen = *reinterpret_cast<unsigned char**>(st + slot * 0xBD0 + 0xBF0);
        char b[96];
        if (chosen) { std::snprintf(b, sizeof b, "%06X", *reinterpret_cast<uint32_t*>(chosen + 0x9C)); sv.set("chosen", std::string(b)); }
        Value layers = Value::array();
        for (int layer = 0; layer < 10; ++layer) {
            std::string line;
            for (auto* c = *reinterpret_cast<unsigned char**>(st + slot * 0xBD0 + layer * 0x110 + 0x40 + 0x30); c; c = *reinterpret_cast<unsigned char**>(c + 0x30)) {
                std::snprintf(b, sizeof b, "%s%06X%s", line.empty() ? "" : " ", *reinterpret_cast<uint32_t*>(c + 0x9C), *reinterpret_cast<int*>(c + 0x2C) ? "*" : "");
                line += b;
                if (line.size() > 200) break;
            }
            if (!line.empty()) { std::snprintf(b, sizeof b, "L%d: ", layer); layers.push(Value(std::string(b) + line)); }
        }
        sv.set("layers", layers);
        v.set(slot ? "slot1" : "slot0", sv);
    }
    v.set("twins", static_cast<double>(g_twins_made));
    v.set("redirects", static_cast<double>(g_twin_redirects));
    v.set("enabled", g_cam_twin);
    v.set("viewP2", g_cam_view_p2);
    v.set("guardCalls", static_cast<double>(g_guard_calls));
    v.set("guardP2", static_cast<double>(g_guard_p2));
    v.set("viewFrames", static_cast<double>(g_rv_frames));
    v.set("viewRanges", static_cast<double>(g_rv_ranges.size()));
    v.set("p2Blocked", static_cast<double>(g_p2_blocked));
    { char b[32]; std::snprintf(b, sizeof b, "%08X %08X", *reinterpret_cast<uint32_t*>(st + 0xC04), *reinterpret_cast<uint32_t*>(st + 0xBD0 + 0xC04)); v.set("flags", std::string(b)); }
    return v;
}

void cw_unwrap_all() {
    for (auto& [actor, orig] : g_dir_orig) {
        uint64_t cur; std::memcpy(&cur, actor + 8, 8);
        if (cur == reinterpret_cast<uint64_t>(&dir_thunk)) std::memcpy(actor + 8, &orig, 8);
    }
    g_dir_orig.clear(); g_dir_p1mem.clear(); g_dir_p2mem.clear();
    for (auto& [actor, orig] : g_cw_orig) {
        uint64_t cur; std::memcpy(&cur, actor + 8, 8);
        if (cur == reinterpret_cast<uint64_t>(&cw_thunk)) std::memcpy(actor + 8, &orig, 8);
    }
    g_cw_orig.clear();
}

void cw_pre_tick() {   // (re)wrap matching actors; forget actors whose pointer the game changed
    if (g_cam_follow_p2 && g_cam_follow_mode != 3 && g_cam_follow_mode != 6 && g_cam_follow_mode != 7) {
        // The active camera: [0xAA9F78] points 0x130 bytes into it, a level-7 object with update
        // 0x06B5F0 (the same kind the player init creates through 0x06BAF0; a table of them is at
        // 0x1540CE0). Wrap only that one; unwrap any other when the active camera changes.
        // Wrap every camera object in the camera table (count [0x1540CD8], entries at 0x1540CE0
        // pointing 0x40 bytes into level-7 objects with update 0x06B5F0): the active one follows
        // P2, and the others (presets / zones that take over as the player moves) see P2 too.
        if (!g_p2) { cw_unwrap_all(); return; }
        std::vector<unsigned char*> want;
        int n = at<int>(0x1540CD8);
        for (int i = 0; i < n && i < 64; ++i) {
            auto* inner = reinterpret_cast<unsigned char**>(g_base + 0x1540CE0)[i];
            if (inner) want.push_back(inner - 0x40);
        }
        for (auto it = g_cw_orig.begin(); it != g_cw_orig.end();) {
            uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
            bool still = cur == reinterpret_cast<uint64_t>(&cw_thunk);
            bool wanted = std::find(want.begin(), want.end(), it->first) != want.end();
            if (still && !wanted) { std::memcpy(it->first + 8, &it->second, 8); still = false; }
            it = still ? std::next(it) : g_cw_orig.erase(it);
        }
        // the camera director(s) at level 7 (experimental, camfollow 2 only: desynced in testing)
        if (g_cam_follow_mode >= 2)
        for (auto it = g_dir_orig.begin(); it != g_dir_orig.end();) {
            uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
            if (cur == reinterpret_cast<uint64_t>(&dir_thunk)) { ++it; continue; }
            g_dir_p1mem.erase(it->first); g_dir_p2mem.erase(it->first); it = g_dir_orig.erase(it);
        }
        for (auto* p = g_cam_follow_mode >= 2 ? *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + 7 * 0x78) : nullptr; p; p = *reinterpret_cast<unsigned char**>(p)) {
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            if (upd == reinterpret_cast<uint64_t>(g_base) + 0x074F60 && !g_dir_orig.count(p)) {
                g_dir_orig[p] = upd;
                uint64_t t = reinterpret_cast<uint64_t>(&dir_thunk); std::memcpy(p + 8, &t, 8);
            }
        }
        for (unsigned char* cam : want) {
            if (g_cw_orig.count(cam)) continue;
            uint64_t upd; std::memcpy(&upd, cam + 8, 8);
            if (upd == reinterpret_cast<uint64_t>(g_base) + 0x06B5F0) {
                g_cw_orig[cam] = upd;
                uint64_t t = reinterpret_cast<uint64_t>(&cw_thunk); std::memcpy(cam + 8, &t, 8);
            }
        }
        return;
    }
    if (g_cw_level < 0) return;
    for (auto it = g_cw_orig.begin(); it != g_cw_orig.end();) {
        uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
        it = cur == reinterpret_cast<uint64_t>(&cw_thunk) ? std::next(it) : g_cw_orig.erase(it);
    }
    int match = 0;
    for (int lvl = 0; lvl < 12; ++lvl) {
        if (g_cw_level != 99 && lvl != g_cw_level) continue;
        auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + lvl * 0x78);
        for (int k = 0; p && k < 2000; ++k) {
            if (g_cw_orig.count(p)) { ++match; p = *reinterpret_cast<unsigned char**>(p); continue; }
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            uint32_t u = upd > reinterpret_cast<uint64_t>(g_base) ? static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)) : 0;
            bool player = u == kPlayerUpdateRva;
            if (upd && upd != reinterpret_cast<uint64_t>(&cw_thunk) && !player && u != 0x0AAA20 && (!g_cw_upd || u == g_cw_upd)) {
                if (g_cw_nth < 0 || match == g_cw_nth) {
                    g_cw_orig[p] = upd;
                    uint64_t t = reinterpret_cast<uint64_t>(&cw_thunk); std::memcpy(p + 8, &t, 8);
                }
                ++match;
            }
            p = *reinterpret_cast<unsigned char**>(p);
        }
    }
}

void register_methods(coopbridge::Server& s) {
    s.Register("cam.wrap", [](const Value& p) {   // level 0..11, 99 = all levels, -1 = off; upd = one RVA (hex) or 0
        cw_unwrap_all();
        g_cw_level = static_cast<int>(p.get("level").asNumber(-1));
        g_cw_upd = static_cast<uint32_t>(std::stoul(p.get("upd").asString("0"), nullptr, 16));
        g_cw_nth = static_cast<int>(p.get("nth").asNumber(-1));
        g_cam_follow_p2 = false;
        Value v = Value::object(); v.set("level", static_cast<double>(g_cw_level)); return v;
    });
    s.Register("cam.follow", [](const Value& p) {
        cw_unwrap_all(); g_cw_level = -1;
        g_cam_follow_p2 = p.get("p2").asBool(true);
        Value v = Value::object(); v.set("followP2", g_cam_follow_p2); return v;
    });
    s.Register("cam.slots", [](const Value& p) {
        if (!p.get("twin").isNull()) g_cam_twin = p.get("twin").asBool(false);
        if (p.get("fix").asBool(false)) { g_twin_fix_once = true; g_twin_drift_logs = 0; }
        if (!p.get("view").isNull()) g_cam_view_p2 = p.get("view").asBool(false);
        if (!p.get("slot1").isNull()) cam_slot1_set(p.get("slot1").asBool(false));
        return cam_slots_value();
    });
    s.Register("cam.list", [](const Value&) {
        Value v = Value::array();
        for (auto& [actor, orig] : g_cw_orig) { char b[48]; std::snprintf(b, sizeof b, "%p %08llX", static_cast<void*>(actor), static_cast<unsigned long long>(orig - reinterpret_cast<uint64_t>(g_base))); v.push(Value(std::string(b))); }
        return v;
    });
    s.Register("p2.spawn", p2_spawn);
    s.Register("p2.state", [](const Value&) {
        Value v = Value::object();
        v.set("p1", pos_value(at<unsigned char*>(kPlayerWorkRva)));
        v.set("p2", pos_value(g_p2));
        v.set("p2Updates", static_cast<double>(g_p2_updates));
        auto* pad1 = reinterpret_cast<uint16_t*>(g_base + kPad1Rva);
        char b[64]; std::snprintf(b, sizeof b, "%08X dir %u flags %u", *reinterpret_cast<uint32_t*>(pad1 + 2), pad1[8], pad1[9]);
        v.set("pad1", b);
        return v;
    });
    s.Register("p2.pad", [](const Value& p) {
        const Value& b = p.get("buttons");
        uint32_t buttons = b.isString() ? static_cast<uint32_t>(std::stoul(b.str(), nullptr, 16)) : static_cast<uint32_t>(b.asNumber(0));
        auto byte = [&](const char* k) { return static_cast<uint32_t>(p.get(k).asNumber(128)) & 0xFF; };
        g_p2_buttons.store(buttons);
        g_p2_sticks.store(byte("rx") | (byte("ry") << 8) | (byte("lx") << 16) | (byte("ly") << 24));
        g_p2_pad_left.store(static_cast<int>(p.get("frames").asNumber(30)));
        Value v = Value::object(); v.set("ok", true); return v;
    });
    s.Register("p2.poke", [](const Value& p) {   // test aid: write a u32 into P2's work at an offset
        if (!g_p2) throw coopbridge::Error(-32000, "no P2");
        uint32_t off = static_cast<uint32_t>(std::stoul(p.get("off").asString("0"), nullptr, 16));
        if (off + 4 > 0x14D0) throw coopbridge::Error(-32602, "offset outside the player work");
        uint32_t val = static_cast<uint32_t>(std::stoul(p.get("u32").asString("0"), nullptr, 16));
        uint32_t old; std::memcpy(&old, g_p2 + off, 4); std::memcpy(g_p2 + off, &val, 4);
        Value v = Value::object(); char b[16]; std::snprintf(b, sizeof b, "%08X", old); v.set("old", b); return v;
    });
    s.Register("p2.view", [](const Value& p) {   // 0 off, 1 P2 every frame, 2 also block position, 3 P2 on odd frames
        g_view = static_cast<int>(p.get("mode").asNumber(0));
        Value v = Value::object(); v.set("mode", static_cast<double>(g_view)); return v;
    });
    s.Register("mem.w32", [](const Value& p) {   // debug: write a u32 at an rva (runs on the game thread, in Pump)
        uint32_t rva = static_cast<uint32_t>(std::stoul(p.get("rva").asString("0"), nullptr, 16));
        uint32_t val = static_cast<uint32_t>(std::stoul(p.get("u32").asString("0"), nullptr, 16));
        if (rva < kDataRva || rva + 4 > kDataRva + kDataSize) throw coopbridge::Error(-32602, "rva outside .data");
        uint32_t old = at<uint32_t>(rva); at<uint32_t>(rva) = val;
        Value v = Value::object(); char b[16]; std::snprintf(b, sizeof b, "%08X", old); v.set("old", b); return v;
    });
    s.Register("diag.shared", [](const Value& p) {
        g_sh_p1.clear(); g_sh_p2.clear();
        g_sh_ticks = static_cast<int>(p.get("ticks").asNumber(8));
        Value v = Value::object(); v.set("ok", true); return v;
    });
    s.Register("diag.p1update", [](const Value& p) {
        g_p1_diag_updates = static_cast<int>(p.get("count").asNumber(1));
        Value v = Value::object(); v.set("ok", true); return v;
    });
}

// ---- per frame ----------------------------------------------------------------------------------
void copy_name(char (&dst)[17], const unsigned char* src) {
    std::memcpy(dst, src, 16); dst[16] = 0;
    for (char& c : dst) if (c && (c < 0x20 || c > 0x7E)) c = '?';
}

void sample(bool force) {
    auto* blk = state_block();
    if (!blk) return;
    char resident[17], area[17];
    copy_name(resident, blk + 0x1C);
    copy_name(area, blk + 0x2C);
    bool area_changed = std::strcmp(area, g_last_area) != 0;
    if (!force && !area_changed) return;
    if (area_changed) {
        logf("area %s -> %s (resident %s)", g_last_area[0] ? g_last_area : "-", area, resident);
        std::memcpy(g_last_area, area, sizeof area);
    }
    int32_t ipos[3]; std::memcpy(ipos, blk + 0xE8, sizeof ipos);
    int16_t health; std::memcpy(&health, blk + 0xFA, 2);
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    if (work) {
        float pos[3]; std::memcpy(pos, work + 0x60, sizeof pos);
        if (g_p2) {
            float p2[3]; std::memcpy(p2, g_p2 + 0x60, sizeof p2);
            logf("frame %llu area %s player %.1f %.1f %.1f (block %d %d %d) health %d | P2 %.1f %.1f %.1f",
                 static_cast<unsigned long long>(g_frames), area, pos[0], pos[1], pos[2], ipos[0], ipos[1], ipos[2], health, p2[0], p2[1], p2[2]);
        } else {
            logf("frame %llu area %s player %.1f %.1f %.1f (block %d %d %d) health %d",
                 static_cast<unsigned long long>(g_frames), area, pos[0], pos[1], pos[2], ipos[0], ipos[1], ipos[2], health);
        }
    } else {
        logf("frame %llu area %s no player", static_cast<unsigned long long>(g_frames), area);
    }
}

// ---- network link (experiment) ------------------------------------------------------------------
// Each frame, after the actor tick, send the local player's pad-0 entry (buttons, edges, the
// camera-relative direction, sticks) and position over UDP; the other copy writes that pad entry
// into pad slot 1 for its P2 and, if P2 drifts more than `snap` units from the sent position,
// moves P2 there. Config: plugins/mgs2coop_net.txt ("listen PORT", "peer IP PORT", "snap UNITS",
// "view N", "autospawn 0|1"); no file, no networking.
#pragma pack(push, 1)
struct NetPacket {
    uint32_t magic;          // 'M2C1'
    uint32_t seq;
    uint64_t frame;
    char area[16];
    uint8_t has_player, pad_[3];
    float pos[3];
    uint8_t pad0[0x28];
};
#pragma pack(pop)
constexpr uint32_t kNetMagic = 0x3143324D;
SOCKET g_sock = INVALID_SOCKET;
sockaddr_in g_peer{};
bool g_net = false, g_auto_spawn = true, g_bginput = false;
int g_trace_frames = 0;          // see "determinism trace" below
bool g_fixed_time = false;       // see "deterministic time" below
int g_autostart = 0;
int g_ls_role = 0;               // lockstep: 0 off, 1 host (P1 local), 2 guest (P2 local); see "lockstep" below
int g_ls_delay = 3, g_ls_spawn_tick = 60;
std::wstring g_plugin_dir;
float g_snap_dist = 300.0f;
uint32_t g_tx_seq = 0;
uint64_t g_tx = 0, g_rx = 0, g_rx_bad = 0, g_snaps = 0;
NetPacket g_remote{};
ULONGLONG g_remote_ms = 0;
uint32_t g_p2_prev_buttons = 0;
float g_last_err = 0;
int g_p1_frames = 0;
unsigned char* g_p1_last_work = nullptr;
int g_spawn_cooldown = 0;
std::string g_net_info = "off";

bool remote_fresh() { return g_remote_ms && GetTickCount64() - g_remote_ms < 500; }

void net_load_config(const std::wstring& dir) {
    g_plugin_dir = dir;
    FILE* f = _wfopen((dir + L"\\mgs2coop_net.txt").c_str(), L"r");
    if (!f) return;
    char line[256]; int listen = 0; char ip[64] = "127.0.0.1"; int peer = 0;
    while (std::fgets(line, sizeof line, f)) {
        int v; char a[64]; float fl;
        if (std::sscanf(line, "listen %d", &v) == 1) listen = v;
        else if (std::sscanf(line, "peer %63s %d", a, &v) == 2) { std::strncpy(ip, a, sizeof ip - 1); peer = v; }
        else if (std::sscanf(line, "snap %f", &fl) == 1) g_snap_dist = fl;
        else if (std::sscanf(line, "view %d", &v) == 1) g_view = v;
        else if (std::sscanf(line, "autospawn %d", &v) == 1) g_auto_spawn = v != 0;
        else if (std::sscanf(line, "trace %d", &v) == 1) g_trace_frames = v;
        else if (std::sscanf(line, "fixedtime %d", &v) == 1) g_fixed_time = v != 0;
        else if (std::sscanf(line, "autostart %d", &v) == 1) g_autostart = v;
        else if (std::sscanf(line, "lockstep %63s", a) == 1) g_ls_role = std::strcmp(a, "host") == 0 ? 1 : std::strcmp(a, "guest") == 0 ? 2 : 0;
        else if (std::sscanf(line, "delay %d", &v) == 1) g_ls_delay = v;
        else if (std::sscanf(line, "spawntick %d", &v) == 1) g_ls_spawn_tick = v;
        else if (std::sscanf(line, "camtwin %d", &v) == 1) g_cam_twin = v != 0;
        else if (std::sscanf(line, "camview %d", &v) == 1) g_cam_view_p2 = v != 0;
        else if (std::sscanf(line, "viewlearn %d", &v) == 1) g_rv_learn = v;
        else if (std::sscanf(line, "fpsound %d", &v) == 1) g_fp_sound = v != 0;
        else if (std::sscanf(line, "guardnear %d", &v) == 1) g_guard_near = v != 0;
        else if (std::sscanf(line, "soundsync %d", &v) == 1) g_snd_sync = v != 0;
        else if (std::sscanf(line, "camfollow %d", &v) == 1) { g_cam_follow_p2 = v != 0; g_cam_follow_mode = v; }
        else if (std::sscanf(line, "bginput %d", &v) == 1 && v) {
            g_bginput = true;   // also: keep the window-active flag set every frame (see hooked_frame)
            // Two copies on one PC: the pad update (0x0AC160) only runs when the window-active
            // flag [[0x13D5280]+0x94C] is set (gate 0x0481E0, only caller 0x0AC173). Make the gate
            // return 1 so an unfocused copy still takes (injected) input.
            static const unsigned char gate[] = {0x48, 0x8B, 0x0D, 0x99, 0xD0, 0x38, 0x01, 0x33, 0xC0, 0x48, 0x85, 0xC9};
            static const unsigned char patch[] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
            if (std::memcmp(g_base + 0x0481E0, gate, sizeof gate) == 0) {
                DWORD old = 0;
                VirtualProtect(g_base + 0x0481E0, sizeof patch, PAGE_EXECUTE_READWRITE, &old);
                std::memcpy(g_base + 0x0481E0, patch, sizeof patch);
                VirtualProtect(g_base + 0x0481E0, sizeof patch, old, &old);
                FlushInstructionCache(GetCurrentProcess(), g_base + 0x0481E0, sizeof patch);
                logf("net: background input on (pad gate 0x0481E0 patched)");
            } else {
                logf("net: pad gate bytes differ; background input not enabled");
            }
        }
    }
    std::fclose(f);
    if (!listen || !peer) { g_net_info = "config incomplete"; return; }
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in me{}; me.sin_family = AF_INET; me.sin_port = htons(static_cast<u_short>(listen)); me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (std::strcmp(ip, "127.0.0.1") != 0) me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (g_sock == INVALID_SOCKET || bind(g_sock, reinterpret_cast<sockaddr*>(&me), sizeof me) != 0) { g_net_info = "bind failed"; return; }
    u_long nb = 1; ioctlsocket(g_sock, FIONBIO, &nb);
    g_peer.sin_family = AF_INET; g_peer.sin_port = htons(static_cast<u_short>(peer)); inet_pton(AF_INET, ip, &g_peer.sin_addr);
    g_net = true;
    char b[160]; std::snprintf(b, sizeof b, "listen %d, peer %s:%d, snap %.0f, view %d, autospawn %d", listen, ip, peer, g_snap_dist, g_view, g_auto_spawn);
    g_net_info = b;
}

void net_receive() {
    NetPacket pk;
    for (int i = 0; i < 64; ++i) {
        int n = recv(g_sock, reinterpret_cast<char*>(&pk), sizeof pk, 0);
        if (n <= 0) break;
        if (n != sizeof pk || pk.magic != kNetMagic) { ++g_rx_bad; continue; }
        ++g_rx;
        g_remote = pk;
        g_remote_ms = GetTickCount64();
    }
}

void net_send() {
    NetPacket pk{};
    pk.magic = kNetMagic; pk.seq = ++g_tx_seq; pk.frame = g_frames;
    if (auto* blk = state_block()) std::memcpy(pk.area, blk + 0x2C, 16);
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    pk.has_player = work ? 1 : 0;
    if (work) std::memcpy(pk.pos, work + 0x60, 12);
    std::memcpy(pk.pad0, g_base + 0x167D710, 0x28);
    sendto(g_sock, reinterpret_cast<const char*>(&pk), sizeof pk, 0, reinterpret_cast<const sockaddr*>(&g_peer), sizeof g_peer);
    ++g_tx;
}

bool same_area_as_remote() {
    auto* blk = state_block();
    return blk && std::memcmp(blk + 0x2C, g_remote.area, 16) == 0;
}

// P2's pad slot from the remote player's pad 0 (edges recomputed locally); neutral when stale.
void net_fill_p2_pad() {
    unsigned char* pad1 = g_base + kPad1Rva;
    if (remote_fresh() && g_remote.has_player && same_area_as_remote()) {
        std::memcpy(pad1, g_remote.pad0, 0x28);
    } else {
        static const unsigned char neutral[0x28] = {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0x80, 0x80, 0x80, 0x80};
        std::memcpy(pad1, neutral, 0x28);
    }
    uint32_t b; std::memcpy(&b, pad1 + 4, 4);
    uint32_t press = b & ~g_p2_prev_buttons, release = g_p2_prev_buttons & ~b;
    std::memcpy(pad1 + 8, &press, 4); std::memcpy(pad1 + 0xC, &release, 4);
    g_p2_prev_buttons = b;
}

void net_correct_p2() {
    if (!g_p2 || !remote_fresh() || !g_remote.has_player || !same_area_as_remote()) return;
    float p[3]; std::memcpy(p, g_p2 + 0x60, 12);
    float dx = p[0] - g_remote.pos[0], dz = p[2] - g_remote.pos[2];
    g_last_err = std::sqrt(dx * dx + dz * dz);
    if (g_last_err > g_snap_dist) {
        std::memcpy(g_p2 + 0x60, g_remote.pos, 12);
        ++g_snaps;
    }
}

void net_auto_spawn() {
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    if (work != g_p1_last_work) { g_p1_last_work = work; g_p1_frames = 0; }
    if (work) ++g_p1_frames;
    if (g_spawn_cooldown > 0) { --g_spawn_cooldown; return; }
    if (!g_auto_spawn || g_p2 || !work || g_p1_frames < 180) return;
    if (!remote_fresh() || !g_remote.has_player || !same_area_as_remote()) return;
    if (at<uint32_t>(0x167D734) & 0x103) return;   // local input still locked (level start, menus)
    try {
        Value args = Value::object(); args.set("diagUpdates", 0.0);
        p2_spawn(args);
        logf("net: auto-spawned P2 for the remote player");
    } catch (const std::exception& e) {
        logf("net: auto-spawn failed: %s", e.what());
        g_spawn_cooldown = 600;
    }
}

void register_net_methods(coopbridge::Server& s) {
    s.Register("net.state", [](const Value&) {
        Value v = Value::object();
        v.set("info", g_net_info);
        v.set("tx", static_cast<double>(g_tx)); v.set("rx", static_cast<double>(g_rx)); v.set("rxBad", static_cast<double>(g_rx_bad));
        v.set("remoteFresh", remote_fresh());
        char area[17] = {}; std::memcpy(area, g_remote.area, 16); v.set("remoteArea", std::string(area));
        Value rp = Value::array(); for (float f : g_remote.pos) rp.push(Value(static_cast<double>(f)));
        v.set("remotePos", rp);
        v.set("remoteFrame", static_cast<double>(g_remote.frame));
        v.set("p2", pos_value(g_p2));
        v.set("p1", pos_value(at<unsigned char*>(kPlayerWorkRva)));
        v.set("err", static_cast<double>(g_last_err));
        v.set("snaps", static_cast<double>(g_snaps));
        v.set("frame", static_cast<double>(g_frames));
        return v;
    });
    s.Register("net.config", [](const Value& p) {
        if (p.find("snap")) g_snap_dist = static_cast<float>(p.get("snap").asNumber(300));
        if (p.find("autospawn")) g_auto_spawn = p.get("autospawn").asBool(true);
        Value v = Value::object(); v.set("snap", static_cast<double>(g_snap_dist)); v.set("autospawn", g_auto_spawn); return v;
    });
}

// ---- determinism trace (diagnostic) -------------------------------------------------------------
// Config "trace N": for N frames after each area change, write one line per frame to
// plugins/mgs2coop_trace.txt: frames since the area change, the state block's frame counter
// (+0x138), then for every live actor "level:update RVA:hash", where the hash (FNV-1a) covers the
// offsets and bits of the plausible float values in the actor's first 0x600 bytes (positions,
// angles, timers; heap pointers read as floats are tiny and are skipped).
int g_trace_left = 0, g_trace_n = 0;
FILE* g_trace = nullptr;
char g_trace_area[17] = {};

// Bytes of an actor to fingerprint: heap actors carry their block size in the dword before them
// (GV_NewActor's size rounded up, e.g. 0x14D0 -> 0x1500); actors inside the game image (the pad
// actor in .data, next to the raw pad and keyboard state) only contribute their header.
uint32_t actor_span(const unsigned char* a) {
    if (a >= g_base && a < g_base + 0x018A5000) return 0x38;
    uint32_t sz; std::memcpy(&sz, a - 4, 4);
    if (sz < 0x38 || sz > 0x200000) return 0x38;
    return sz < 0x600 ? sz : 0x600;
}

uint32_t actor_hash(const unsigned char* a) {
    uint32_t h = 2166136261u;
    uint32_t span = actor_span(a);
    for (uint32_t o = 0x38; o + 4 <= span; o += 4) {
        float f; std::memcpy(&f, a + o, 4);
        float m = std::fabs(f);
        if (!(m >= 1e-3f && m < 1e7f)) continue;
        uint32_t bits; std::memcpy(&bits, &f, 4);
        for (uint32_t v : {o, bits}) for (int i = 0; i < 4; ++i) { h ^= (v >> (i * 8)) & 0xFF; h *= 16777619u; }
    }
    return h;
}

void trace_frame() {
    auto* blk = state_block();
    if (!blk || !g_trace_frames) return;
    if (std::memcmp(blk + 0x2C, g_trace_area, 16) != 0) {
        std::memcpy(g_trace_area, blk + 0x2C, 16);
        g_trace_left = g_trace_frames; g_trace_n = 0;
        if (!g_trace) g_trace = _wfopen((g_plugin_dir + L"\\mgs2coop_trace.txt").c_str(), L"w");
        if (g_trace) std::fprintf(g_trace, "# area %.16s\n", g_trace_area);
    }
    if (g_trace_left <= 0 || !g_trace) return;
    --g_trace_left;
    uint32_t fc; std::memcpy(&fc, blk + 0x138, 4);
    std::fprintf(g_trace, "%d %u", g_trace_n++, fc);
    std::fprintf(g_trace, " f%X", at<uint32_t>(0x167D734));   // pad 0 flags (0x02: input locked, e.g. briefing)
    for (int lvl = 0; lvl < 12; ++lvl) {
        unsigned char* hdr = g_base + 0x1674DA0 + lvl * 0x78;
        auto* p = *reinterpret_cast<unsigned char**>(hdr);
        for (int k = 0; p && k < 2000; ++k) {
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            if (upd) {
                if (MEMORY_BASIC_INFORMATION mbi{}; VirtualQuery(p, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                    reinterpret_cast<unsigned char*>(mbi.BaseAddress) + mbi.RegionSize >= p + actor_span(p))
                    std::fprintf(g_trace, " %d:%llX:%08X", lvl, static_cast<unsigned long long>(upd - reinterpret_cast<uint64_t>(g_base)), actor_hash(p));
            }
            p = *reinterpret_cast<unsigned char**>(p);
        }
    }
    std::fputc('\n', g_trace);
    if (g_trace_left == 0) std::fflush(g_trace);
}

// ---- deterministic time and start (diagnostic) --------------------------------------------------
// The engine's refresh counter [0x15520F8] is advanced in 0x00F290 (after each actor tick) by the
// number of display refreshes that passed (0, 1, 2...); the time daemon L0:0x084C30 turns it into
// the per-tick delta [0x15520FC] that drives the clock at state block +0x138, and about 70 other
// places read it. "fixedtime 1": before each tick, set it to start + ticks, i.e. exactly one per tick.
// "autostart N": on a VR mission briefing (pad 0 flags 0x02 with a player present), press confirm
// in pad 0 exactly N ticks after the player first exists, so two copies start on the same tick.
uint32_t g_ft_base = 0; uint64_t g_ft_ticks = 0; bool g_ft_init = false;
unsigned char* g_as_work = nullptr; int g_as_ticks = 0; bool g_as_done = false;

unsigned char* g_ft_work = nullptr;
void fixed_time_pre_tick() {
    if (!g_fixed_time) return;
    // Restart from the same value whenever a new player actor appears (stage start or restart):
    // loading takes a different number of ticks in each copy, the player's arrival does not.
    if (auto* work = at<unsigned char*>(kPlayerWorkRva); work != g_ft_work) {
        g_ft_work = work;
        if (work) {
            g_ft_base = 1000000; g_ft_ticks = 0; g_ft_init = true;
            at<uint32_t>(0x1552108) = g_ft_base;   // the time daemon's previous value: first delta is exactly 1
        }
    }
    if (!g_ft_init) return;
    at<uint32_t>(0x15520F8) = g_ft_base + static_cast<uint32_t>(++g_ft_ticks);
}

void autostart_pre_tick() {
    if (!g_autostart) return;
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    if (work != g_as_work) { g_as_work = work; g_as_ticks = 0; g_as_done = false; }
    if (!work || g_as_done) return;
    ++g_as_ticks;
    if (g_as_ticks == g_autostart) {
        // Writing pad 0 directly does not reach the briefing; use mgs2coop_re.asi's raw-report
        // injection (the same path the bots use), 6 pad updates of confirm.
        using Inject = void (*)(uint32_t, uint32_t, int);
        HMODULE re = GetModuleHandleW(L"mgs2coop_re.asi");
        auto inject = re ? reinterpret_cast<Inject>(GetProcAddress(re, "mgs2coop_raw_inject")) : nullptr;
        if (inject) inject(0x00980000, 0x80808080, 6);
        logf("autostart: confirm injected %d ticks after the player appeared (flags %08X, %s)", g_autostart,
             at<uint32_t>(0x167D734), inject ? "via mgs2coop_re" : "mgs2coop_re.asi not found");
        g_as_done = true;
    }
}

// ---- lockstep (experiment) ----------------------------------------------------------------------
// Both copies simulate the same world: the host's player is P1 (pad 0) and the guest's player is
// P2 (pad 1) in BOTH copies. Tick T counts from the moment a player actor appears (an "epoch":
// stage start or restart; the clock is pinned to it by fixedtime). Right after the pad actor
// L0:0x0AAA20 has read the real pad (entry of 0x0AB020), the local pad-0 entry is captured and
// scheduled for tick T + delay, sent to the peer (with the previous 7 ticks' inputs, against
// loss), and the inputs for tick T are written into pad 0 / pad 1 (input fields only, the game's
// own pad flags at +0x24 are kept). If the peer's input for T has not arrived, the game thread
// waits for it. P2 is spawned on the same tick in both copies. After each tick both copies hash
// all actors (minus the two clock actors) and compare hashes: the first mismatch is a desync.
constexpr uint32_t kLsMagic = 0x314C324D;   // 'M2L1'
constexpr int kRing = 512;
constexpr size_t kIn = 0x24;                // pad entry input fields
#pragma pack(push, 1)
struct LsPacket {
    uint32_t magic, epoch, first_tick;
    uint8_t count, fp_have, pad_[2];
    uint32_t fp_tick, fp;
    uint32_t clock0;          // host: state block clock (+0x138) at the start of this epoch
    unsigned char e[8][kIn];
    uint32_t snd_first;       // host: agreed sound state for ticks snd_first .. snd_first + snd_count - 1
    uint8_t snd_count, spad_[3];
    struct { uint32_t block[16]; uint32_t ch[8]; } snd[8];
};
#pragma pack(pop)
struct InSlot { uint32_t epoch, tick; bool have; unsigned char e[kIn]; };
struct FpSlot { uint32_t epoch, tick; bool have; uint32_t fp; };

// ---- agreed sound state ---------------------------------------------------------------------------
// The sound engine updates its status block (0x153F620, handed out by 0x05D790; +4 = playing bits,
// +0x10 + ch*4 = per-stream commands written by the game) and the channel states (0x16EB030 +
// ch*0x74, +0x24 read by 0x6464B0) in real time, and game logic waits on them (e.g. the stream
// actor 0x081DD0 at area changes). Two copies see a sound end on different ticks. In lockstep the
// host samples the block and channel states 0..7 at the start of each tick, uses the sample itself
// and sends it; the guest waits for the host's sample of the same tick. During the tick the game
// reads a shadow block holding the sample; its own writes go through to the real block after the
// tick (except the status word); the bits 0x05D740 sets when a sound starts are mirrored at once.
struct SndSample { uint32_t block[16]; uint32_t ch[8]; };
struct SndSlot { uint32_t epoch, tick; bool have; SndSample s; };
SndSlot g_snd_local[kRing], g_snd_remote[kRing];
SndSample g_snd_cur{};
alignas(16) uint32_t g_snd_shadow[64], g_snd_start[64];
bool g_snd_active = false;
SafetyHookInline g_sndblk_hook, g_sndch_hook, g_sndset_hook;
InSlot g_ls_local[kRing], g_ls_remote[kRing];
FpSlot g_fp_local[kRing], g_fp_remote[kRing];
uint32_t g_ls_epoch = 0, g_ls_T = 0;
bool g_ls_active = false, g_ls_dead = false;
unsigned char* g_ls_work = nullptr;
uint64_t g_ls_stalls = 0, g_ls_stall_ms = 0, g_ls_fp_checked = 0, g_ls_rx = 0, g_ls_tx = 0;
int64_t g_ls_desync = -1;
uint64_t g_ls_mismatches = 0, g_ls_match_run = 0; int g_ls_relogs = 0;
uint32_t g_ls_clock0 = 0; bool g_ls_have_clock0 = false;
uint32_t g_ls_remote_max = 0;
LsPacket g_ls_last{};
SafetyHookInline g_padpost_hook;
const unsigned char kNeutral[kIn] = {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0x80, 0x80, 0x80, 0x80};

// Fingerprint parts per tick, logged by each copy at the first desync so the two logs can be compared.
struct FpParts { uint32_t tick, actors, rng0, rng1, block, p1, p2, guard, snd; uint32_t lv[12]; uint16_t cnt[12]; std::vector<uint32_t> list[12]; };
FpParts g_fp_parts[kRing];
void ls_log_parts(uint32_t tick) {
    for (uint32_t t = tick >= 2 ? tick - 2 : 0; t <= tick; ++t) {
        const FpParts& f = g_fp_parts[t % kRing];
        if (f.tick != t) continue;
        logf("lockstep: parts tick %u: actors %08X rng %08X %08X block %08X p1 %08X p2 %08X guard %08X", t, f.actors, f.rng0, f.rng1, f.block, f.p1, f.p2, f.guard);
        char lv[400] = {}; size_t n = 0;
        for (int i = 0; i < 12 && n < sizeof lv - 24; ++i) n += std::snprintf(lv + n, sizeof lv - n, " L%d:%u/%08X", i, f.cnt[i], f.lv[i]);
        logf("lockstep:   levels tick %u:%s", t, lv);
        logf("lockstep:   sound tick %u: %08X", t, f.snd);
        if (t == tick)
            for (int i = 0; i < 12; ++i) {
                if (f.list[i].empty() || f.list[i].size() > 40) continue;
                std::string l; char b[12];
                for (auto u : f.list[i]) { std::snprintf(b, sizeof b, " %06X", u); l += b; }
                logf("lockstep:   L%d tick %u:%s", i, t, l.c_str());
            }
    }
}
uint32_t fnv(const void* p, size_t n) { uint32_t h = 2166136261u; auto* b = static_cast<const unsigned char*>(p); for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; } return h; }

void ls_check_fp(uint32_t tick) {
    FpSlot& a = g_fp_local[tick % kRing]; FpSlot& b = g_fp_remote[tick % kRing];
    if (!a.have || !b.have || a.epoch != g_ls_epoch || b.epoch != g_ls_epoch || a.tick != tick || b.tick != tick) return;
    ++g_ls_fp_checked;
    if (a.fp != b.fp) {
        ++g_ls_mismatches;
        if (g_ls_desync < 0 || (g_ls_match_run >= 60 && g_ls_relogs < 10)) {
            if (g_ls_desync >= 0) ++g_ls_relogs;
            logf("lockstep: DESYNC at epoch %u tick %u (local %08X, remote %08X)%s", g_ls_epoch, tick, a.fp, b.fp,
                 g_ls_desync >= 0 ? " after a matching stretch" : "");
            if (g_ls_desync < 0) g_ls_desync = tick;
            ls_log_parts(tick);
        }
        g_ls_match_run = 0;
    } else {
        if (g_ls_desync >= 0 && g_ls_match_run == 0) logf("lockstep: in step again at tick %u (%llu mismatching ticks so far)", tick, static_cast<unsigned long long>(g_ls_mismatches));
        ++g_ls_match_run;
    }
}

void ls_receive() {
    LsPacket pk;
    for (int i = 0; i < 256; ++i) {
        int n = recv(g_sock, reinterpret_cast<char*>(&pk), sizeof pk, 0);
        if (n <= 0) break;
        if (n != sizeof pk || pk.magic != kLsMagic || pk.count > 8) continue;
        ++g_ls_rx;
        if (pk.epoch != g_ls_epoch || !g_ls_active) continue;   // the peer resends while it waits
        if (g_ls_role == 2 && !g_ls_have_clock0) { g_ls_clock0 = pk.clock0; g_ls_have_clock0 = true; }
        for (int k = 0; k < pk.count; ++k) {
            uint32_t t = pk.first_tick + k;
            InSlot& s = g_ls_remote[t % kRing];
            s.epoch = pk.epoch; s.tick = t; s.have = true; std::memcpy(s.e, pk.e[k], kIn);
            if (t > g_ls_remote_max) g_ls_remote_max = t;
        }
        for (int k = 0; k < pk.snd_count && k < 8; ++k) {
            uint32_t t = pk.snd_first + k;
            SndSlot& x = g_snd_remote[t % kRing];
            x.epoch = pk.epoch; x.tick = t; x.have = true; std::memcpy(&x.s, &pk.snd[k], sizeof x.s);
        }
        if (pk.fp_have) {
            FpSlot& f = g_fp_remote[pk.fp_tick % kRing];
            f.epoch = pk.epoch; f.tick = pk.fp_tick; f.have = true; f.fp = pk.fp;
            ls_check_fp(pk.fp_tick);
        }
    }
}

void ls_send() {
    sendto(g_sock, reinterpret_cast<const char*>(&g_ls_last), sizeof g_ls_last, 0, reinterpret_cast<const sockaddr*>(&g_peer), sizeof g_peer);
    ++g_ls_tx;
}

void ls_build_packet(uint32_t newest_tick) {
    LsPacket& pk = g_ls_last;
    pk = LsPacket{};
    pk.magic = kLsMagic; pk.epoch = g_ls_epoch; pk.clock0 = g_ls_clock0;
    uint32_t first = newest_tick >= 7 ? newest_tick - 7 : 0;
    while (first <= newest_tick) {   // only ticks we actually have
        const InSlot& s = g_ls_local[first % kRing];
        if (s.have && s.epoch == g_ls_epoch && s.tick == first) break;
        ++first;
    }
    pk.first_tick = first;
    for (uint32_t t = first; t <= newest_tick && pk.count < 8; ++t) std::memcpy(pk.e[pk.count++], g_ls_local[t % kRing].e, kIn);
    if (g_ls_role == 1 && g_snd_sync) {   // the host's sound samples up to the current tick
        uint32_t sf = g_ls_T >= 7 ? g_ls_T - 7 : 0;
        while (sf <= g_ls_T) { const SndSlot& x = g_snd_local[sf % kRing]; if (x.have && x.epoch == g_ls_epoch && x.tick == sf) break; ++sf; }
        pk.snd_first = sf;
        for (uint32_t t = sf; t <= g_ls_T && pk.snd_count < 8; ++t) {
            const SndSlot& x = g_snd_local[t % kRing];
            if (!(x.have && x.epoch == g_ls_epoch && x.tick == t)) break;
            std::memcpy(&pk.snd[pk.snd_count++], &x.s, sizeof x.s);
        }
    }
    if (g_ls_T > 0) {
        const FpSlot& f = g_fp_local[(g_ls_T - 1) % kRing];
        if (f.have && f.epoch == g_ls_epoch) { pk.fp_have = 1; pk.fp_tick = f.tick; pk.fp = f.fp; }
    }
}

// Write an input entry (an unfiltered direct-pad entry) into a pad, recomputing the edges against
// the pad's previous buttons. With filter, apply what the pad update (0x0AC180..) does to pad 0
// for its flags at +0x24: 0x103 -> no buttons, centred sticks (0x20: demo buttons from 0x17DBB10
// instead, else type 2); otherwise 0x04/0x08 AND the masks at 0x17DBB20/24, 0x20 ORs 0x17DBB10.
uint32_t g_ls_prev_buttons[3];   // what lockstep last wrote into the direct pad, pad 0, pad 1
void ls_apply(unsigned char* pad, const unsigned char* in, bool filter, int slot) {
    // Edges against what lockstep wrote last tick: the pad's own +4 already holds this copy's
    // real local input from the pad update that just ran.
    uint32_t prev = g_ls_prev_buttons[slot], flags, b, sticks; uint16_t type;
    std::memcpy(&flags, pad + 0x24, 4);
    std::memcpy(&b, in + 4, 4); std::memcpy(&sticks, in + 0x14, 4); std::memcpy(&type, in, 2);
    if (filter && !(flags & 0x1000)) {
        uint32_t demo = at<uint32_t>(0x17DBB10);
        if (flags & 0x103) { b = 0; sticks = 0x80808080; if (flags & 0x20) b = demo; else type = 2; }
        else {
            if (flags & 0x04) b &= at<uint32_t>(0x17DBB20);
            if (flags & 0x08) b &= at<uint32_t>(0x17DBB24);
            if (flags & 0x20) b |= demo;
        }
    }
    uint32_t press = b & ~prev, release = prev & ~b;
    g_ls_prev_buttons[slot] = b;
    std::memcpy(pad, &type, 2);
    std::memcpy(pad + 4, &b, 4); std::memcpy(pad + 8, &press, 4); std::memcpy(pad + 0xC, &release, 4);
    std::memcpy(pad + 0x10, in + 0x10, 4);          // direction word and its flags
    std::memcpy(pad + 0x14, &sticks, 4);
    std::memcpy(pad + 0x18, in + 0x18, kIn - 0x18); // pressure bytes
}

// Runs inside the pad actor, right after the real pad was read for this tick.
void* hooked_sndblk() {   // 0x05D790: the sound status block
    if (g_snd_active && g_ls_active) return g_snd_shadow;
    return g_base + 0x153F620;
}
uint32_t hooked_sndch(int ch) {   // 0x6464B0: channel state
    if (g_snd_active && g_ls_active && ch >= 0 && ch < 8) return g_snd_cur.ch[ch];
    return g_sndch_hook.call<uint32_t>(ch);
}
void hooked_sndset(uint32_t id) {   // 0x05D740: a sound starts; it sets bits in the real status word
    g_sndset_hook.call<void>(id);
    if (g_snd_active && g_ls_active) {
        uint32_t add = 0x80000000u, top = id & 0xFF000000u;
        if (top == 0xF1000000u) add |= 0x1000; else if (top == 0xF3000000u) add |= 0x2000;
        g_snd_shadow[1] |= add;
    }
}
// P2's stick follows P2's camera (guest with camview): the pad parser 0x0AC520 adds the stick
// rotation [0x167D894] to every direction; the director sets it from slot 0's chosen camera only
// (flags +0xA0: bit 11 -> [cam+0x92] + 0x800; bit 9 -> the same, kept in [0x1540DE0] when the
// camera's layer > 4; bit 10 -> the kept value; else 0). The guest swaps that rotation for one
// computed the same way from slot 1's camera before its input is sent, so both copies get the
// same (already rotated) input.
int g_p2_rot_keep = 0;
int p2_cam_rotation(int fallback) {
    auto* dir = at<unsigned char*>(0x1540C40);
    auto* c1 = dir ? *reinterpret_cast<unsigned char**>(dir + 0x40 + 0xBD0 + 0xBB0) : nullptr;
    if (!c1 || !cam_registered(c1)) return fallback;
    uint32_t fl = *reinterpret_cast<uint32_t*>(c1 + 0xA0);
    int ang = *reinterpret_cast<int16_t*>(c1 + 0x92) + 0x800;
    if (fl & (1u << 11)) return ang;
    if (fl & (1u << 9)) { if (*reinterpret_cast<int*>(c1 + 0xA8) > 4) g_p2_rot_keep = ang; return ang; }
    if (fl & (1u << 10)) return g_p2_rot_keep;
    g_p2_rot_keep = 0;
    return 0;
}
void p2_stick_rotate(unsigned char* e) {
    uint16_t d; std::memcpy(&d, e + 0x10, 2);
    if (d > 0xFFF) return;   // no direction
    int rot0 = at<int>(0x167D894), rot1 = p2_cam_rotation(rot0);
    d = static_cast<uint16_t>((d - rot0 + rot1) & 0xFFF);
    std::memcpy(e + 0x10, &d, 2);
}
void ls_pads() {
    uint32_t T = g_ls_T;
    unsigned char* pad0 = g_base + 0x167D710;
    unsigned char* pad1 = g_base + kPad1Rva;
    ls_receive();
    // 1. capture local input for T + delay, send
    uint32_t sched = T + static_cast<uint32_t>(g_ls_delay);
    InSlot& mine = g_ls_local[sched % kRing];
    // The input is the unfiltered direct pad (pad 0 is already filtered by the game's pad flags,
    // e.g. zeroed during the VR briefing, which reads the direct pad).
    mine.epoch = g_ls_epoch; mine.tick = sched; mine.have = true; std::memcpy(mine.e, g_base + 0x167D7B0, kIn);
    if (g_ls_role == 2 && g_cam_twin && g_cam_view_p2 && g_p2) p2_stick_rotate(mine.e);
    if (g_snd_sync) {   // this copy's real sound state at the start of tick T (only the host's is used)
        SndSlot& x = g_snd_local[T % kRing];
        x.epoch = g_ls_epoch; x.tick = T; x.have = true;
        std::memcpy(x.s.block, g_base + 0x153F620, sizeof x.s.block);
        for (int ch = 0; ch < 8; ++ch) x.s.ch[ch] = at<uint32_t>(0x16EB054 + ch * 0x74);
    }
    ls_build_packet(sched);
    ls_send();
    // 2. inputs for T: local (neutral before the delay has passed), remote (wait for it)
    const unsigned char* local = kNeutral;
    if (T >= static_cast<uint32_t>(g_ls_delay)) {
        const InSlot& l = g_ls_local[T % kRing];
        if (l.have && l.epoch == g_ls_epoch && l.tick == T) local = l.e;
    }
    const unsigned char* remote = kNeutral;
    if (T >= static_cast<uint32_t>(g_ls_delay) && !g_ls_dead) {
        ULONGLONG t0 = GetTickCount64(), last_send = t0;
        bool waited = false;
        for (;;) {
            ls_receive();
            const InSlot& r = g_ls_remote[T % kRing];
            if (r.have && r.epoch == g_ls_epoch && r.tick == T) { remote = r.e; break; }
            ULONGLONG now = GetTickCount64();
            // Until the peer's first input of this epoch arrives (it may still be loading), wait up to
            // 5 minutes; after that, 10 s without input means the peer is gone.
            ULONGLONG limit = g_ls_remote_max == 0 ? 300000 : 10000;
            if (now - t0 > limit) { g_ls_dead = true; logf("lockstep: no input from the peer for %llu s at tick %u; continuing alone", limit / 1000, T); break; }
            if (now - last_send >= 15) { ls_send(); last_send = now; }
            waited = true;
            Sleep(1);
        }
        if (waited) { ++g_ls_stalls; g_ls_stall_ms += GetTickCount64() - t0; }
    }
    // 2b. the agreed sound state for T: the host's own sample; the guest waits for the host's
    if (g_snd_sync) {
        const SndSample* agreed = &g_snd_local[T % kRing].s;
        if (g_ls_role == 2 && !g_ls_dead) {
            ULONGLONG t0 = GetTickCount64(), last_send = t0;
            for (;;) {
                ls_receive();
                const SndSlot& x = g_snd_remote[T % kRing];
                if (x.have && x.epoch == g_ls_epoch && x.tick == T) { agreed = &x.s; break; }
                ULONGLONG now = GetTickCount64();
                if (now - t0 > (g_ls_remote_max == 0 ? 300000u : 10000u)) { g_ls_dead = true; logf("lockstep: no sound state from the host at tick %u; continuing alone", T); break; }
                if (now - last_send >= 15) { ls_send(); last_send = now; }
                Sleep(1);
            }
        }
        g_snd_cur = *agreed;
        std::memcpy(g_snd_shadow, g_base + 0x153F620, sizeof g_snd_shadow);
        std::memcpy(g_snd_shadow, g_snd_cur.block, sizeof g_snd_cur.block);
        std::memcpy(g_snd_start, g_snd_shadow, sizeof g_snd_start);
        g_snd_active = true;
    }
    // 3. host's input -> pad 0 (and the direct pad), guest's input -> pad 1
    const unsigned char* host = g_ls_role == 1 ? local : remote;
    const unsigned char* guest = g_ls_role == 1 ? remote : local;
    ls_apply(g_base + 0x167D7B0, host, false, 0);
    ls_apply(pad0, host, true, 1);
    ls_apply(pad1, guest, false, 2);
}

void hooked_padpost(void* a, void* b) {   // 0x0AB020, called by the pad actor right after the pad update
    if (g_ls_role && g_ls_active && g_sock != INVALID_SOCKET) ls_pads();
    g_padpost_hook.call<void>(a, b);
}

void ls_pre_tick() {
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    if (work != g_ls_work) {
        g_ls_work = work;
        if (work) {
            ++g_ls_epoch; g_ls_T = 0; g_ls_active = true; g_ls_dead = false; g_ls_desync = -1; g_ls_match_run = 0; g_ls_relogs = 0; g_ls_remote_max = 0;
            std::memset(g_ls_local, 0, sizeof g_ls_local); std::memset(g_ls_remote, 0, sizeof g_ls_remote);
            std::memset(g_fp_local, 0, sizeof g_fp_local); std::memset(g_fp_remote, 0, sizeof g_fp_remote);
            std::memset(g_ls_prev_buttons, 0, sizeof g_ls_prev_buttons);
            logf("lockstep: epoch %u starts (%s, delay %d)", g_ls_epoch, g_ls_role == 1 ? "host" : "guest", g_ls_delay);
            // The state block clock drifted while loading (a different number of ticks in each
            // copy); the guest takes the host's value before running tick 0.
            g_ls_have_clock0 = false;
            if (g_ls_role == 1) {
                g_ls_clock0 = at<unsigned char*>(kStateBlockPtrRva) ? *reinterpret_cast<uint32_t*>(state_block() + 0x138) : 0;
                g_ls_have_clock0 = true;
                ls_build_packet(0); ls_send();
            } else {
                ULONGLONG t0 = GetTickCount64();
                while (!g_ls_have_clock0 && GetTickCount64() - t0 < 300000) { ls_receive(); Sleep(1); }
                if (g_ls_have_clock0) *reinterpret_cast<uint32_t*>(state_block() + 0x138) = g_ls_clock0;
                logf("lockstep: guest clock set to the host's %u after %llu ms", g_ls_clock0, GetTickCount64() - t0);
            }
        } else {
            g_ls_active = false;
        }
    }
    if (g_ls_active && g_ls_T == static_cast<uint32_t>(g_ls_spawn_tick) && !g_p2) {
        try {
            Value args = Value::object(); args.set("diagUpdates", 0.0);
            p2_spawn(args);
            logf("lockstep: P2 spawned at tick %u", g_ls_T);
        } catch (const std::exception& e) { logf("lockstep: P2 spawn failed at tick %u: %s", g_ls_T, e.what()); }
    }
}

void l8_thunk(unsigned char* actor);
extern std::map<unsigned char*, uint64_t> g_l8_orig;
void c7_thunk(unsigned char* actor);
extern std::map<unsigned char*, uint64_t> g_c7_orig;
void snd_write_through() {
    if (!g_snd_active) return;
    auto* real = reinterpret_cast<uint32_t*>(g_base + 0x153F620);
    for (int i = 0; i < 64; ++i)
        if (i != 1 && g_snd_shadow[i] != g_snd_start[i]) { real[i] = g_snd_shadow[i]; g_snd_start[i] = g_snd_shadow[i]; }
}
void ls_post_tick() {
    if (!g_ls_active) { g_snd_active = false; return; }
    snd_write_through();
    // Desync fingerprint: simulation state only (raw actor memory also holds rendered text and
    // glyph buffers that legitimately differ between copies): which actors exist per level, both
    // RNG seeds, the state block's first 0x200 bytes, and the positions of both players and of
    // every actor running the guard update seen in VR (L6:0x138AF0, position at +0x60).
    uint32_t h = 2166136261u;
    auto mix = [&h](const void* p, size_t n) { auto* b = static_cast<const unsigned char*>(p); for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; } };
    uint32_t lvh[12]; uint16_t lvc[12];
    FpParts& parts = g_fp_parts[g_ls_T % kRing];
    for (auto& l : parts.list) l.clear();
    for (int lvl = 0; lvl < 12; ++lvl) {
        lvh[lvl] = 2166136261u; lvc[lvl] = 0;
        auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + lvl * 0x78);
        for (int k = 0; p && k < 2000; ++k) {
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            if (upd == reinterpret_cast<uint64_t>(&cw_thunk)) {   // a camera-wrapped actor: report its real update
                auto it = g_cw_orig.find(p); if (it != g_cw_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&dir_thunk)) {
                auto it = g_dir_orig.find(p); if (it != g_dir_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&l8_thunk)) {
                auto it = g_l8_orig.find(p); if (it != g_l8_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&c7_thunk)) {
                auto it = g_c7_orig.find(p); if (it != g_c7_orig.end()) upd = it->second;
            }
            uint32_t u = upd ? static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)) : 0;
            bool clock = (lvl == 0 && u == 0x084C30) || (lvl == 11 && u == 0x084C90);
            if (upd && !clock) {
                mix(&lvl, 4); mix(&u, 4);
                for (int b = 0; b < 4; ++b) { lvh[lvl] ^= (u >> (8 * b)) & 0xFF; lvh[lvl] *= 16777619u; }
                ++lvc[lvl];
                parts.list[lvl].push_back(u);
                if (lvl == 6 && u == 0x138AF0) mix(p + 0x60, 12);
            }
            p = *reinterpret_cast<unsigned char**>(p);
        }
    }
    parts.tick = g_ls_T; parts.actors = h;
    std::memcpy(parts.lv, lvh, sizeof lvh); std::memcpy(parts.cnt, lvc, sizeof lvc);
    {   // diagnostic only (not in the hash): sound status word and channel states, written in real time
        uint32_t sh = 2166136261u;
        auto mixs = [&sh](uint32_t v) { for (int b = 0; b < 4; ++b) { sh ^= (v >> (8 * b)) & 0xFF; sh *= 16777619u; } };
        if (g_snd_active) { mixs(g_snd_shadow[1]); for (int ch = 0; ch < 8; ++ch) mixs(g_snd_cur.ch[ch]); }
        else { mixs(at<uint32_t>(0x153F624)); for (int ch = 0; ch < 16; ++ch) mixs(at<uint32_t>(0x16EB054 + ch * 0x74)); }
        parts.snd = sh;
    }
    parts.rng0 = at<uint32_t>(0x85278C); parts.rng1 = at<uint32_t>(0x16CB9C4);
    parts.block = state_block() ? fnv(state_block(), 0x200) : 0;
    parts.p1 = at<unsigned char*>(kPlayerWorkRva) ? fnv(at<unsigned char*>(kPlayerWorkRva) + 0x60, 12) : 0;
    parts.p2 = g_p2 ? fnv(g_p2 + 0x60, 12) : 0;
    parts.guard = 0;
    mix(g_base + 0x85278C, 4); mix(g_base + 0x16CB9C4, 4);
    mix(g_base + 0x1540048, 8);   // game-status word (the camera director writes bit 0x40)
    if (auto* blk = state_block()) mix(blk, 0x200);
    if (auto* w = at<unsigned char*>(kPlayerWorkRva)) mix(w + 0x60, 12);
    if (g_p2) mix(g_p2 + 0x60, 12);
    if (g_fp_sound) mix(&parts.snd, 4);   // config "fpsound 1" (diagnostic): flag real-time sound state differences too
    FpSlot& f = g_fp_local[g_ls_T % kRing];
    f.epoch = g_ls_epoch; f.tick = g_ls_T; f.have = true; f.fp = h;
    ls_check_fp(g_ls_T);
    ++g_ls_T;
}

void register_ls_methods(coopbridge::Server& s) {
    s.Register("dual.ranges", [](const Value&) {   // the .data qwords the view pass changes, as rva ranges
        Value v = Value::array();
        uint32_t start = 0, prev = 0; bool open = false;
        for (auto& [q, val] : g_dual_p2data) {
            uint32_t rva = kDataRva + q * 8;
            if (open && rva - prev > 0x40) { char b[40]; std::snprintf(b, sizeof b, "%08X+%X", start, prev + 8 - start); v.push(Value(std::string(b))); open = false; }
            if (!open) { start = rva; open = true; }
            prev = rva;
        }
        if (open) { char b[40]; std::snprintf(b, sizeof b, "%08X+%X", start, prev + 8 - start); v.push(Value(std::string(b))); }
        return v;
    });
    s.Register("ls.state", [](const Value&) {
        Value v = Value::object();
        v.set("role", g_ls_role == 1 ? "host" : g_ls_role == 2 ? "guest" : "off");
        v.set("active", g_ls_active); v.set("dead", g_ls_dead);
        v.set("epoch", static_cast<double>(g_ls_epoch)); v.set("tick", static_cast<double>(g_ls_T));
        v.set("remoteMaxTick", static_cast<double>(g_ls_remote_max));
        v.set("stalls", static_cast<double>(g_ls_stalls)); v.set("stallMs", static_cast<double>(g_ls_stall_ms));
        v.set("fpChecked", static_cast<double>(g_ls_fp_checked)); v.set("desyncTick", static_cast<double>(g_ls_desync)); v.set("mismatches", static_cast<double>(g_ls_mismatches));
        v.set("rx", static_cast<double>(g_ls_rx)); v.set("tx", static_cast<double>(g_ls_tx));
        v.set("p1", pos_value(at<unsigned char*>(kPlayerWorkRva))); v.set("p2", pos_value(g_p2));
        v.set("dualPasses", static_cast<double>(g_dual_passes)); v.set("dualKilled", static_cast<double>(g_dual_killed));
        v.set("dualDataQwords", static_cast<double>(g_dual_p2data.size()));
        v.set("cam6Shown", static_cast<double>(g_c6_shown)); v.set("cam6Changed", static_cast<double>(g_c6_changed.size()));
        return v;
    });
}

// ---- dual camera pass (camfollow 3) ------------------------------------------------------------
// The camera subsystem (level-7 camera objects 0x06B5F0 and the director 0x074F60) runs normally
// in the tick, with P1, exactly as on the other copy. After the tick (and the desync fingerprint),
// a view pass runs those actors again with P2's player values and the subsystem's own "P2 state":
// their memory and every .data dword the previous view pass changed. Actors the pass creates are
// destroyed again at once. What the pass leaves stays in place for this frame's rendering, and
// everything is put back to the P1 state at the start of the next tick, so the game only ever sees
// the P1 run.
std::vector<uint64_t> g_dual_snap;                       // .data before the view pass (P1 state)
std::map<unsigned char*, std::vector<unsigned char>> g_dual_p1mem, g_dual_p2mem;
bool g_dual_pending = false;

bool is_cam_actor(uint32_t u) { return u == 0x06B5F0 || u == 0x074F60; }

void dual_restore() {   // start of tick: put the P1 state back
    if (!g_dual_pending) return;
    auto* data = reinterpret_cast<uint64_t*>(g_base + kDataRva);
    for (auto& [q, v] : g_dual_p2data) data[q] = g_dual_snap[q];
    for (auto& [a, m] : g_dual_p1mem) std::memcpy(a + 0x38, m.data(), m.size());
    g_dual_pending = false;
}

void dual_pass() {
    if (!g_p2) return;
    // camera actors at level 7, in list order
    std::vector<std::pair<unsigned char*, uint64_t>> cams;
    std::vector<unsigned char*> before;
    for (int lvl = 0; lvl < 12; ++lvl)
        for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + lvl * 0x78); p; p = *reinterpret_cast<unsigned char**>(p)) {
            before.push_back(p);
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            if (lvl == 7 && upd && is_cam_actor(static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)))) cams.push_back({p, upd});
        }
    if (cams.empty()) return;
    size_t nq = kDataSize / 8;
    g_dual_snap.resize(nq);
    auto* data = reinterpret_cast<uint64_t*>(g_base + kDataRva);
    std::memcpy(g_dual_snap.data(), data, nq * 8);
    // actor memory: save P1, load P2 (first pass: start from P1)
    g_dual_p1mem.clear();
    for (auto& [a, upd] : cams) {
        uint32_t span; std::memcpy(&span, a - 4, 4);
        if (span < 0x38 || span > 0x10000) continue;
        auto& m1 = g_dual_p1mem[a]; m1.assign(a + 0x38, a + span);
        auto it = g_dual_p2mem.find(a);
        if (it != g_dual_p2mem.end() && it->second.size() == m1.size()) std::memcpy(a + 0x38, it->second.data(), it->second.size());
    }
    for (auto& [q, v] : g_dual_p2data) data[q] = v;
    // P2 as "the player"
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, g_p2_saved.globals + o, gl.size); o += gl.size; }
    if (auto* blk = state_block()) std::memcpy(blk + 0xE8, g_p2_saved.block + 0xE8, 0x18);
    for (auto& [a, upd] : cams) {
        uint64_t cur; std::memcpy(&cur, a + 8, 8);
        if (cur != upd) continue;   // destroyed or replaced meanwhile
        reinterpret_cast<void (*)(unsigned char*)>(upd)(a);
    }
    // destroy actors the pass created
    std::sort(before.begin(), before.end());
    std::vector<unsigned char*> born;
    for (int lvl = 0; lvl < 12; ++lvl)
        for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + lvl * 0x78); p; p = *reinterpret_cast<unsigned char**>(p))
            if (!std::binary_search(before.begin(), before.end(), p)) born.push_back(p);
    for (auto* p : born) {
        uint64_t upd; std::memcpy(&upd, p + 8, 8);
        if (upd) reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8D40)(p);   // GV_DestroyActorQuick
        ++g_dual_killed;
    }
    // remember P2 state; P1 state comes back at the start of the next tick
    for (auto& [a, m1] : g_dual_p1mem) {
        uint32_t span; std::memcpy(&span, a - 4, 4);
        g_dual_p2mem[a].assign(a + 0x38, a + span);
    }
    for (auto it = g_dual_p2mem.begin(); it != g_dual_p2mem.end();)
        it = g_dual_p1mem.count(it->first) ? std::next(it) : g_dual_p2mem.erase(it);
    for (size_t q = 0; q < nq; ++q) if (data[q] != g_dual_snap[q]) g_dual_p2data[static_cast<uint32_t>(q)] = data[q];
    g_dual_pending = true;
    ++g_dual_passes;
}

// camfollow 4: run the view pass inside the tick, right after level 7 (just before the first
// level-8 actor runs), so the frame is set up from P2's camera; restore the P1 state right after
// the tick, before the desync fingerprint.
std::map<unsigned char*, uint64_t> g_l8_orig;
bool g_l8_done = false;
void l8_thunk(unsigned char* actor) {
    auto it = g_l8_orig.find(actor);
    if (it == g_l8_orig.end()) return;
    if (!g_l8_done) { g_l8_done = true; dual_pass(); }
    reinterpret_cast<void (*)(unsigned char*)>(it->second)(actor);
}
void l8_wrap() {
    for (auto it = g_l8_orig.begin(); it != g_l8_orig.end();) {
        uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
        it = cur == reinterpret_cast<uint64_t>(&l8_thunk) ? std::next(it) : g_l8_orig.erase(it);
    }
    if (!g_l8_orig.empty()) return;
    for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + 8 * 0x78); p; p = *reinterpret_cast<unsigned char**>(p)) {
        uint64_t upd; std::memcpy(&upd, p + 8, 8);
        if (!upd) continue;
        g_l8_orig[p] = upd;
        uint64_t t = reinterpret_cast<uint64_t>(&l8_thunk); std::memcpy(p + 8, &t, 8);
        break;
    }
}

// camfollow 5 (owner's idea): keep the game's camera for P1 and shift it by (P2 - P1) for this
// copy's view: the current camera's eye (view+0x90) and target (view+0xA0), view = [0xAA9F78].
// Shifted after the tick (and the desync fingerprint), put back before the next tick.
unsigned char* g_shift_view = nullptr;
float g_shift_saved[2][3];
void cam_shift_apply() {
    g_shift_view = nullptr;
    auto* view = at<unsigned char*>(0xAA9F78);
    auto* w = at<unsigned char*>(kPlayerWorkRva);
    if (!view || !w || !g_p2) return;
    float p1[3], p2[3]; std::memcpy(p1, w + 0x60, 12); std::memcpy(p2, g_p2 + 0x60, 12);
    float d[3] = {p2[0] - p1[0], p2[1] - p1[1], p2[2] - p1[2]};
    for (int k = 0; k < 2; ++k) {
        float* v = reinterpret_cast<float*>(view + (k == 0 ? 0x90 : 0xA0));
        std::memcpy(g_shift_saved[k], v, 12);
        for (int i = 0; i < 3; ++i) v[i] += d[i];
    }
    g_shift_view = view;
}
void cam_shift_restore() {
    if (!g_shift_view) return;
    std::memcpy(g_shift_view + 0x90, g_shift_saved[0], 12);
    std::memcpy(g_shift_view + 0xA0, g_shift_saved[1], 12);
    g_shift_view = nullptr;
}

// camfollow 6: P2's own camera. The player init creates a camera object per player index
// (0x06BAF0, id 0x72EF36 + index; work+0xD28 points 0x40 into it). On this copy, P2's camera
// object updates with P2's player values (wrapped like the camfollow 1 objects), and after the tick
// (after the desync fingerprint) it is made the current camera with the game's own 0x014090; every
// .data qword that call changed is put back before the next tick, so the game never sees it.
std::vector<uint64_t> g_c6_snap;
bool g_c6_pending = false;
void cam6_restore() {
    if (!g_c6_pending) return;
    auto* data = reinterpret_cast<uint64_t*>(g_base + kDataRva);
    for (uint32_t q : g_c6_changed) data[q] = g_c6_snap[q];
    g_c6_pending = false;
}
void cam6_wrap_p2() {   // pre-tick: keep P2's camera object wrapped
    for (auto it = g_cw_orig.begin(); it != g_cw_orig.end();) {
        uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
        it = cur == reinterpret_cast<uint64_t>(&cw_thunk) ? std::next(it) : g_cw_orig.erase(it);
    }
    if (!g_p2) return;
    auto* inner = *reinterpret_cast<unsigned char**>(g_p2 + 0xD28);
    if (!inner) return;
    unsigned char* obj = inner - 0x40;
    if (g_cw_orig.count(obj)) return;
    uint64_t upd; std::memcpy(&upd, obj + 8, 8);
    if (upd == reinterpret_cast<uint64_t>(g_base) + 0x06B5F0) {
        g_cw_orig[obj] = upd;
        uint64_t t = reinterpret_cast<uint64_t>(&cw_thunk); std::memcpy(obj + 8, &t, 8);
    }
}
void cam6_show() {      // post-tick: make P2's camera current for this frame
    if (!g_p2) return;
    auto* inner = *reinterpret_cast<unsigned char**>(g_p2 + 0xD28);
    if (!inner) return;
    size_t nq = kDataSize / 8;
    g_c6_snap.resize(nq);
    auto* data = reinterpret_cast<uint64_t*>(g_base + kDataRva);
    std::memcpy(g_c6_snap.data(), data, nq * 8);
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x014090)(inner);
    g_c6_changed.clear();
    for (size_t q = 0; q < nq; ++q) if (data[q] != g_c6_snap[q]) g_c6_changed.push_back(static_cast<uint32_t>(q));
    g_c6_pending = true;
    ++g_c6_shown;
}

// camfollow 7: like 6, but inside the tick: the frame is set up from the current camera by actors
// after level 7, so the switch happens right after the camera director L7:0x074F60 (the last
// level-7 actor) has run normally, and is undone right after the tick, before the fingerprint.
std::map<unsigned char*, uint64_t> g_c7_orig;
void c7_thunk(unsigned char* actor) {
    auto it = g_c7_orig.find(actor);
    if (it == g_c7_orig.end()) return;
    reinterpret_cast<void (*)(unsigned char*)>(it->second)(actor);
    cam6_show();
}
void c7_wrap() {
    for (auto it = g_c7_orig.begin(); it != g_c7_orig.end();) {
        uint64_t cur; std::memcpy(&cur, it->first + 8, 8);
        it = cur == reinterpret_cast<uint64_t>(&c7_thunk) ? std::next(it) : g_c7_orig.erase(it);
    }
    if (!g_c7_orig.empty()) return;
    for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + 7 * 0x78); p; p = *reinterpret_cast<unsigned char**>(p)) {
        uint64_t upd; std::memcpy(&upd, p + 8, 8);
        if (upd == reinterpret_cast<uint64_t>(g_base) + 0x074F60) {
            g_c7_orig[p] = upd;
            uint64_t t = reinterpret_cast<uint64_t>(&c7_thunk); std::memcpy(p + 8, &t, 8);
            break;
        }
    }
}

void hooked_frame() {
    if (g_cam_follow_mode == 7) { cam6_wrap_p2(); if (g_p2) c7_wrap(); }
    cam6_restore();
    if (g_cam_follow_mode == 6) cam6_wrap_p2();
    cam_shift_restore();
    if (g_cam_follow_mode != 4) dual_restore();
    if (g_cam_follow_mode == 4) { g_l8_done = false; if (g_p2) l8_wrap(); }
    if (g_server) g_server->Pump();
    if (g_bginput) {   // same-PC testing: menus and movies also check [[0x13D5280]+0x94C] (window active)
        if (auto* app = at<unsigned char*>(0x13D5280)) app[0x94C] = 1;
    }
    cw_pre_tick();
    cam_twin_tick();
    fixed_time_pre_tick();
    autostart_pre_tick();
    if (g_ls_role) {
        ls_pre_tick();
    } else {
        if (g_net) { net_receive(); net_auto_spawn(); }
        if (g_p2) {
            if (g_net) { net_fill_p2_pad(); net_correct_p2(); }
            else fill_p2_pad();
        }
    }
    bool view_now = g_view == 3 ? (g_frames & 1) != 0 : g_view != 0;   // 3: P2's view on odd frames only
    if (view_now && g_p2) {
        view_enter();
        g_view_active = true;
        g_frame_hook.call<void>();
        if (g_view_active) { view_leave(); g_view_active = false; }
    } else {
        g_frame_hook.call<void>();
    }
    if (g_cam_follow_mode == 4) dual_restore();
    if (g_cam_follow_mode == 7) cam6_restore();
    if (g_ls_role) ls_post_tick();
    else if (g_net) net_send();
    trace_frame();
    if (g_cam_follow_mode == 3) dual_pass();
    if (g_cam_follow_mode == 5) cam_shift_apply();
    if (g_cam_follow_mode == 6) cam6_show();
    ++g_frames;
    ULONGLONG now = GetTickCount64();
    bool second = now - g_last_ms >= 1000;
    if (second) g_last_ms = now;
    sample(second);
}

bool code_matches(uint32_t rva, const unsigned char* bytes, size_t n) {
    if (std::memcmp(g_base + rva, bytes, n) != 0) return false;
    DWORD64 image = 0;
    auto* rf = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(g_base) + rva, &image, nullptr);
    return rf && rf->BeginAddress == rva;
}

template <class F>
const char* hook(SafetyHookInline& h, uint32_t rva, const unsigned char* bytes, size_t n, F fn) {
    if (!code_matches(rva, bytes, n)) return "bytes differ; not hooked";
    h = safetyhook::create_inline(g_base + rva, reinterpret_cast<void*>(fn));
    return h ? "ok" : "failed";
}

DWORD WINAPI worker(LPVOID) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring dir(path);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    g_log = _wfopen((dir + L"\\mgs2coop.log").c_str(), L"w");
    g_base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_base + reinterpret_cast<IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != kTimestamp) { logf("unknown game build; not hooking"); return 0; }

    static const unsigned char frame_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
    for (int i = 0; i < 600 && std::memcmp(g_base + kFrameRva, frame_bytes, sizeof frame_bytes) != 0; ++i) Sleep(100);   // SteamStub decrypts .text first
    static const unsigned char update_bytes[] = {0x40, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00};
    static const unsigned char die_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
    const char* r1 = hook(g_update_hook, kPlayerUpdateRva, update_bytes, sizeof update_bytes, &hooked_player_update);
    const char* r2 = hook(g_die_hook, kPlayerDieRva, die_bytes, sizeof die_bytes, &hooked_player_die);
    static const unsigned char ctor_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    const char* r3 = hook(g_ctor_hook, kPlayerCtorRva, ctor_bytes, sizeof ctor_bytes, &hooked_player_ctor);

    static coopbridge::Server server;
    coopbridge::Options opt;
    opt.game = "mgs2-mc";
    opt.build = "mgs2coop 0.1, exe 0x696EFC83";
    opt.tcpPort = 0;
    std::wstring ep = dir + L"\\mgs2coop_endpoint.json";
    opt.endpointFile = std::string(ep.begin(), ep.end());
    register_methods(server);
    register_net_methods(server);
    register_ls_methods(server);
    net_load_config(dir);
    if (g_ls_role) g_fixed_time = true;   // lockstep needs one clock step per tick
    logf("net: %s; lockstep %s, delay %d, P2 spawn tick %d", g_net_info.c_str(), g_ls_role == 1 ? "host" : g_ls_role == 2 ? "guest" : "off", g_ls_delay, g_ls_spawn_tick);
    static const unsigned char padpost_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x45, 0x33, 0xDB};
    const char* r4 = hook(g_padpost_hook, 0x0AB020, padpost_bytes, sizeof padpost_bytes, &hooked_padpost);
    logf("lockstep: pad hook (0x0AB020) %s", r4);
    {
        static const unsigned char blk[] = {0x48, 0x8D, 0x05, 0x89, 0x1E, 0x4E, 0x01, 0xC3};
        static const unsigned char chs[] = {0x48, 0x63, 0xC1, 0x48, 0x6B, 0xC8, 0x74, 0x48, 0x8D, 0x05};
        static const unsigned char set[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x81, 0x0D};
        if (std::memcmp(g_base + 0x05D790, blk, sizeof blk) == 0) g_sndblk_hook = safetyhook::create_inline(g_base + 0x05D790, reinterpret_cast<void*>(&hooked_sndblk));
        if (std::memcmp(g_base + 0x6464B0, chs, sizeof chs) == 0) g_sndch_hook = safetyhook::create_inline(g_base + 0x6464B0, reinterpret_cast<void*>(&hooked_sndch));
        if (std::memcmp(g_base + 0x05D740, set, sizeof set) == 0) g_sndset_hook = safetyhook::create_inline(g_base + 0x05D740, reinterpret_cast<void*>(&hooked_sndset));
        logf("lockstep: sound sync %s; hooks block %s, channel %s, start %s", g_snd_sync ? "on" : "off",
             g_sndblk_hook ? "ok" : "failed", g_sndch_hook ? "ok" : "failed", g_sndset_hook ? "ok" : "failed");
    }
    static const unsigned char setcam_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
    logf("camera: set-current hook (0x014090) %s", hook(g_setcam_hook, 0x014090, setcam_bytes, sizeof setcam_bytes, &hooked_setcam));
    static const unsigned char regcam_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
    logf("camera: register hook (0x080D70) %s", hook(g_regcam_hook, 0x080D70, regcam_bytes, sizeof regcam_bytes, &hooked_regcam));
    static const unsigned char gclcam_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x48, 0x81, 0xEC, 0x30, 0x01, 0x00, 0x00};
    static const unsigned char camlookup_bytes[] = {0x8B, 0x05, 0xB2, 0xB7, 0x4C, 0x01, 0x48, 0x8D, 0x15, 0xB3, 0xB7, 0x4C, 0x01};
    // 0x075520 is a leaf function (no unwind entry), so only its bytes are checked
    if (std::memcmp(g_base + 0x075520, camlookup_bytes, sizeof camlookup_bytes) == 0)
        g_camlookup_hook = safetyhook::create_inline(g_base + 0x075520, reinterpret_cast<void*>(&hooked_camlookup));
    logf("camera: id lookup hook (0x075520) %s", g_camlookup_hook ? "ok" : "failed");
    static const unsigned char disp_bytes[] = {0xFF, 0x57, 0x08, 0x48, 0x8B, 0xD8};
    if (std::memcmp(g_base + 0x0A80F2, disp_bytes, sizeof disp_bytes) == 0) g_gcldisp_hook = safetyhook::create_mid(g_base + 0x0A80F2, hooked_gcldisp);
    logf("camera: GCL dispatch mid hook (0x0A80F2) %s", g_gcldisp_hook ? "ok" : "failed");
    static const unsigned char charaid_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x8B, 0x05};
    logf("camera: chara lookup hook (0x0767C0) %s", hook(g_charaid_hook, 0x0767C0, charaid_bytes, sizeof charaid_bytes, &hooked_charaid));
    static const unsigned char slotview_bytes[] = {0x4C, 0x8B, 0xDC, 0x55, 0x53, 0x56, 0x49, 0x8D, 0x6B, 0xA9};
    logf("camera: slot view hook (0x0759C0) %s", hook(g_slotview_hook, 0x0759C0, slotview_bytes, sizeof slotview_bytes, &hooked_slotview));
    static const unsigned char director_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x56};
    logf("camera: director hook (0x074F60) %s", hook(g_director_hook, 0x074F60, director_bytes, sizeof director_bytes, &hooked_director));
    static const unsigned char vecread_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("camera: vector reader hook (0x0A6B60) %s", hook(g_vecread_hook, 0x0A6B60, vecread_bytes, sizeof vecread_bytes, &hooked_vecread));
    static const unsigned char render_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x05};
    if (std::memcmp(g_base + 0x085400, render_bytes, sizeof render_bytes) == 0)
        g_render_hook = safetyhook::create_inline(g_base + 0x085400, reinterpret_cast<void*>(&hooked_render));
    logf("camera: render hook (0x085400) %s", g_render_hook ? "ok" : "failed");
    static const unsigned char guard_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
    logf("guards: update hook (0x138AF0) %s, nearer player %s", hook(g_guard_hook, 0x138AF0, guard_bytes, sizeof guard_bytes, &hooked_guard), g_guard_near ? "on" : "off");
    logf("camera: GCL camera hook (0x06C4F0) %s", hook(g_gclcam_hook, 0x06C4F0, gclcam_bytes, sizeof gclcam_bytes, &hooked_gclcam));
    bool started = server.Start(opt, g_adapter);
    if (started) g_server = &server;

    const char* r0 = hook(g_frame_hook, kFrameRva, frame_bytes, sizeof frame_bytes, &hooked_frame);
    logf("mgs2coop: frame hook %s, player update hook %s, player die hook %s, player ctor hook %s, bridge %s", r0, r1, r2, r3,
         started ? "listening" : server.lastError().c_str());
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = instance;
        DisableThreadLibraryCalls(instance);
        HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
