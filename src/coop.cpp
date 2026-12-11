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
#include <d3d11.h>   // the hold banner (notice v2): COM calls only, no import from d3d11.dll
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <utility>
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
    // camera / scope viewfinder: one instance per player ([0x16ECB08], 0x6E7DD0 refuses a second)
    {0x16ECB08, 8},
    // PSG-1 scope overlay (the black circle; one instance [0x16ED100], made / shown / hidden / destroyed
    // by 0x70ED20, called by the scope HUD 0x4E6F10 every tick and by its die 0x4E7100): one per player,
    // so P2's scope HUD keeps its own (adopted, see p2_adopt_singletons) and P1's is not touched
    {0x16ED100, 8},
    // Player position vec4s found by searching .data for P1's position (0x16E9AE0: 418 readers;
    // 0x16E9B00: same x/z at foot height, 147 readers; 0x16E9AF0 between them).
    {0x16E9AE0, 0x30},
    // Player status flags (GM_PlayerStatus-like, 500 code refs; bit 37 = "player is Snake") and the
    // word after it (141 refs). Unswapped, P2's update overwrote P1's flags every tick, which left
    // P1 looping a locked door's "try the handle" animation on Strut A roof.
    {0x1552098, 8}, {0x15520A0, 0x10},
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
    {0x17DF788, 8}, {0x17DF790, 8}, {0x17DF7C0, 4}, {0x17DF7F0, 4}, {0x17B4950, 8},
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
    // The player's first-person camera object: the helpers 0x57DCC0 / 0x57DCA0 (first person on /
    // off) write its request field through [0x16E9C10] (+0x6C = camera +0x2C). P2's constructor
    // pointed it at P2's camera, so P1's first-person exit switched off P2's camera and P1 stayed
    // in first person forever (the exit waits for its own camera's request to clear).
    {0x16E9C10, 8},
    // Equipment (weapons research, 2026-12-09): the weapon change flag (the per-tick handler
    // 0x526D10 rebuilds the gun when it is set: shared, P1's weapon change rebuilt P2's gun), clip
    // size and magazine (0x16E9948 / 0x16E994C: reload 0x551420, fire 0x550FB0), the per-tick
    // weapon/item forbid masks the player update rebuilds (0x16E9A64, 0x16E9A90, 0x16E9A98,
    // 0x16E9AB0), the player's pad copy and fire-button state machine (0x17DF844..0x17DF880:
    // 0x5221CF..0x5225E2), the current gun's model globals (0x17DF670, 0x17DF688, 0x17DF690,
    // 0x97FF4C, 0x16E8454/58) and first-person hands pointer 0x17DF698 (P1's gun drew its first-
    // person model on P2's hands: set by each player's hands helper 0x57D5DA), helper bytes
    // 0x16E8958 / 0x17DF7CC, the one-shot forced weapon/item bytes 0x97FF48, and the per-pad slot
    // 0x17DF7E4 (see p2_index_mid). The last group is less traced (few references).
    {0x16E9940, 4}, {0x16E9948, 8}, {0x16E9A64, 4}, {0x16E9A90, 8}, {0x16E9A98, 8}, {0x16E9AB0, 4},
    {0x17DF844, 0x94}, {0x17DF670, 4}, {0x17DF688, 8}, {0x17DF690, 8}, {0x17DF698, 8},
    {0x97FF4C, 4}, {0x16E8454, 8}, {0x16E8958, 1}, {0x17DF7CC, 1}, {0x97FF48, 2}, {0x17DF7E4, 4},
    // Nikita missile (see the Nikita section): its pointer [0x16E8950], fuel left [0x17DF7E2] and
    // position copy [0x16E9990]. Shared, P2's missile was the only one the game knew of while it flew,
    // and its die cleared P1's pointer. The fuel max [0x17DF7E0] stays shared (written only by the
    // stage reset 0x576360 and 0x4B97C8).
    {0x16E8950, 8}, {0x17DF7E2, 2}, {0x16E9990, 0x10},
    // Stinger (see "Stinger per player"): the lock target [0x17DF6D0] (written by the lock-on HUD
    // 0x49FEDA, 0x4A1A38, 0x4A201A, 0x4A2567, 0x4A284F, 0x4A28A2, 0x4A3325 and cleared by the stage reset
    // 0x5763BD; read by the HUD (0x49FEB6..0x4A335E), the missile 0x4A89EF / 0x4A8C33 / 0x4AA44E and the
    // boss hit callback 0x3C6E1E) and the
    // missile spawn gate / count [0x16E83F0] / [0x16E83F4] (set 0x4AB34C / 0x4AB33B, cleared 0x4A9C30
    // and by the missile's die 0x4A9FCA..0x4A9FEA). Shared, the two HUDs overwrote and reset each other's
    // lock, P2's shot was dropped while P1's missile flew and P2's missile homed on P1's lock. The
    // missile position [0x16E99A0] (written by both missiles, 0x4A8EA6 / 0x4AA93F) stays shared.
    {0x17DF6D0, 8}, {0x16E83F0, 8},
    // State audit (2026-12-09). Life deltas: 0x541010 applies and clears +0x0 (lethal) / +0x4 (non-
    // lethal) early in the update (0x521083); the bleed drip (0x522E37), cigarette drain (0x522CFC) and
    // low-life regen (0x522DB9) add to them later, so shared, each player's bleeding hit the other
    // player. +0x8: pentazemin timer (decremented by every update at 0x521CCA).
    {0x16E9950, 0xC},
    // Item-change flag (the item counterpart of 0x16E9940; set by the player at 0x526C2C, cleared by
    // the item menu each tick; P2's copy is cleared at the start of P2's update).
    {0x16E9944, 4},
    // Hit-type bits for the frame, written by the hit callback 0x53FB60.
    {0x17DF668, 8},
    // Action override slots: 0x17DF6E0 (swim), 0x17DF6E8 damage-filter hook (called by the hit callback
    // at 0x53FCEE), 0x17DF700/708/710 one-shot states for 0x57BBE0, 0x17DF718 (read at 0x5270E5).
    {0x17DF6E0, 0x40},
    // Cold/sneeze plugin 0x515BF0 state: the plugin runs inside both updates; P2 without a cold reset
    // P1's counter (0x515DBF).
    {0x16E8BA8, 0xC},
    // Head model pointer set at each spawn (init 0x52FE2F -> 0x57C2C0).
    {0x16E9AC8, 8},
    // BDU (item 6, uniform.c: ctor 0x4B58F0 -> init 0x4B5600) models: [0x16E9AB8] = the outfit body
    // (init 0x4B58BD), [0x16E9AC0] = its head 'rai_gbs_gbshead' (init 0x4B58C6, rewritten every tick by
    // the update at 0x4B523D); the die 0x4B55C3 / 0x4B55CA zeroes both, the stage change 0x576280
    // (0x5764BE) too. Read only by the L8 actor 0x5814D0 (ctor 0x582540, 0x3480 bytes), which clones
    // them (0x581644..0x581734). Shared, P2's BDU fed P1's clones and P2 taking it off cleared P1's.
    {0x16E9AB8, 0x10},
    // Hands helper requests (player 0x52AD83 -> 0x57D660) and state of the hands actor 0x57C440.
    {0x16E9BB0, 0x58}, {0x17DF650, 8},
    // First person: mode flag, eye position / look target, look angles (written only by player code,
    // read by the camera at 0x6C27F..0x6C34D).
    {0x17B4948, 4}, {0x15401DC, 0x20}, {0x9471D8, 4},
    // Model root offset (read at 0x521735 before 0x5377B0 rewrites it: the other player's carried over)
    // and an extra model rotation (0x54F7A0, cold).
    {0x16E9020, 0x10}, {0x16E9970, 0xC},
    // HF blade weapon-action hook (tail-called at 0x534C94).
    {0x17DF6D8, 8},
    // Zone-check scratch and caches (0x0B2C10 -> 0x0B2280.. -> 0x0B19B0): the region lookup keeps
    // the last found entry (0x949A80/84/88, 0x16936A0) and returns it while it still matches
    // (0x0B31E2), and the check keeps candidate regions in 0x1693600..0x169386F; the matcher keeps
    // 0x1688474/78. Shared, each player's lookup started from the other's last region: where regions
    // overlap (a walkway above another floor) P2 matched the lower floor's camera traps.
    {0x949A80, 0xC}, {0x1693600, 0x270}, {0x1688474, 8},
    // Locker module statics (locker2.c, see "P2 uses lockers"), written and read only by player-side
    // code (the locker action provider 0x54F230, the player state callbacks 0x54C0C0..0x54D706 and
    // 0x54EC90, the per-player hook 0x54B3F0 on list [0x17DF748]), never by the locker manager's
    // update: 0x16E9428/2A (provider 0x54F2BD/C4), the walk-in target point 0x16E942C/30, the locker
    // found by the pair scan 0x16E9458 (0x54CA83..0x54CCF5), the current locker 0x16E9460 (0x54F2AB),
    // 0x16E9468 (0x54C4B7, 0x54CEC4), and 0x16E946C / 0x16E9470 / 0x16E9478 (0x54B67A..0x54B6FA, read
    // by the state 0x54EC90). Shared, two players using lockers in the same ticks overwrote each
    // other's. Left shared: the manager pointer 0x16E9410, the script-set 0x16E9418 / 0x16E9434
    // (0x54EC70 / 0x54EC50) and the ctor's pair table 0x16E941C / 0x16E9438.
    {0x16E9428, 0xC}, {0x16E9458, 0x24},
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
constexpr size_t kBlockSaveSize = 0x400;   // the saved copy also holds the inventory arrays (+0x15C..+0x3FB)
struct Saved { unsigned char globals[8192]; unsigned char block[kBlockSaveSize]; };
unsigned char* g_p2 = nullptr;
Saved g_p1_saved, g_p2_saved;
bool g_p2_swapped = false;      // between swap_in and swap_out: P2's ranges (inventory included) are in the live block
int g_p2_diag_updates = 0;      // P2 updates left to diff
int g_p1_diag_updates = 0;      // P1 updates left to diff
uint64_t g_p2_updates = 0;
uint64_t g_p2_updates_at_spawn = 0;   // g_p2_updates when the current P2 was built
uint64_t p2_age() { return g_p2_updates - g_p2_updates_at_spawn; }

// The state block's first 0x200 bytes mix player fields with world fields (alert phase +0x11A
// written by enemies, area names, option bits, counters); swapped whole, P2 read a frozen copy of the
// world fields and its writes to them were lost. Only the fields player code writes are per player
// (state audit 2026-12-09): position/facing +0xE8, life/max life/O2 +0xFA..+0x103, equipped and
// previous weapon/item ids +0x104..+0x119 (cold +0x108.., saved bleed bit +0x114), grip times and
// experience +0x11E..+0x131, damage stat +0x146. "blockswap full" restores the whole-0x200 swap.
struct BlockRange { uint32_t off, size; };
// Inventory (+0x15C..+0x3FB): ammo/item counts and maxima, Snake's set then Raiden's (selector
// 0x074A20 points 0x1540C20..38 at one of them), int16 per id; not owned is -1 for weapons, 0 for
// items (see inv_mirror). Per player with "invswap 1" (default): each player has their own ammo and
// item counts.
constexpr BlockRange kBlockPlayerRanges[] = {{0xE8, 0x10}, {0xFA, 0x20}, {0x11E, 0x14}, {0x146, 2}, {0x15C, 0x2A0}};
bool g_block_swap_full = false;
bool g_inv_per_player = true;
bool block_range_on(const BlockRange& r) { return r.off != 0x15C || g_inv_per_player; }
void save_globals(Saved& s) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(s.globals + o, g_base + gl.rva, gl.size); o += gl.size; }
    if (g_block_swap_full) std::memcpy(s.block, state_block(), kStateBlockSwap);
    else for (auto& r : kBlockPlayerRanges) if (block_range_on(r)) std::memcpy(s.block + r.off, state_block() + r.off, r.size);
}
void load_globals(const Saved& s) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { std::memcpy(g_base + gl.rva, s.globals + o, gl.size); o += gl.size; }
    if (g_block_swap_full) std::memcpy(state_block(), s.block, kStateBlockSwap);
    else for (auto& r : kBlockPlayerRanges) if (block_range_on(r)) std::memcpy(state_block() + r.off, s.block + r.off, r.size);
}
// Inventory sharing rules with per-player counts. Owned is a count != -1 for weapons (0x747B0 fills
// them with -1, 0x74950 tests count < 0) and a count > 0 for items (not owned is 0: 0x747B0 zeroes
// them, the add 0x74AD0 turns a negative count into 0 and the subtract 0x74890 stops at 0). Gear is
// every weapon 0..21 and every item 1..40 except the consumables (1 ration, 3 medicine, 4 bandage,
// 5 pentazemin, 33 dog tags, 34 MO disc), which stay per player and are never copied; item 0 (none)
// and the padding ids of the 36/48-wide ranges (weapons 22..35, items 41..47) are never touched.
// - Gain (both ways, so pickups made as P2 count): gear one player gets that the other does not own
//   is given to the other: a gun (weapon flag 0x4000 in the table at 0x9476D0) with the same count,
//   a single weapon (flag 0x8000: D.MIC, HF blade, coolant) with 1, other weapons (grenades, claymore,
//   C4, magazine, book) with 0, i.e. ownership without the ammo; an item with 1 when its flag (table
//   0x947620) has 0x8000 (the add 0x74AD0 caps those at 1), else with the same count. The security
//   card (item 18) copies a higher level.
// - Loss (P1 -> P2 only: the scripts change P1's live block): gear P1 loses is taken from P2 (-1 /
//   0); if P2 has it equipped (+0x104 weapon / +0x106 item of P2's block), it is unequipped as the
//   game's own checks 0x1E50B0 / 0x1E4FF0 do (id 0, weapon change flag 0x16E9940).
// - Resync at each P2 rebuild (first pass after the spawn, after p2_persist_restore): P2's gear
//   becomes P1's (P1 is the authority: scripts act on its block); missing gear is added as for a
//   gain, gear P1 lacks is removed (and unequipped); P2's consumables and ammo are kept.
// Maxima follow P1's (story progression). Run before P2's update (P1 -> P2, P1's block live) and
// after it (P2 -> P1), at the same point of the tick on both copies.
constexpr BlockRange kInvMax[] = {{0x1A4, 36}, {0x24C, 48}, {0x2F4, 36}, {0x39C, 48}};
struct InvSet { uint32_t off; int n; bool weapon, snake; };
constexpr InvSet kInvGear[] = {{0x15C, 22, true, true}, {0x1EC, 41, false, true}, {0x2AC, 22, true, false}, {0x33C, 41, false, false}};
uint32_t g_item_flags[41], g_weapon_flags[22];   // read from the exe at init (inv_read_flags)
int16_t g_inv_prev1[kBlockSaveSize / 2], g_inv_prev2[kBlockSaveSize / 2];
bool g_inv_prev_ok = false;
int g_inv_logs = 0;
unsigned char* p2_saved_global(uint32_t rva);
void squad_reset();   // guards: drops P2's alert squad record (see "Alert squad record")
void inv_read_flags() {
    std::memcpy(g_item_flags, g_base + 0x947620, sizeof g_item_flags);
    std::memcpy(g_weapon_flags, g_base + 0x9476D0, sizeof g_weapon_flags);
    logf("inventory: flag tables read (item 0x947620: BDU %X NVG %X ration %X card %X; weapon 0x9476D0: SOCOM %X D.MIC %X grenade %X)",
         g_item_flags[6], g_item_flags[12], g_item_flags[1], g_item_flags[18], g_weapon_flags[1], g_weapon_flags[12], g_weapon_flags[8]);
}
bool inv_consumable(int id) { return id == 1 || id == 3 || id == 4 || id == 5 || id == 33 || id == 34; }
bool inv_gear(const InvSet& s, int id) { return s.weapon || (id >= 1 && !inv_consumable(id)); }
bool inv_owned(const InvSet& s, int16_t x) { return s.weapon ? x != -1 : x > 0; }
int16_t inv_gain_count(const InvSet& s, int id, int16_t c) {
    if (s.weapon) return (g_weapon_flags[id] & 0x4000) ? c : (g_weapon_flags[id] & 0x8000) ? int16_t(1) : int16_t(0);
    return (g_item_flags[id] & 0x8000) ? int16_t(1) : c;
}
const char* inv_kind(const InvSet& s) { return s.weapon ? "weapon" : "item"; }
// Unequips gear P2 no longer owns (P2's block g_p2_saved.block), only for the active character's set
// (state block +6 bit 0x1000 = Snake): P2's update then drops the weapon / item actor (0x53B510 /
// 0x53AC80 rebuild on an id change).
bool inv_unequip_p2(const InvSet& s, int id) {
    unsigned char* live = state_block();
    if (!live || ((*reinterpret_cast<uint16_t*>(live + 6) & 0x1000) != 0) != s.snake) return false;
    int16_t eq; std::memcpy(&eq, g_p2_saved.block + (s.weapon ? 0x104 : 0x106), 2);
    if (eq != id || id == 0) return false;
    int16_t none = 0; std::memcpy(g_p2_saved.block + (s.weapon ? 0x104 : 0x106), &none, 2);
    if (s.weapon) if (auto* f = p2_saved_global(0x16E9940)) { uint32_t one = 1; std::memcpy(f, &one, 4); }
    return true;
}
void inv_mirror(const unsigned char* cur, int16_t* prev, unsigned char* other, const char* dir, bool loss) {
    for (auto& s : kInvGear)
        for (int id = 0; id < s.n; ++id) {
            if (!inv_gear(s, id)) continue;
            uint32_t o = s.off + id * 2;
            int16_t c, ot; std::memcpy(&c, cur + o, 2); std::memcpy(&ot, other + o, 2);
            int16_t pv = prev[o / 2];
            if (!s.weapon && id == 18) {   // security card: the level
                if (inv_owned(s, c) && c > pv && c > ot) { std::memcpy(other + o, &c, 2); if (g_inv_logs++ < 200) logf("inventory: %s gets gear card level %d (%s's set)", dir, c, s.snake ? "Snake" : "Raiden"); continue; }
            } else if (!inv_owned(s, pv) && inv_owned(s, c) && !inv_owned(s, ot)) {
                int16_t n = inv_gain_count(s, id, c);
                std::memcpy(other + o, &n, 2);
                if (g_inv_logs++ < 200) logf("inventory: %s gets gear %s %d (%s's set, count %d)", dir, inv_kind(s), id, s.snake ? "Snake" : "Raiden", n);
                continue;
            }
            if (loss && inv_owned(s, pv) && !inv_owned(s, c) && inv_owned(s, ot)) {
                int16_t n = s.weapon ? -1 : 0;
                std::memcpy(other + o, &n, 2);
                bool uneq = inv_unequip_p2(s, id);
                if (g_inv_logs++ < 200) logf("inventory: %s loses gear %s %d (%s's set)%s", dir, inv_kind(s), id, s.snake ? "Snake" : "Raiden", uneq ? ", unequipped" : "");
            }
        }
}
// P2's gear := P1's at a P2 rebuild (see above); P2's counts of gear both own (ammo) are kept.
void inv_resync_p2(const unsigned char* live) {
    int add = 0, rem = 0, uneq = 0;
    for (auto& s : kInvGear)
        for (int id = 0; id < s.n; ++id) {
            if (!inv_gear(s, id)) continue;
            uint32_t o = s.off + id * 2;
            int16_t c1, c2; std::memcpy(&c1, live + o, 2); std::memcpy(&c2, g_p2_saved.block + o, 2);
            bool o1 = inv_owned(s, c1), o2 = inv_owned(s, c2);
            int16_t n = c2;
            if (o1 && !o2) { n = (!s.weapon && id == 18) ? c1 : inv_gain_count(s, id, c1); ++add; }
            else if (!o1 && o2) { n = s.weapon ? -1 : 0; ++rem; if (inv_unequip_p2(s, id)) ++uneq; }
            else if (o1 && !s.weapon && id == 18) n = c1;   // the card level follows P1's
            std::memcpy(g_p2_saved.block + o, &n, 2);
        }
    logf("resync: P2 +%d/-%d gear (%d unequipped)", add, rem, uneq);
}
void inv_before_p2() {   // world pass: P1's block live
    if (!g_inv_per_player || g_block_swap_full || !state_block()) return;
    unsigned char* live = state_block();
    if (g_inv_prev_ok) inv_mirror(live, g_inv_prev1, g_p2_saved.block, "P2", true);
    else inv_resync_p2(live);   // before the snapshots, so it is not seen as a change
    for (auto& r : kInvMax) std::memcpy(g_p2_saved.block + r.off, live + r.off, r.size * 2);
    std::memcpy(reinterpret_cast<unsigned char*>(g_inv_prev1) + 0x15C, live + 0x15C, 0x2A0);
    if (!g_inv_prev_ok) std::memcpy(reinterpret_cast<unsigned char*>(g_inv_prev2) + 0x15C, g_p2_saved.block + 0x15C, 0x2A0);
    g_inv_prev_ok = true;
}
void inv_after_p2() {    // after swap_out: P2's in g_p2_saved, P1's live
    if (!g_inv_per_player || g_block_swap_full || !state_block() || !g_inv_prev_ok) return;
    unsigned char* live = state_block();
    inv_mirror(g_p2_saved.block, g_inv_prev2, live, "P1", false);
    std::memcpy(reinterpret_cast<unsigned char*>(g_inv_prev2) + 0x15C, g_p2_saved.block + 0x15C, 0x2A0);
    std::memcpy(reinterpret_cast<unsigned char*>(g_inv_prev1) + 0x15C, live + 0x15C, 0x2A0);
}
// P2 is destroyed and built again at every area change and cutscene cut, from P1's values. Its own
// life, equipment, inventory and stats are kept across that (not its position).
bool g_p2_persist_on = true, g_p2_persist_ok = false;
unsigned char g_p2_persist[kBlockSaveSize];
void p2_ckpt_restore();
bool g_p2_ckpt_pending = false;   // CONTINUE chosen while P2 still existed: restore after its teardown save
void p2_persist_save() {
    if (!g_p2_persist_on || g_block_swap_full) return;
    std::memcpy(g_p2_persist, g_p2_saved.block, kBlockSaveSize);
    g_p2_persist_ok = true;
    if (g_p2_ckpt_pending) { g_p2_ckpt_pending = false; p2_ckpt_restore(); logf("P2: back to its checkpoint state after the game over"); }
}
// P2's checkpoint: the game snapshots the live block into the checkpoint copy at an area start
// (0xA61C0) and CONTINUE restores from it; P2's persisted state is copied alongside, so after a
// game over P2 comes back with what it had at the checkpoint, not with what it died with.
unsigned char g_p2_ckpt[kBlockSaveSize]; bool g_p2_ckpt_ok = false;
// P2's own confiscated counts (see inv_confiscate_p2): the game keeps P1's in its block at +0x3FC /
// +0x444, outside the per-player ranges, so P2's are kept here, with the checkpoint copy beside them.
struct InvConf { int16_t w[22], i[41]; bool on; };
InvConf g_p2_conf{}, g_p2_conf_ckpt{};
void p2_ckpt_take() {
    g_p2_conf_ckpt = g_p2_conf;
    if (g_p2_persist_ok) { std::memcpy(g_p2_ckpt, g_p2_persist, kBlockSaveSize); g_p2_ckpt_ok = true; }
}
void p2_ckpt_restore() {   // no snapshot since the load: the checkpoint is the loaded save, P2 is built fresh as at the load
    g_p2_conf = g_p2_conf_ckpt;
    if (g_p2_ckpt_ok) { std::memcpy(g_p2_persist, g_p2_ckpt, kBlockSaveSize); g_p2_persist_ok = true; }
    else g_p2_persist_ok = false;
}
void p2_state_reset() { g_p2_ckpt_ok = false; g_p2_persist_ok = false; g_p2_conf = InvConf{}; g_p2_conf_ckpt = InvConf{}; }
void p2_persist_restore() {
    if (!g_p2_persist_on || g_block_swap_full || !g_p2_persist_ok) return;
    for (auto& r : kBlockPlayerRanges)
        if (r.off != 0xE8 && block_range_on(r)) std::memcpy(g_p2_saved.block + r.off, g_p2_persist + r.off, r.size);
    int16_t life; std::memcpy(&life, g_p2_saved.block + 0xFA, 2);
    logf("P2 spawn: own life %d, equipment and inventory restored", life);
}
// Story confiscation and return. The script's 0x747B0 copies the active set's weapon counts
// ([0x1540C20], 22) to block +0x3FC and item counts ([0x1540C30], 41) to +0x444, fills the weapons
// with -1 (0x72FAF0) and the items with 0 and sets weapon[0] = item[0] = 1 (0x7487A / 0x7487E);
// 0x74280 merges the saved counts back (weapons 0x74320.., items 0x746FE..: a negative count becomes
// 0, else a negative saved count is taken as 0; count += saved, capped at the maximum
// [0x1540C28] / [0x1540C38]; 0x74789 caps item 34 at 0). Both act on P1's live block only, and through
// inv_mirror P2 lost its gear for good but kept its consumables, then got P1's counts on the return.
// So P2 gets its own confiscation and return, right after the game's, on the same tick on both
// copies: its whole active set (consumables included) is saved to g_p2_conf and emptied the same way,
// its equipped weapon / item are dropped, and the return merges its own counts back with the game's
// rule. P2's counts are in g_p2_saved.block while P2 exists, else in g_p2_persist (P2 torn down for a
// cutscene; the resync at its next spawn then sees P1's and P2's gear match). The inventory rule
// sees no change to mirror afterwards: what P1 lost or got back, P2 lost or got back too.
SafetyHookInline g_confisc_hook, g_confret_hook;
extern uint32_t g_ls_epoch, g_ls_T;
unsigned char* p2_inv_store() {
    if (g_p2) return g_p2_saved.block;
    return g_p2_persist_on && g_p2_persist_ok ? g_p2_persist : nullptr;
}
// The active set's weapon / item count offsets in the block (0x074A20 sets the pointers).
bool inv_active_offs(unsigned char* live, uint32_t& w, uint32_t& it) {
    w = static_cast<uint32_t>(at<unsigned char*>(0x1540C20) - live);
    it = static_cast<uint32_t>(at<unsigned char*>(0x1540C30) - live);
    return (w == 0x15C && it == 0x1EC) || (w == 0x2AC && it == 0x33C);
}
// Not in P2's update (P1's block live), per-player inventory on, and P2 has a store.
unsigned char* inv_conf_target(const char* what, uint32_t& w, uint32_t& it) {
    unsigned char* live = state_block();
    if (!live || !g_inv_per_player || g_block_swap_full) return nullptr;
    if (g_p2_swapped) { logf("inventory: %s ran with P2's block live; P2 not handled", what); return nullptr; }
    if (!inv_active_offs(live, w, it)) { logf("inventory: %s: unexpected set pointers %X / %X; P2 not handled", what, w, it); return nullptr; }
    return p2_inv_store();
}
int hooked_confiscate() {   // 0x747B0
    int r = g_confisc_hook.call<int>();
    uint32_t w, it;
    unsigned char* st = inv_conf_target("confiscation (0x747B0)", w, it);
    if (!st) return r;
    std::memcpy(g_p2_conf.w, st + w, sizeof g_p2_conf.w);
    std::memcpy(g_p2_conf.i, st + it, sizeof g_p2_conf.i);
    g_p2_conf.on = true;
    for (int k = 0; k < 22; ++k) { int16_t n = k == 0 ? 1 : -1; std::memcpy(st + w + k * 2, &n, 2); }
    for (int k = 0; k < 41; ++k) { int16_t n = k == 0 ? 1 : 0; std::memcpy(st + it + k * 2, &n, 2); }
    int16_t ew, ei; std::memcpy(&ew, st + 0x104, 2); std::memcpy(&ei, st + 0x106, 2);
    int16_t none = 0;
    if (ew) { std::memcpy(st + 0x104, &none, 2); if (g_p2) if (auto* f = p2_saved_global(0x16E9940)) { uint32_t one = 1; std::memcpy(f, &one, 4); } }
    if (ei) std::memcpy(st + 0x106, &none, 2);
    logf("inventory: confiscation (0x747B0) at epoch %u tick %u: P2's %s set saved and emptied (%s), weapon %d / item %d unequipped",
         g_ls_epoch, g_ls_T, w == 0x15C ? "Snake's" : "Raiden's", g_p2 ? "P2 block" : "persisted copy", ew, ei);
    return r;
}
int hooked_confreturn() {   // 0x74280
    int r = g_confret_hook.call<int>();
    if (!g_p2_conf.on) return r;
    uint32_t w, it;
    unsigned char* st = inv_conf_target("return (0x74280)", w, it);
    if (!st) { if (!p2_inv_store()) { g_p2_conf.on = false; logf("inventory: return (0x74280): no P2 state; P2's confiscated counts dropped"); } return r; }
    unsigned char* live = state_block();
    auto merge = [](unsigned char* cnt, const int16_t* saved, const unsigned char* mx, int n) {
        for (int k = 0; k < n; ++k) {
            int16_t c, m, sv = saved[k];
            std::memcpy(&c, cnt + k * 2, 2); std::memcpy(&m, mx + k * 2, 2);
            if (c < 0) c = 0; else if (sv < 0) sv = 0;
            c = static_cast<int16_t>(c + sv);
            if (c > m) c = m;
            std::memcpy(cnt + k * 2, &c, 2);
        }
    };
    merge(st + w, g_p2_conf.w, live + w + 0x48, 22);    // maxima: P1's (+0x1A4 / +0x2F4)
    merge(st + it, g_p2_conf.i, live + it + 0x60, 41);  // (+0x24C / +0x39C)
    int16_t d; std::memcpy(&d, st + it + 34 * 2, 2);
    if (d > 0) { d = 0; std::memcpy(st + it + 34 * 2, &d, 2); }
    g_p2_conf.on = false;
    logf("inventory: return (0x74280) at epoch %u tick %u: P2's own %s counts merged back (%s)",
         g_ls_epoch, g_ls_T, w == 0x15C ? "Snake's" : "Raiden's", g_p2 ? "P2 block" : "persisted copy");
    return r;
}

// Runtime cv2 registration (step 1 of P2 models, config "p2cv2 <hash> <path>"): some models are in
// an area's cache without the cv2 the player init needs (w14a has Pliskin's kms iro_def_mt under
// 0x1A1AB0 but no 'c' entry). At tick p2cv2tick of each epoch, on both copies, the file is read from
// the copy's folder, checked (magic 0x11B65D, at least 21 entries: the player reads entries 13..20),
// copied into heap 2 (0x0AAEA0) and registered with the resource cache (0x0AEB40, key 'c'<<24|hash),
// only while no stage load is running (game control state 1, no pending HD/stage work).
extern std::wstring g_plugin_dir;
std::string g_p2cv2_path; uint32_t g_p2cv2_hash = 0; int g_p2cv2_tick = 30;
unsigned char* g_p2cv2_buf = nullptr; size_t g_p2cv2_n = 0;   // the last p2_cv2_load's heap 2 block (look heap budget)
// look heap (defined after the gear loader): the budget check, heap 2 logging, freeing what a failed load took.
// A heap 2 block of n bytes at alignment 0x80 (0xAAEA0): n rounded to 16 plus the 0x30 header
// (0xAAEA5..0xAAEB2), plus the worst-case alignment padding the allocator charges to the block
// (0xAAF04..0xAAF4A: the padding depends on the block's address, so the budget takes the most).
inline size_t look_blk(size_t n) { return ((n + 15) & ~static_cast<size_t>(15)) + 0x30 + 0x80; }
std::string look_budget_check(size_t need, const char* what, size_t reserve = 0x200000);
void heap2_log(const char* what);
void heap2_free_now(void* p);
std::string cache_room(int keys, const char* what);
std::string p2_cv2_load() {
    if (!g_p2cv2_hash || g_p2cv2_path.empty()) return "off";
    using Find = void* (*)(uint32_t);
    auto find = reinterpret_cast<Find>(g_base + 0x0AEAE0);
    uint32_t kk = 0x0A000000u | g_p2cv2_hash, kc = 0x02000000u | g_p2cv2_hash;
    if (!find(kk)) return "model not in this area";
    if (find(kc)) return "already registered";
    if (!(at<uint32_t>(0x15400F8) == 1 && static_cast<int32_t>(at<uint32_t>(0x15400FC)) <= 0 && at<uint32_t>(0x1659BB0) == 0 &&
          static_cast<int32_t>(at<uint32_t>(0x17B49F8)) == -1 && at<int64_t>(0x853038) == -1))
        return "stage loader busy";
    std::wstring path = g_plugin_dir + L"\\..\\";
    for (char c : g_p2cv2_path) path += static_cast<wchar_t>(c == '/' ? '\\' : c);
    std::vector<unsigned char> data;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        unsigned char buf[65536]; size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.insert(data.end(), buf, buf + n);
        std::fclose(f);
    } else return "cannot open the file";
    if (data.size() < 8 || *reinterpret_cast<uint32_t*>(data.data()) != 0x11B65D || *reinterpret_cast<uint32_t*>(data.data() + 4) < 21)
        return "not a usable cv2 (magic 0x11B65D, >= 21 entries)";
    if (std::string b = look_budget_check(look_blk(data.size()), "p2cv2"); !b.empty()) return b;
    if (std::string b = cache_room(1, "p2cv2"); !b.empty()) return b;
    using Alloc = void* (*)(int, void**, uint64_t, int);
    auto* buf = static_cast<unsigned char*>(reinterpret_cast<Alloc>(g_base + 0x0AAEA0)(2, nullptr, data.size(), 0x80));
    if (!buf) { heap2_log("p2cv2: heap 2 allocation failed (heap differs between copies?)"); return "heap 2 allocation failed"; }
    std::memcpy(buf, data.data(), data.size());
    using Reg = int (*)(void*, uint32_t, int);
    int r = reinterpret_cast<Reg>(g_base + 0x0AEB40)(buf, kc, 1);
    if (r != 1 || !find(kc)) {   // a cv2 binds nothing at registration: an unregistered block is freed at once
        if (find(kc) != buf) heap2_free_now(buf);
        else { g_p2cv2_buf = buf; g_p2cv2_n = data.size(); }   // registered after all: counted until the area changes
        heap2_log("p2cv2: registration failed (heap differs between copies?)");
        return "registration failed (" + std::to_string(r) + ")";
    }
    g_p2cv2_buf = buf; g_p2cv2_n = data.size();
    heap2_log("p2cv2 loaded");
    return "READY";
}

bool tanker_now();
// ---- model guard and cache lookup ---------------------------------------------------------------
// The model-object helper 0x67DF70 looks its kms up in the resource cache (key 0xAEA60(hash, 'k') =
// 0x0A000000|hash, lookup 0xAEAE0) and passes the result to 0x8AD90 without a null test; 0x8AD90
// calls 0x8A470, which reads [data+8] at 0x8A493 before any check, so gear whose model the area did
// not load (NVG on the Tanker: 'ngl' is only in the r_plt*/r_tnk_r/r_vr_* residents) crashed both
// copies. 0x8AD90 already returns 0 when 0x8A470 fails (0x8AD9E..0x8ADA8) and 0x67DF70 tests that
// (0x67DFAC); the item ctor then drops its actor (0x717BF5) and 0x53AC80 handles the null item
// (0x53ACE9). The guard makes 0x8AD90 return 0 for a null data pointer (0x8A470's only caller), the
// same on both copies (the caches match in lockstep). Config "modelguard 0" turns it off.
// A mid hook on 0x67DF70's lookup call (0x67DF90, ecx = key) notes the key and 0x67DF70's caller
// for the log line.
bool g_model_guard = true;
SafetyHookInline g_modelbuild_hook;
SafetyHookMid g_modelkey_mid;
uint32_t g_mg_key = 0, g_mg_from = 0;
std::vector<std::pair<uint32_t, uint32_t>> g_mg_logged;   // (caller, key) pairs already logged
uint64_t g_mg_count = 0;
void modelkey_mid(safetyhook::Context& ctx) {
    g_mg_key = static_cast<uint32_t>(ctx.rcx);
    g_mg_from = static_cast<uint32_t>(*reinterpret_cast<uint64_t*>(ctx.rsp + 0x28) - reinterpret_cast<uint64_t>(g_base));   // after push rdi / sub rsp,0x20
}
void* hooked_modelbuild(void* data, uint64_t a2, uint64_t a3, uint64_t a4) {
    if (!data && g_model_guard) {
        uint32_t ret = static_cast<uint32_t>(reinterpret_cast<uint64_t>(__builtin_return_address(0)) - reinterpret_cast<uint64_t>(g_base));
        bool helper = ret == 0x67DFA9;   // called from 0x67DF70: key and caller noted by the mid hook
        uint32_t from = helper ? g_mg_from : ret, key = helper ? g_mg_key : 0;
        ++g_mg_count;
        bool seen = false;
        for (auto& [f, k] : g_mg_logged) if (f == from && k == key) seen = true;
        if (!seen && g_mg_logged.size() < 64) {
            g_mg_logged.emplace_back(from, key);
            if (helper) logf("modelguard: model %08X not in the cache; build from %06X (via 0x67DF70) skipped (%llu so far)", key, from, static_cast<unsigned long long>(g_mg_count));
            else logf("modelguard: null model data; build from %06X skipped (%llu so far)", from, static_cast<unsigned long long>(g_mg_count));
        }
        return nullptr;
    }
    return g_modelbuild_hook.call<void*>(data, a2, a3, a4);
}
// Read-only cache lookup: 0xAEAE0 -> 0xAE9D0 writes the free slot it met into 0x1681270 on a miss
// (0xAEA38 / 0xAEA4A; read by the insert 0xAEB40 at 0xAEB85), which is put back.
void* cache_find(uint32_t key) {
    uint64_t keep = at<uint64_t>(0x1681270);
    void* r = reinterpret_cast<void* (*)(uint32_t)>(g_base + 0x0AEAE0)(key);
    at<uint64_t>(0x1681270) = keep;
    return r;
}
// Room in the resource cache (512 slots; a full table makes the insert 0xAEB40 return -1: 0xAE9D0
// met no empty slot, [0x1681270] = 0). Each load counts the cache keys it will add (kms 0x0A / cv2 0x02
// / evm 0x04; tri keys never enter the cache) and is refused before any allocation unless "cachereserve"
// empty slots stay for the game's own inserts (a pack swapped during play: the zms swap 0xAEE50).
// Lockstep: the table is the same on both copies (the area load, the game's in-play swaps on the
// same tick, the mod's inserts and cache_delete at the same ticks), the setting is shared, so both
// copies refuse at the same tick; every "look heap:" line logs the empty count to show it.
int g_cache_reserve = 16;   // shared sim setting "cachereserve": empty resource-cache slots kept for the game's own inserts
int cache_empty_slots() {   // slots 0xAE9D0 treats as empty (key & 0x1FFFFFFF == 0)
    auto* t = &at<unsigned char>(0x167E270); int n = 0;
    for (int i = 0; i < 0x200; ++i) n += (*reinterpret_cast<const uint32_t*>(t + i * 0x18) & 0x1FFFFFFFu) == 0;
    return n;
}
std::string cache_room(int keys, const char* what) {
    int e = cache_empty_slots();
    if (e - keys >= g_cache_reserve) return "";
    logf("look heap: %s refused at epoch %u tick %u: resource cache %d empty, needs %d, keeps %d", what, g_ls_epoch, g_ls_T, e, keys, g_cache_reserve);
    return "resource cache full";
}
// A failed registration leaves the HD names it registered (0x17F90) unbound in the map 0xAAA470
// ([0xAAA478] counts them), which stage_loader_idle needs empty. pend0 (the count before the load's
// HD names) is 0 when stage_loader_idle passed, so only this load's names are there: cleared as the
// stage loader does after a load (0x18A70: lea rcx,0xAAA470; jmp 0x16B50; its caller 0xA37E0).
void hd_pending_clear(uint64_t pend0, const char* what) {
    uint64_t pend = at<uint64_t>(0xAAA478);
    if (pend0 || !pend) return;
    reinterpret_cast<void (*)()>(g_base + 0x018A70)();
    logf("%s: %llu unbound HD names cleared, HD pending now %llu", what, static_cast<unsigned long long>(pend), static_cast<unsigned long long>(at<uint64_t>(0xAAA478)));
}
// ---- look heap: taking a runtime load out of heap 2 again ------------------------------------------
// The mod's loads (a look's kms / cv2 / tri / helmet pieces, the wig, gear sets, p2cv2) are heap 2
// blocks (0xAAEA0, align 0x80) registered with the resource cache (0xAEB40). An unload mirrors the
// game's own mid-play unload 0xA44F0 (a pack swapped during play, called from 0x1D51CE / 0x1D525A):
// per entry, for a tri (key 0x13xxxxxx) the texture-bank record is taken out of the tri table by
// 0x83190(tri) (finds the record whose +0x418 is the tri, shifts the table 0x17D4DC0 down, lowers the
// count [0x15520E4], returns the record) and freed (0xAB160); 0x18760(p, p + size) marks the HD
// entries bound inside the block (the address map [0xAAA488]) for release; the block is freed; after
// the loop, 0x18840 purges the marked HD entries once. Without the HD release a new kms placed at a
// freed address would match the old HD model and draw it.
// 0xA44F0 leaves the resource cache alone; the mod's blocks are registered under private keys, so
// each one's cache slot is emptied first (cache_delete: the slot holding the key with +8 = the block;
// later entries of its probe chain move back, Knuth's algorithm R, so every other key is still found
// and the slot is free for the next registration). The cache 0x167E270 is 0x200 slots of 0x18
// (key, +8 data, +0x10), home key & 0x1FF, linear probe with wrap; the find 0xAE9D0 stops at a slot
// whose key & 0x1FFFFFFF is 0 (0xAEA13) and matches the masked slot key against the key. Moving
// entries is safe: only 0xAE9D0 and the wipe 0xAEAC0 address the table, and each caller (0xAEA70,
// 0xAEAE0, 0xAEB00, the insert 0xAEB40, the zms swap 0xAEE50) uses the slot it got within the same
// call ([0x1681270] too). Key bit 31 is not a free mark: a mode-3 insert sets it on a live entry
// (0xAEBE1), so a slot is taken out only on key and block. Tri keys never enter the cache
// (0xAEB63..0xAEB74). (The old way, a tombstone: +8 = 0 and bit 31 kept the slot in the chain, so
// the table filled up over a session's look switches and registrations failed.)
// Blocks are freed through 0xAB160, the game's deferred heap 2 free: it pushes the block on heap 2's
// pending list [0x17DBC40] (heap 2's +0x30, +0x10 link), which 0xAB020 drains (free bytes +0x44
// grow, neighbours merge; heaps 0..2) in the pad actor L0:0x0AAA20 after the pad read 0xAC160 (the
// mod's padpost hook on 0xAB020 runs first, then the drain), once per tick; so the free lists change
// at the same point of the tick on both copies. Blocks never registered are freed at once (0xAB180 ->
// 0xAB190, heap 2).
struct HeapBlk { unsigned char* p; size_t n; uint32_t key; };   // key 0: not in the cache
bool cache_delete(uint32_t key, const void* buf) {
    auto* t = &at<unsigned char>(0x167E270);
    auto mkey = [&](int i) { return *reinterpret_cast<const uint32_t*>(t + i * 0x18) & 0x1FFFFFFFu; };
    int i = key & 0x1FF, n = 0;
    for (; n < 0x200; ++n, i = (i + 1) & 0x1FF) {   // 0xAE9D0's walk
        uint32_t m = mkey(i);
        if (!m) return false;
        if (m == key) break;
    }
    if (n == 0x200 || *reinterpret_cast<const void* const*>(t + i * 0x18 + 8) != buf) return false;   // not ours (or already gone)
    std::memset(t + i * 0x18, 0, 0x18);
    for (int j = (i + 1) & 0x1FF;; j = (j + 1) & 0x1FF) {   // ends at an empty slot (slot i at the latest)
        uint32_t m = mkey(j);
        if (!m) break;
        int h = m & 0x1FF;   // the entry at j stays when its home is cyclically in (i, j]
        bool stays = i <= j ? (h > i && h <= j) : (h > i || h <= j);
        if (!stays) { std::memcpy(t + i * 0x18, t + j * 0x18, 0x18); std::memset(t + j * 0x18, 0, 0x18); i = j; }
    }
    return true;
}
void heap2_free_now(void* p) { if (p) reinterpret_cast<void (*)(void*)>(g_base + 0x0AB180)(p); }
// Unloads the blocks (and the tri, when tri is set) in 0xA44F0's order; returns the bytes the budget counted.
size_t heap_unload(const HeapBlk* b, int nb, unsigned char* tri, size_t trin) {
    auto defer_free = reinterpret_cast<void (*)(void*)>(g_base + 0x0AB160);
    auto hd_release = reinterpret_cast<void (*)(void*, void*)>(g_base + 0x018760);
    size_t bytes = 0;
    for (int i = 0; i < nb; ++i) if (b[i].p && b[i].key) cache_delete(b[i].key, b[i].p);
    if (tri) {
        if (void* rec = reinterpret_cast<void* (*)(void*)>(g_base + 0x083190)(tri)) { defer_free(rec); bytes += look_blk(0x460); }
        hd_release(tri, tri + trin);
        defer_free(tri); bytes += look_blk(trin);
    }
    for (int i = 0; i < nb; ++i) {
        if (!b[i].p) continue;
        hd_release(b[i].p, b[i].p + b[i].n);
        defer_free(b[i].p); bytes += look_blk(b[i].n);
    }
    reinterpret_cast<void (*)()>(g_base + 0x018840)();
    return bytes;
}
// Heap 2's free bytes (0xAB290(2) = [0x17DBC54]) and largest free block (0xAB2B0(2)): logged at every
// load and unload on both copies (never decided on: each copy's own heap). The two logs should show the
// same values (or the same changes); a deferred free shows only after the next heap pass.
void heap2_log(const char* what) {
    uint32_t fr = reinterpret_cast<uint32_t (*)(int)>(g_base + 0x0AB290)(2);
    uint32_t big = reinterpret_cast<uint32_t (*)(int)>(g_base + 0x0AB2B0)(2);
    logf("look heap: %s at epoch %u tick %u: heap 2 free %u, largest %u, cache empty %d", what, g_ls_epoch, g_ls_T, fr, big, cache_empty_slots());
}
uint32_t h24(const std::string& str);
// Models a weapon / item builds (names from the ctors, strcode with GV_StrCode 0xAE990's per-step
// 24-bit mask; kms key 0x0A000000|hash). Items 6 BDU (0x4B5600: rai_gbs_mt), 12 NVG / 13 thermal
// (0x717BCF..0x717BED); weapons 4 / 19 PSG-1 (0x713A72), 6 Nikita (0x4B9502, [0x97B2A0]), 7 Stinger
// (0x7158E8), 12 / 20 D.MIC (0x715F85, table 0x98DD70[3]), 13 HF blade (0x4C3530: all four, see the
// gear loader; it also needs the blade plugin's ctor in the weapon table, gear_missing_model).
struct GearModels { int kind, id; const char* names[4]; };
constexpr GearModels kGearModels[] = {
    {1, 6, {"rai_gbs_mt"}}, {1, 12, {"ngl"}}, {1, 13, {"tgl"}},
    {0, 4, {"psg"}}, {0, 19, {"psg"}}, {0, 6, {"nkt"}}, {0, 7, {"stg_sub"}},
    {0, 12, {"dmp_sub", "dmp_headphones"}}, {0, 20, {"dmp_sub", "dmp_headphones"}},
    {0, 13, {"hfb_mt", "hfb_sub_mt", "hfb_mineuchi_mt", "hfb_mineuchi_sub_mt"}},
};
// Why that gear cannot be built in the current area ("model name key not loaded" for the first model
// not in the cache), or "" (all there, or no model known). Weapon 13 also needs its ctor in the weapon
// table entry [0x97E798]: only the stage's blade plugin 0x519D30 writes it (0x519D8A) and its die
// 0x518ED0 clears it (0x518EF4); with 0 the builder commits work+0xB90 = 13 with no actor
// (0x53B5A5 -> 0x53B608, then 0x53B726 / 0x53B72C), so the gear is refused like a missing model.
std::string gear_missing_model(int kind, int id) {
    if (kind == 0 && id == 13 && !at<uint64_t>(0x97E798)) return "blade plugin (0x519D30) not run in this stage (ctor [0x97E798] 0)";
    for (auto& g : kGearModels) {
        if (g.kind != kind || g.id != id) continue;
        for (const char* n : g.names) {
            if (!n) continue;
            uint32_t key = 0x0A000000u | h24(n);
            if (!cache_find(key)) { char b[80]; std::snprintf(b, sizeof b, "model %s %08X not loaded", n, key); return b; }
        }
    }
    return "";
}

// ---- runtime model loading (any area) ------------------------------------------------------------
// A player model is a kms ('k'), its cv2 ('c'), a texture bank (tri, key type 0x13) and the HD
// assets the PC port draws (.cmdl model, .ctxr textures, registered by name in the map 0xAAA470 by
// 0x17F90 and bound when the kms / tri are registered). The stage loader does: HD assets (0x17F90,
// name = folder + bank/_win/tex.ctxr or _win/key.cmdl, data read from the path the override
// resolver 0x25610 picks), then folder 0x25530(0, folder), tri / kms / cv2 via 0x0AEB40, folder
// cleared 0x25550. The mod repeats that for a model taken from another stage's manifest.txt /
// bp_assets.txt, under its own 24-bit key S = h("coop_" label) so it never collides with the
// area's models, at a fixed tick of each epoch on both copies, only while no stage load runs.
void current_area(char* out);
// The look catalogue: every look P2 (and later P1) can wear, one row each. label: the mod's name
// for it (prefs p2look, HELLO p2modellabel, the "nin" checks; also the private keys
// h24("coop_" label) / h24("coop_tex_" label), none of which collide across the table); group and
// name: the panel's and the in-game picker's lists (name <= 28 characters, upper case, only
// characters seen on screen); bar: P2's life bar label when P2 set no name (<= 12, name_clean's
// characters); stage / key: the stage manifest and the model's kms key (stage nullptr: P1's model,
// no load); cv2_stage / cv2_key: the cv2 from another stage (non-player models get Raiden's: their
// own looked the same in game, the players' animations run on the player skeleton); acc / nacc: the
// look's accessories (below).
// The table is compiled in and HELLO / rejoin refuse a different build, so an index means the same
// look on both copies of a session (the in-game picker sends indices).
enum LookGroup : uint8_t { LG_PLAYERS, LG_SOLDIERS, LG_CHARACTERS, LG_EXTRAS, LG_COUNT };
constexpr uint8_t LF_TESTED = 1;   // seen right in game: in RANDOM and the Select + R1 / L1 cycle (modelswitch 1)
constexpr uint8_t LF_P1 = 2;       // allowed as P1's experimental look (no helmet / wig handling needed, bone scale near 1)
constexpr uint8_t LF_RHAIR = 4;    // P2 replays P1's recorded script hair (Raiden's rai_hair_mh_mt, p2_make_hair): a Raiden head without hair of its own
constexpr uint8_t LF_WIG = 8;      // on the Tanker (r_tnk*, which has none of Raiden's hair files) P2 wears the brown wig instead (wig_load / p2_make_wig)
// An accessory: a rigid kms ('k', the only type so far) another character's code attaches to a body
// joint, e.g. Emma's glasses (her init 0x2521FB: ema_glasses_mt 0xAB31CA on head joint 12 through
// 0x25A2A0). It is loaded with the look (model_load: its kms under the private key
// h24("coop_acc_" label "_" index), its texture bank under a private id when it is not the body's)
// and built for P2 at P2's spawn as an attach actor 0x276850 (p2_make_accessories), adopted as a twin.
struct AccDef { const char* stage; uint32_t key; char type; uint8_t joint; };
const AccDef kEmaAcc[] = {{"a16a", 0xAB31CA, 'k', 12}};   // ema_glasses_mt_stage_a16a (bank ema_bounding 0x961318: 3 textures)
struct LookDef {
    const char* label; LookGroup group; const char* name; const char* bar;
    const char* stage; uint32_t key; const char* cv2_stage; uint32_t cv2_key; uint8_t flags;
    const AccDef* acc = nullptr; uint8_t nacc = 0;
};
#define RCV2 "r_plt1", 0xC13A4E   // Raiden's cv2: the pairing verified for Olga and the Tengu
const LookDef kLooks[] = {
    // index 0: P1's model in this area (no load)
    {"",    LG_PLAYERS,    "SAME AS PLAYER 1",          "",          nullptr,   0,        nullptr, 0,        LF_TESTED},
    // PLAYERS
    {"dvr", LG_PLAYERS,    "RAIDEN (DIVING SUIT)",      "RAIDEN",    "r_plt1",  0xC13A4E, nullptr, 0,        LF_TESTED | LF_P1},  // rai_def_stage_r_plt1_r + its cv2
    {"gbs", LG_PLAYERS,    "RAIDEN (GUARD DISGUISE)",   "RAIDEN",    "r_plt4",  0xC13A4E, nullptr, 0,        LF_TESTED | LF_RHAIR | LF_WIG},      // rai_gbs_mt; the wig on the Tanker
    {"nin", LG_PLAYERS,    "NINJA RAIDEN",              "NINJA",     "r_vr_b",  0xC13A4E, nullptr, 0,        LF_TESTED},          // VR missions; helmet patches
    {"rnk", LG_PLAYERS,    "RAIDEN (NAKED)",            "RAIDEN",    "a43a",    0x875C09, RCV2,              LF_P1 | LF_RHAIR | LF_WIG},          // its own cv2 (21) exists; a43a's script gives it rai_hair_mh_mt (proc B63F47)
    {"sna", LG_PLAYERS,    "SNAKE (TANKER)",            "SNAKE",     "r_tnk0",  0x413AA8, nullptr, 0,        LF_TESTED | LF_P1},  // sna_def_stage_r_plt10_r + sna_def.cv2
    {"iro", LG_PLAYERS,    "PLISKIN",                   "PLISKIN",   "r_vr_p",  0x413AA8, nullptr, 0,        LF_TESTED | LF_P1},  // iro_def_mt + sna_def_stage_r_vr_p_r.cv2
    {"sn1", LG_PLAYERS,    "SNAKE (MGS1)",              "SNAKE",     "r_plt10", 0x2BDED9, RCV2,              LF_P1},              // 180-texture shared bank
    {"stx", LG_PLAYERS,    "SNAKE (TUXEDO)",            "SNAKE",     "r_plt10", 0xC4CC69, RCV2,              LF_P1},              // 7.8 MB bank
    // SOLDIERS
    {"tng", LG_SOLDIERS,   "TENGU SOLDIER",             "TENGU",     "w41a",    0x296D9C, RCV2,              LF_TESTED | LF_P1},  // tng_high (22 joints)
    {"gtk", LG_SOLDIERS,   "GURLUKOVICH SOLDIER",       "SOLDIER",   "a00a",    0x613791, RCV2,              LF_P1},              // gbs_def; its own cv2 (21)
    {"gbc", LG_SOLDIERS,   "GURLUKOVICH SOLDIER (CAP)", "SOLDIER",   "d01t",    0x613790, RCV2,              LF_P1},
    {"gta", LG_SOLDIERS,   "TANKER SOLDIER (RADIO)",    "SOLDIER",   "a00a",    0xC9AAAF, RCV2,              LF_P1},              // its own cv2 (23)
    {"hts", LG_SOLDIERS,   "HI-TECH SOLDIER",           "SOLDIER",   "a12a",    0xFBBAAF, RCV2,              LF_P1},              // htc_def_mt, identity not checked
    {"gpm", LG_SOLDIERS,   "PLANT SOLDIER (MASK)",      "SOLDIER",   "a12a",    0xD83AAF, RCV2,              LF_P1},
    {"gpr", LG_SOLDIERS,   "PLANT SOLDIER (RADIO)",     "SOLDIER",   "a12a",    0xD7AAAF, RCV2,              LF_P1},
    {"sel", LG_SOLDIERS,   "NAVY SEAL",                 "SEAL",      "a45a",    0xF13A96, RCV2,              LF_P1},
    {"mar", LG_SOLDIERS,   "US MARINE",                 "MARINE",    "w04a",    0x77E995, RCV2,              LF_P1},
    {"nyp", LG_SOLDIERS,   "NYPD OFFICER",              "NYPD",      "d001p01", 0x273017, RCV2,              LF_P1},
    // CHARACTERS
    {"olg", LG_CHARACTERS, "OLGA (TANKER)",             "OLGA",      "w01e",    0xB3F701, RCV2,              LF_TESTED | LF_P1},  // org_def_sh_mt (23 joints)
    {"olp", LG_CHARACTERS, "OLGA (PLANT)",              "OLGA",      "a13c",    0xF4B943, RCV2,              LF_TESTED | LF_P1},  // org_plant_sh_mt
    {"mrx", LG_CHARACTERS, "MR. X",                     "MR. X",     "d021p01", 0xC43F41, RCV2,              LF_P1},
    {"for", LG_CHARACTERS, "FORTUNE",                   "FORTUNE",   "w51a",    0xB365AD, RCV2,              LF_P1},
    {"mer", LG_CHARACTERS, "MERYL",                     "MERYL",     "sp06a",   0xB3D715, RCV2,              LF_P1},
    {"otc", LG_CHARACTERS, "OTACON",                    "OTACON",    "d070p01", 0xB3F7F1, RCV2,              LF_P1},
    {"oc1", LG_CHARACTERS, "OCELOT (MGS1)",             "OCELOT",    "r_plt10", 0x2BD4C3, RCV2,              LF_P1},
    {"ocp", LG_CHARACTERS, "OCELOT",                    "OCELOT",    "w41a",    0x9BA944, RCV2,              LF_P1},              // spurs
    {"vmp", LG_CHARACTERS, "VAMP",                      "VAMP",      "a31c",    0xE650A6, RCV2,              0},                  // bone scale 1.075
    {"fat", LG_CHARACTERS, "FATMAN",                    "FATMAN",    "w20c",    0xB35EB5, RCV2,              0},                  // bone scale 1.11
    {"ema", LG_CHARACTERS, "EMMA",                      "EMMA",      "a16a",    0xB35469, RCV2,              0, kEmaAcc, 1},      // bone scale 0.875; her glasses
    // EXTRAS
    {"ptr", LG_EXTRAS,     "PETER STILLMAN",            "STILLMAN",  "a24f",    0xB4082D, RCV2,              LF_P1},
    {"jam", LG_EXTRAS,     "PRESIDENT JOHNSON",         "JOHNSON",   "a24f",    0xB39E99, RCV2,              LF_P1},
    {"ric", LG_EXTRAS,     "RICHARD AMES",              "AMES",      "a24c",    0x613A5E, RCV2,              LF_P1},
    {"sco", LG_EXTRAS,     "SCOTT DOLPH",               "DOLPH",     "a24f",    0x44CF01, RCV2,              LF_P1},              // 6288 vertices
    {"hos", LG_EXTRAS,     "HOSTAGE",                   "HOSTAGE",   "a24c",    0x97FA2E, RCV2,              LF_P1},
    {"cit", LG_EXTRAS,     "CIVILIAN",                  "CIVILIAN",  "d082p01", 0xB7A732, RCV2,              LF_P1},              // cit_malec_def: cit_malea_def 0x97A732 with a haired head (object 12 only differs)
    {"tnc", LG_EXTRAS,     "TANKER CREW",               "CREW",      "a02b",    0x613AE8, RCV2,              LF_P1},              // identity not checked
};
#undef RCV2
constexpr int kLookCount = static_cast<int>(sizeof kLooks / sizeof kLooks[0]);   // 39 (an in-game request carries 15 bits)
static_assert(kLookCount < 0x8000, "look index must fit the input entry's request word");
const char* const kGroupName[LG_COUNT] = {"PLAYERS", "SOLDIERS", "CHARACTERS", "EXTRAS"};
int look_find(const std::string& label) { for (int i = 0; i < kLookCount; ++i) if (label == kLooks[i].label) return i; return -1; }
// Names for the panel and the pickers ("" = P1's model; an unknown label is a raw model, shown as is).
const char* model_display_name(const std::string& label) { int i = look_find(label); return i >= 0 ? kLooks[i].name : label.c_str(); }
// RANDOM and the old cycle use the tested looks only (RANDOM leaves out index 0, P1's look).
int look_tested_count() { int n = 0; for (auto& d : kLooks) n += (d.flags & LF_TESTED) && *d.label; return n; }
const char* look_tested_nth(int k) { for (auto& d : kLooks) if ((d.flags & LF_TESTED) && *d.label && k-- == 0) return d.label; return ""; }
struct HdFile { std::string name_tail, src; std::vector<unsigned char> data; };   // name_tail: after the folder
// A look's accessory (AccDef) as read: its kms with the bank patched (the body's private bank, or the
// private id of its own bank in PreparedModel::banks), its cmdl as _win/<priv>.cmdl, and the block
// the last model_load put in heap 2 (null: none).
struct PreparedAcc {
    uint32_t key = 0, priv = 0, bank = 0, newbank = 0; uint8_t joint = 0;
    std::vector<unsigned char> kms;
    HdFile cmdl;
    unsigned char* kb = nullptr;
};
// An accessory's texture bank other than the body's: its tri and HD textures (newbank/_win/...),
// registered under newbank = h24("coop_tex_acc_" label "_" bank) (one per look, so unloading one look
// never takes a bank another look still draws with), and the last model_load's tri block.
struct PreparedBank {
    uint32_t bank = 0, newbank = 0;
    std::vector<unsigned char> tri;
    std::vector<HdFile> ctxr;
    unsigned char* tb = nullptr;
};
struct PreparedModel {
    std::string label, error;
    bool ok = false;
    uint32_t S = 0, bank = 0, newbank = 0;   // bank: the source tri's id (to find its rows); newbank: the private id it is registered under
    std::vector<unsigned char> kms, cv2, tri;
    // Ninja: the helmet's two face pieces (open / closed visor) under the mod's own keys FO / FC
    uint32_t FO = 0, FC = 0;
    std::vector<unsigned char> face_open, face_close;
    std::vector<HdFile> hd;   // ctxr..., then the cmdl
    std::vector<PreparedAcc> acc;      // the look's accessories (kLooks[].acc), in the table's order
    std::vector<PreparedBank> banks;   // their texture banks that are not the body's
    // What the last model_load put in heap 2 (see "look heap"): kms, cv2, tri (null: the bank was
    // already there), helmet pieces, accessories (acc[].kb, banks[].tb); sizes are the vectors' above.
    // Stale (look_live false) once the cache no longer holds kb under 0x0A|S (an area change wiped it:
    // the memory went with the heap).
    bool loaded = false;
    unsigned char *kb = nullptr, *cb = nullptr, *tb = nullptr, *fob = nullptr, *fcb = nullptr;
};
// Forgets what the record says is in heap 2 (after an unload, or when the area change took it).
void look_record_clear(PreparedModel& P) {
    P.loaded = false; P.kb = P.cb = P.tb = P.fob = P.fcb = nullptr;
    for (auto& a : P.acc) a.kb = nullptr;
    for (auto& b : P.banks) b.tb = nullptr;
}
std::map<std::string, PreparedModel> g_models;
uint32_t h24(const std::string& str) { uint32_t h = 0; for (unsigned char c : str) h = (((h >> 19) | (h << 5)) + c) & 0xFFFFFF; return h; }
const char* region_dir() { return reinterpret_cast<const char**>(g_base + 0x949310)[at<int>(0x1659B40)]; }
std::wstring game_path(const std::string& rel) {
    std::wstring w = g_plugin_dir + L"\\..\\";
    for (char c : rel) w += static_cast<wchar_t>(c == '/' ? '\\' : c);
    return w;
}
bool read_whole(const std::string& rel, std::vector<unsigned char>& out) {
    out.clear();
    FILE* f = _wfopen(game_path(rel).c_str(), L"rb");
    if (!f) return false;
    unsigned char buf[65536]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return !out.empty();
}
std::string insert_win(const std::string& p) { size_t k = p.rfind('/'); return k == std::string::npos ? "_win/" + p : p.substr(0, k + 1) + "_win/" + p.substr(k + 1); }
std::string resolve_path(const std::string& p) {   // the game's override resolver (ovr_stm / region overrides)
    char io[0x200] = {}, scratch[0x200] = {};
    std::snprintf(io, sizeof io, "%s", p.c_str());
    reinterpret_cast<void (*)(char*, char*)>(g_base + 0x025610)(io, scratch);
    return io;
}
std::vector<std::vector<std::string>> read_csv(const std::string& rel) {
    std::vector<std::vector<std::string>> rows; std::vector<unsigned char> b;
    if (!read_whole(rel, b)) return rows;
    std::string line;
    auto flush = [&] {
        if (line.empty()) return;
        std::vector<std::string> cols; size_t a = 0, k;
        while ((k = line.find(',', a)) != std::string::npos) { cols.push_back(line.substr(a, k - a)); a = k + 1; }
        cols.push_back(line.substr(a)); rows.push_back(cols); line.clear();
    };
    for (unsigned char c : b) { if (c == '\n') flush(); else if (c != '\r') line += static_cast<char>(c); }
    flush();
    return rows;
}
bool ends_with(const std::string& a, const std::string& b) { return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0; }
PreparedModel& model_prepare(const std::string& label) {
    auto& P = g_models[label];
    if (P.ok || !P.error.empty()) return P;
    P.label = label;
    const LookDef* m = nullptr;
    for (auto& c : kLooks) if (c.stage && label == c.label) m = &c;
    if (!m) { P.error = "unknown model"; return P; }
    ULONGLONG t0 = GetTickCount64();
    std::string base = std::string(region_dir()) + "/stage/" + m->stage + "/";
    auto man = read_csv(base + "manifest.txt"), bp = read_csv(base + "bp_assets.txt");
    if (man.empty() || bp.empty()) { P.error = "no manifest / bp_assets for " + base; return P; }
    char k8[16]; std::snprintf(k8, sizeof k8, "%08x", m->key);
    auto col1_for = [&](const std::vector<std::vector<std::string>>& rows, const std::string& suffix) -> std::string {
        for (auto& r : rows) if (r.size() >= 2 && ends_with(r[1], suffix)) return r[0];
        return "";
    };
    std::string kms_p = col1_for(man, std::string("/") + k8 + ".kms"), cv2_p;
    if (m->cv2_stage) {   // the cv2 from another stage / key
        char c8[16]; std::snprintf(c8, sizeof c8, "%08x", m->cv2_key);
        cv2_p = col1_for(read_csv(std::string(region_dir()) + "/stage/" + m->cv2_stage + "/manifest.txt"), std::string("/") + c8 + ".cv2");
    } else cv2_p = col1_for(man, std::string("/") + k8 + ".cv2");
    if (kms_p.empty() || cv2_p.empty()) { P.error = "kms / cv2 not in the manifest"; return P; }
    if (!read_whole(resolve_path(kms_p), P.kms) || !read_whole(resolve_path(cv2_p), P.cv2)) { P.error = "cannot read kms / cv2"; return P; }
    uint32_t km = *reinterpret_cast<uint32_t*>(P.kms.data());
    if (P.kms.size() < 0x40 || !(km == 0xC81371 || km == 0xB253A3 || km == 0x4DD2C1 || km == 0x4E9AE2) || *reinterpret_cast<uint32_t*>(P.kms.data() + 8) < 21) { P.error = "kms check failed"; return P; }
    if (P.cv2.size() < 8 || *reinterpret_cast<uint32_t*>(P.cv2.data()) != 0x11B65D || *reinterpret_cast<uint32_t*>(P.cv2.data() + 4) < 21) { P.error = "cv2 check failed"; return P; }
    P.bank = *reinterpret_cast<uint32_t*>(P.kms.data() + 0x10) & 0xFFFFFF;
    char b8[16]; std::snprintf(b8, sizeof b8, "%08x", P.bank);
    // The model's texture bank gets a private id: the kms binds its textures when it is registered
    // (0x95D0F -> 0x8AE20 -> 0x83520(bank = kms+0x10, texid)), and a bank with the same id already in
    // the area (e.g. r_vr_b's rai_tex_mt and r_plt0's: 7 of the ninja body's 32 textures) made the
    // loader skip the tri, so 25 slots fell back to an unrelated texture (the silver ninja).
    P.newbank = h24("coop_tex_" + label);
    if (!P.newbank || P.newbank == P.bank) P.newbank = h24("coop_tex2_" + label);
    *reinterpret_cast<uint32_t*>(P.kms.data() + 0x10) = P.newbank;
    char n8[16]; std::snprintf(n8, sizeof n8, "%08x", P.newbank);
    std::string tri_p = col1_for(man, std::string("/") + b8 + ".tri");
    if (tri_p.empty() || !read_whole(resolve_path(tri_p), P.tri)) { P.error = "tri for bank " + std::string(b8) + " not found"; return P; }
    uint32_t tn = P.tri.size() >= 0x20 ? *reinterpret_cast<uint32_t*>(P.tri.data() + 0x10) : 0;
    if (!tn || P.tri.size() < 0x20 + tn * 0xC0ull) { P.error = "tri check failed"; return P; }
    // HD textures of the bank and the HD model
    for (auto& r : bp) {
        if (r.size() < 3) continue;
        if (r[2].find(std::string("/") + b8 + "/") != std::string::npos && ends_with(r[2], ".ctxr")) {
            HdFile h; h.src = insert_win(r[0]);
            h.name_tail = std::string(n8) + "/_win/" + r[2].substr(r[2].rfind('/') + 1);
            if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "TXTR", 4) != 0) { P.error = "ctxr " + h.src; return P; }
            P.hd.push_back(std::move(h));
        }
    }
    P.S = h24("coop_" + label);
    char s8[16]; std::snprintf(s8, sizeof s8, "%08x", P.S);
    for (auto& r : bp)
        if (r.size() >= 3 && ends_with(r[2], std::string("/") + k8 + ".cmdl")) {
            HdFile h; h.src = insert_win(r[0]); h.name_tail = std::string("_win/") + s8 + ".cmdl";
            if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "MODL", 4) != 0) { P.error = "cmdl " + h.src; return P; }
            P.hd.push_back(std::move(h));
            break;
        }
    if (P.hd.empty() || !ends_with(P.hd.back().name_tail, ".cmdl")) { P.error = "no cmdl in bp_assets"; return P; }
    if (label == "nin") {   // the helmet (0x579560 attaches these to the head joint); optional: the body works without
        auto piece = [&](uint32_t src_key, const char* tag, std::vector<unsigned char>& out) -> uint32_t {
            char s8k[16]; std::snprintf(s8k, sizeof s8k, "%08x", src_key);
            std::string kp = col1_for(man, std::string("/") + s8k + ".kms");
            std::vector<unsigned char> d;
            if (kp.empty() || !read_whole(resolve_path(kp), d) || d.size() < 0x40) { logf("model nin: no %s piece", tag); return 0; }
            uint32_t km2 = *reinterpret_cast<uint32_t*>(d.data());
            if (!(km2 == 0xC81371 || km2 == 0xB253A3 || km2 == 0x4DD2C1 || km2 == 0x4E9AE2)) { logf("model nin: %s piece check failed", tag); return 0; }
            *reinterpret_cast<uint32_t*>(d.data() + 0x10) = P.newbank;   // its textures are in the same bank
            uint32_t key = h24(std::string("coop_nin_") + tag);
            char d8[16]; std::snprintf(d8, sizeof d8, "%08x", key);
            for (auto& r : bp)
                if (r.size() >= 3 && ends_with(r[2], std::string("/") + s8k + ".cmdl")) {
                    HdFile h; h.src = insert_win(r[0]); h.name_tail = std::string("_win/") + d8 + ".cmdl";
                    if (read_whole(resolve_path(h.src), h.data) && h.data.size() >= 4 && std::memcmp(h.data.data(), "MODL", 4) == 0) P.hd.insert(P.hd.end() - 1, std::move(h));
                    break;
                }
            out = std::move(d);
            return key;
        };
        P.FO = piece(0x77FA05, "face_open", P.face_open);
        P.FC = piece(0x3D69B3, "face_close", P.face_close);
        if (!P.FO || !P.FC) { P.FO = P.FC = 0; P.face_open.clear(); P.face_close.clear(); }
    }
    // Accessories: each kms from its stage (key 0x0A|priv, cmdl _win/<priv>.cmdl). A kms in the body's
    // bank gets the body's private bank; another bank is read from the accessory's stage once per look
    // (tri + HD textures, same checks as the body's) under its own private id. Any failure fails the
    // look, as the body's would: the guest's pick check (look_game_pick) then refuses it before the tick.
    for (int i = 0; i < m->nacc; ++i) {
        const AccDef& d = m->acc[i];
        char ak8[16]; std::snprintf(ak8, sizeof ak8, "%08x", d.key);
        std::string what = "accessory " + std::to_string(i) + " (" + ak8 + "): ";
        if (d.type != 'k') { P.error = what + "type not supported"; return P; }
        std::string abase = std::string(region_dir()) + "/stage/" + d.stage + "/";
        bool same = std::strcmp(d.stage, m->stage) == 0;
        auto aman = same ? man : read_csv(abase + "manifest.txt"), abp = same ? bp : read_csv(abase + "bp_assets.txt");
        if (aman.empty() || abp.empty()) { P.error = what + "no manifest / bp_assets for " + abase; return P; }
        PreparedAcc A; A.key = d.key; A.joint = d.joint;
        std::string kp = col1_for(aman, std::string("/") + ak8 + ".kms");
        if (kp.empty() || !read_whole(resolve_path(kp), A.kms)) { P.error = what + "kms not found"; return P; }
        uint32_t akm = A.kms.size() >= 0x40 ? *reinterpret_cast<uint32_t*>(A.kms.data()) : 0;
        if (!(akm == 0xC81371 || akm == 0xB253A3 || akm == 0x4DD2C1 || akm == 0x4E9AE2) || *reinterpret_cast<uint32_t*>(A.kms.data() + 8) < 1) { P.error = what + "kms check failed"; return P; }
        A.priv = h24("coop_acc_" + label + "_" + std::to_string(i));
        A.bank = *reinterpret_cast<uint32_t*>(A.kms.data() + 0x10) & 0xFFFFFF;
        if (A.bank == P.bank) A.newbank = P.newbank;   // its textures are in the body's bank
        else {
            PreparedBank* B = nullptr;
            for (auto& b : P.banks) if (b.bank == A.bank) B = &b;
            if (!B) {
                PreparedBank nb; nb.bank = A.bank;
                char ab8[16]; std::snprintf(ab8, sizeof ab8, "%08x", A.bank);
                nb.newbank = h24("coop_tex_acc_" + label + "_" + ab8);
                if (!nb.newbank || nb.newbank == nb.bank) nb.newbank = h24("coop_tex2_acc_" + label + "_" + ab8);
                char an8[16]; std::snprintf(an8, sizeof an8, "%08x", nb.newbank);
                std::string tp = col1_for(aman, std::string("/") + ab8 + ".tri");
                if (tp.empty() || !read_whole(resolve_path(tp), nb.tri)) { P.error = what + "tri for bank " + ab8 + " not found"; return P; }
                uint32_t atn = nb.tri.size() >= 0x20 ? *reinterpret_cast<uint32_t*>(nb.tri.data() + 0x10) : 0;
                if (!atn || nb.tri.size() < 0x20 + atn * 0xC0ull) { P.error = what + "tri check failed"; return P; }
                for (auto& r : abp) {
                    if (r.size() < 3 || r[2].find(std::string("/") + ab8 + "/") == std::string::npos || !ends_with(r[2], ".ctxr")) continue;
                    HdFile h; h.src = insert_win(r[0]);
                    h.name_tail = std::string(an8) + "/_win/" + r[2].substr(r[2].rfind('/') + 1);
                    if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "TXTR", 4) != 0) { P.error = what + "ctxr " + h.src; return P; }
                    nb.ctxr.push_back(std::move(h));
                }
                P.banks.push_back(std::move(nb));
                B = &P.banks.back();
            }
            A.newbank = B->newbank;
        }
        *reinterpret_cast<uint32_t*>(A.kms.data() + 0x10) = A.newbank;
        char ap8[16]; std::snprintf(ap8, sizeof ap8, "%08x", A.priv);
        for (auto& r : abp)
            if (r.size() >= 3 && ends_with(r[2], std::string("/") + ak8 + ".cmdl")) {
                A.cmdl.src = insert_win(r[0]); A.cmdl.name_tail = std::string("_win/") + ap8 + ".cmdl";
                if (!read_whole(resolve_path(A.cmdl.src), A.cmdl.data) || A.cmdl.data.size() < 4 || std::memcmp(A.cmdl.data.data(), "MODL", 4) != 0) { P.error = what + "cmdl " + A.cmdl.src; return P; }
                break;
            }
        if (A.cmdl.data.empty()) { P.error = what + "no cmdl in bp_assets"; return P; }
        logf("model %s: accessory %d %06X from %s (slot %06X, joint %d, bank %06X -> %06X%s)", label.c_str(), i, A.key, d.stage, A.priv, A.joint, A.bank, A.newbank,
             A.bank == P.bank ? ", the body's" : "");
        P.acc.push_back(std::move(A));
    }
    size_t bytes = P.kms.size() + P.cv2.size() + P.tri.size() + P.face_open.size() + P.face_close.size(); for (auto& h : P.hd) bytes += h.data.size();
    for (auto& a : P.acc) bytes += a.kms.size() + a.cmdl.data.size();
    for (auto& b : P.banks) { bytes += b.tri.size(); for (auto& h : b.ctxr) bytes += h.data.size(); }
    P.ok = true;
    logf("model %s: prepared from %s (key %06X -> slot %06X, bank %06X -> %06X, %zu HD files, helmet %s, %zu accessories, %zu bytes, %llu ms)", label.c_str(), m->stage, m->key, P.S, P.bank, P.newbank,
         P.hd.size(), P.FO ? "yes" : "no", P.acc.size(), bytes, static_cast<unsigned long long>(GetTickCount64() - t0));
    return P;
}
bool tri_bank_present(uint32_t bank) {
    int n = at<int>(0x15520E4);
    auto** recs = reinterpret_cast<unsigned char**>(g_base + 0x17D4DC0);
    for (int i = 0; i < n && i < 256; ++i) if (recs[i] && (*reinterpret_cast<uint32_t*>(recs[i] + 0x408) & 0xFFFFFF) == bank) return true;
    return false;
}
// at_p1_ctor: P1's look is loaded from P1's constructor (p1_look_begin), which the area script runs
// while game control is still in state 0 ([0x15400F8] = 0: state 0 waits on [0x17B49F8] at 0x69FFE,
// runs the init calls and the script 0xA7A80 at 0x6A0FB, and only then sets state 1 at 0x6A10A); the
// probe (config "p1probe") found the other five values idle at every P1 constructor (save load,
// CONTINUE, a door to a new area, a new Tanker game) on both copies, so only state 0 is accepted too.
bool stage_loader_idle(bool at_p1_ctor = false) {
    uint32_t gc = at<uint32_t>(0x15400F8);
    return (gc == 1 || (at_p1_ctor && gc == 0)) && static_cast<int32_t>(at<uint32_t>(0x15400FC)) <= 0 && at<uint32_t>(0x1659BB0) == 0 &&
           static_cast<int32_t>(at<uint32_t>(0x17B49F8)) == -1 && at<int64_t>(0x853038) == -1 && at<uint64_t>(0xAAA478) == 0;
}
// Raiden looks on the Tanker wear the brown wig. The Tanker's resident (r_tnk*) has none of Raiden's
// hair files, and the brown wig (item 0x24) is its own hair model rai_zura_mugen_mh_mt (0xCB92C4, the
// 'bk' brown textures of bank rai_tex_mw 0x31EAD4) built by the hair constructor 0xC9CC0 (0x4B6520).
// The model, its collision kms rai_hair_bounding (optional) and the bank are loaded from r_plt0 under
// private keys (as the other models), then the hair is built for P2 at its spawn.
struct WigFiles {
    bool ok = false; std::string error; std::vector<unsigned char> evm, kms, tri; std::vector<HdFile> hd; uint32_t SZ = 0, SB = 0, WB = 0;
    unsigned char *eb = nullptr, *kb = nullptr, *tb = nullptr;   // the last wig_load's heap 2 blocks (look heap budget; never unloaded)
};
WigFiles g_wig;
bool tanker_now() { auto* blk = state_block(); return blk && std::memcmp(blk + 0x1C, "r_tnk", 5) == 0; }
WigFiles& wig_prepare() {
    auto& W = g_wig;
    if (W.ok || !W.error.empty()) return W;
    std::string base = std::string(region_dir()) + "/stage/r_plt0/";
    auto man = read_csv(base + "manifest.txt"), bp = read_csv(base + "bp_assets.txt");
    auto col1 = [&](const std::vector<std::vector<std::string>>& rows, const std::string& suf) -> std::string {
        for (auto& r : rows) if (r.size() >= 2 && ends_with(r[1], suf)) return r[0];
        return "";
    };
    W.SZ = h24("coop_zura"); W.SB = h24("coop_hairbnd"); W.WB = h24("coop_tex_wig");
    std::string pe = col1(man, "/00cb92c4.evm"), pk = col1(man, "/00bb062d.kms"), pt = col1(man, "/0031ead4.tri");
    if (pe.empty() || pt.empty() || !read_whole(resolve_path(pe), W.evm) || !read_whole(resolve_path(pt), W.tri)) { W.error = "wig files not found in r_plt0"; return W; }
    if (W.evm.size() < 0x30 || *reinterpret_cast<uint32_t*>(W.evm.data() + 0x20) != 0x31EAD4) { W.error = "wig evm check failed"; return W; }
    uint32_t tn = W.tri.size() >= 0x20 ? *reinterpret_cast<uint32_t*>(W.tri.data() + 0x10) : 0;
    if (!tn || W.tri.size() < 0x20 + tn * 0xC0ull) { W.error = "wig tri check failed"; return W; }
    *reinterpret_cast<uint32_t*>(W.evm.data() + 0x20) = W.WB;
    if (!pk.empty() && read_whole(resolve_path(pk), W.kms) && W.kms.size() >= 0x40 && *reinterpret_cast<uint32_t*>(W.kms.data()) == 0xC81371) *reinterpret_cast<uint32_t*>(W.kms.data() + 0x10) = W.WB;
    else W.kms.clear();   // optional (0xC3DC0 skips a zero hash)
    char w8[16]; std::snprintf(w8, sizeof w8, "%08x", W.WB);
    for (auto& r : bp)
        if (r.size() >= 3 && r[2].find("/0031ead4/") != std::string::npos && ends_with(r[2], ".ctxr")) {
            HdFile h; h.src = insert_win(r[0]); h.name_tail = std::string(w8) + "/_win/" + r[2].substr(r[2].rfind('/') + 1);
            if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "TXTR", 4) != 0) { W.error = "wig ctxr " + h.src; return W; }
            W.hd.push_back(std::move(h));
        }
    auto cmdl = [&](const char* suf, uint32_t key) {
        char k8[16]; std::snprintf(k8, sizeof k8, "%08x", key);
        for (auto& r : bp)
            if (r.size() >= 3 && ends_with(r[2], suf)) {
                HdFile h; h.src = insert_win(r[0]); h.name_tail = std::string("_win/") + k8 + ".cmdl";
                if (read_whole(resolve_path(h.src), h.data) && h.data.size() >= 4 && std::memcmp(h.data.data(), "MODL", 4) == 0) W.hd.push_back(std::move(h));
                return;
            }
    };
    cmdl("/00cb92c4.cmdl", W.SZ);
    if (!W.kms.empty()) cmdl("/00bb062d.cmdl", W.SB);
    W.ok = true;
    logf("wig: prepared from r_plt0 (zura %06X, bounding %s, bank %06X, %zu HD files)", W.SZ, W.kms.empty() ? "no" : "yes", W.WB, W.hd.size());
    return W;
}
std::string wig_load() {
    auto& W = wig_prepare();
    if (!W.ok) return "prepare failed: " + W.error;
    auto find = reinterpret_cast<void* (*)(uint32_t)>(g_base + 0x0AEAE0);
    if (find(0x04000000u | W.SZ)) return "READY";
    if (!stage_loader_idle()) return "stage loader busy";
    if (at<int>(0x15520E4) >= 127) return "tri table full";
    bool need_tri = !tri_bank_present(W.WB);
    size_t heap_need = look_blk(W.evm.size()) + (W.kms.empty() ? 0 : look_blk(W.kms.size())) + (need_tri ? look_blk(W.tri.size()) + look_blk(0x460) : 0);
    if (std::string b = look_budget_check(heap_need, "wig"); !b.empty()) return b;
    if (std::string b = cache_room(1 + (W.kms.empty() ? 0 : 1), "wig"); !b.empty()) return b;
    using Alloc = void* (*)(int, void**, uint64_t, int);
    auto alloc = reinterpret_cast<Alloc>(g_base + 0x0AAEA0);
    auto* eb = static_cast<unsigned char*>(alloc(2, nullptr, W.evm.size(), 0x80));
    unsigned char* kb = W.kms.empty() ? nullptr : static_cast<unsigned char*>(alloc(2, nullptr, W.kms.size(), 0x80));
    unsigned char* tb = need_tri ? static_cast<unsigned char*>(alloc(2, nullptr, W.tri.size(), 0x80)) : nullptr;
    if (!eb || (!W.kms.empty() && !kb) || (need_tri && !tb)) {   // nothing registered yet: freed at once
        heap2_free_now(eb); heap2_free_now(kb); heap2_free_now(tb);
        heap2_log("wig: heap 2 allocation failed (heap differs between copies?)");
        return "heap 2 allocation failed";
    }
    std::memcpy(eb, W.evm.data(), W.evm.size());
    if (kb) std::memcpy(kb, W.kms.data(), W.kms.size());
    if (tb) std::memcpy(tb, W.tri.data(), W.tri.size());
    char area[16]; current_area(area);
    std::string folder = std::string(region_dir()) + "/stage/" + area + "/cache/";
    uint64_t pend0 = at<uint64_t>(0xAAA478);
    using HdReg = void* (*)(intptr_t, const char*, const char*, void*, int);
    auto hdreg = reinterpret_cast<HdReg>(g_base + 0x017F90);
    for (auto& h : W.hd) {
        if (!need_tri && ends_with(h.name_tail, ".ctxr")) continue;
        std::string name = folder + h.name_tail; std::vector<unsigned char> copy(h.data);
        hdreg(0, name.c_str(), h.src.c_str(), copy.data(), static_cast<int>(copy.size()));
    }
    using Reg = int (*)(void*, uint32_t, int);
    auto reg = reinterpret_cast<Reg>(g_base + 0x0AEB40);
    reinterpret_cast<void (*)(intptr_t, const char*)>(g_base + 0x025530)(0, folder.c_str());
    int rt = tb ? reg(tb, 0x13000000u | W.WB, 1) : 1;
    int rk = kb ? reg(kb, 0x0A000000u | W.SB, 1) : 0;
    int re = reg(eb, 0x04000000u | W.SZ, 1);
    reinterpret_cast<void (*)()>(g_base + 0x025550)();
    logf("wig: loaded into %s (tri %d bounding %d evm %d)", area, rt, rk, re);
    // Counted by the budget while the cache holds eb (the wig is small and shared by the Raiden
    // looks: never unloaded).
    bool ok = find(0x04000000u | W.SZ) != nullptr;
    if (ok) { W.eb = eb; W.kb = kb; W.tb = tb; heap2_log("wig loaded"); return "READY"; }
    const HeapBlk blocks[] = {{eb, W.evm.size(), 0x04000000u | W.SZ}, {kb, W.kms.size(), 0x0A000000u | W.SB}};
    heap_unload(blocks, 2, tb, W.tri.size());   // what did register is taken out again (as a look's unload)
    W.eb = W.kb = W.tb = nullptr;
    hd_pending_clear(pend0, "wig");
    heap2_log("wig: registration failed (heap differs between copies?), its blocks freed");
    return "registration failed";
}
// The looks with Raiden's bare head (LF_WIG: gbs, rnk; the diving suit's hood covers the hair).
bool look_flag(const std::string& label, uint8_t f) { int i = look_find(label); return i >= 0 && (kLooks[i].flags & f); }
bool wig_look(const std::string& label) { return look_flag(label, LF_WIG); }
bool wig_ready(uint32_t& SZ, uint32_t& SB) {
    if (!g_wig.ok) return false;
    auto find = reinterpret_cast<void* (*)(uint32_t)>(g_base + 0x0AEAE0);
    if (!find(0x04000000u | g_wig.SZ)) return false;
    SZ = g_wig.SZ; SB = find(0x0A000000u | g_wig.SB) ? g_wig.SB : 0;
    return true;
}
// A look's record still describes live heap 2 blocks: the cache holds its kms under 0x0A|S. After an
// area change (0xAAAD0: cache wipe 0xAEAC0, heap rebuild) it is stale and simply forgotten.
bool look_live(const PreparedModel& P) { return P.loaded && P.kb && cache_find(0x0A000000u | P.S) == P.kb; }
// Takes a look's blocks out of heap 2 (heap_unload: cache slots emptied, tri record removed, HD entries
// released, blocks freed through the deferred free) and clears its record; returns the bytes counted.
// The accessories' kms go with the body's blocks; their own banks' tris after (one heap_unload each).
size_t look_unload_record(PreparedModel& P) {
    std::vector<HeapBlk> blocks = {{P.kb, P.kms.size(), 0x0A000000u | P.S}, {P.cb, P.cv2.size(), 0x02000000u | P.S},
                                   {P.fob, P.face_open.size(), 0x0A000000u | P.FO}, {P.fcb, P.face_close.size(), 0x0A000000u | P.FC}};
    for (auto& a : P.acc) blocks.push_back({a.kb, a.kms.size(), 0x0A000000u | a.priv});
    size_t bytes = heap_unload(blocks.data(), static_cast<int>(blocks.size()), P.tb, P.tri.size());
    for (auto& b : P.banks) if (b.tb) bytes += heap_unload(nullptr, 0, b.tb, b.tri.size());
    look_record_clear(P);
    return bytes;
}
// Loads a catalogue model into the current area. Returns "READY" (also when already loaded) or why not.
// at_p1_ctor: called from P1's constructor (P1's look; stage_loader_idle's relaxed check).
std::string model_load(const std::string& label, bool at_p1_ctor = false) {
    auto& P = model_prepare(label);
    if (!P.ok) return "prepare failed: " + P.error;
    using Find = void* (*)(uint32_t);
    auto find = reinterpret_cast<Find>(g_base + 0x0AEAE0);
    uint32_t kk = 0x0A000000u | P.S, kc = 0x02000000u | P.S, kt = 0x13000000u | P.newbank;
    // READY when the body and every accessory are in the cache; a part of the set alone is refused
    // (an area change wipes all of it at once, and a failed load takes all of it out again).
    bool hk = find(kk) != nullptr, hc = find(kc) != nullptr;
    size_t ha = 0;
    for (auto& a : P.acc) ha += cache_find(0x0A000000u | a.priv) != nullptr;
    if (hk && hc && ha == P.acc.size()) return "READY";
    if (hk || hc || ha) return "half loaded: refusing";
    if (!stage_loader_idle(at_p1_ctor)) return "stage loader busy";
    bool need_tri = !tri_bank_present(P.newbank);
    std::vector<bool> bank_tri(P.banks.size());   // per accessory bank: its tri is not there yet
    int ntri = need_tri ? 1 : 0;
    for (size_t i = 0; i < P.banks.size(); ++i) { bank_tri[i] = !tri_bank_present(P.banks[i].newbank); ntri += bank_tri[i] ? 1 : 0; }
    if (at<int>(0x15520E4) + std::max(ntri, 1) > 127) return "tri table full";
    bool helmet = P.FO && !find(0x0A000000u | P.FO);
    size_t heap_need = look_blk(P.kms.size()) + look_blk(P.cv2.size()) + (helmet ? look_blk(P.face_open.size()) + look_blk(P.face_close.size()) : 0) +
                       (need_tri ? look_blk(P.tri.size()) + look_blk(0x460) : 0);
    for (auto& a : P.acc) heap_need += look_blk(a.kms.size());
    for (size_t i = 0; i < P.banks.size(); ++i) if (bank_tri[i]) heap_need += look_blk(P.banks[i].tri.size()) + look_blk(0x460);
    // At P1's constructor the area's own actors are not allocated yet: a larger reserve (5 MB).
    if (std::string b = look_budget_check(heap_need, label.c_str(), at_p1_ctor ? 0x500000 : 0x200000); !b.empty()) return b;
    if (std::string b = cache_room(2 + static_cast<int>(P.acc.size()) + (helmet ? 2 : 0), label.c_str()); !b.empty()) return b;
    using Alloc = void* (*)(int, void**, uint64_t, int);
    auto alloc = reinterpret_cast<Alloc>(g_base + 0x0AAEA0);
    auto* kb = static_cast<unsigned char*>(alloc(2, nullptr, P.kms.size(), 0x80));
    auto* cb = static_cast<unsigned char*>(alloc(2, nullptr, P.cv2.size(), 0x80));
    unsigned char* tb = need_tri ? static_cast<unsigned char*>(alloc(2, nullptr, P.tri.size(), 0x80)) : nullptr;
    // then the accessories' banks and kms, in the table's order (the same sizes and order on both copies)
    std::vector<unsigned char*> btb(P.banks.size(), nullptr), akb(P.acc.size(), nullptr);
    bool got = kb && cb && (!need_tri || tb);
    for (size_t i = 0; got && i < P.banks.size(); ++i)
        if (bank_tri[i] && !(btb[i] = static_cast<unsigned char*>(alloc(2, nullptr, P.banks[i].tri.size(), 0x80)))) got = false;
    for (size_t i = 0; got && i < P.acc.size(); ++i)
        if (!(akb[i] = static_cast<unsigned char*>(alloc(2, nullptr, P.acc[i].kms.size(), 0x80)))) got = false;
    if (!got) {   // nothing registered yet: freed at once
        heap2_free_now(kb); heap2_free_now(cb); heap2_free_now(tb);
        for (auto* b : btb) heap2_free_now(b);
        for (auto* b : akb) heap2_free_now(b);
        heap2_log((std::string("model ") + label + ": heap 2 allocation failed (heap differs between copies?)").c_str());
        return "heap 2 allocation failed";
    }
    std::memcpy(kb, P.kms.data(), P.kms.size()); std::memcpy(cb, P.cv2.data(), P.cv2.size());
    if (tb) std::memcpy(tb, P.tri.data(), P.tri.size());
    for (size_t i = 0; i < P.banks.size(); ++i) if (btb[i]) std::memcpy(btb[i], P.banks[i].tri.data(), P.banks[i].tri.size());
    for (size_t i = 0; i < P.acc.size(); ++i) std::memcpy(akb[i], P.acc[i].kms.data(), P.acc[i].kms.size());
    unsigned char* fob = nullptr; unsigned char* fcb = nullptr;
    if (helmet) {
        fob = static_cast<unsigned char*>(alloc(2, nullptr, P.face_open.size(), 0x80));
        fcb = static_cast<unsigned char*>(alloc(2, nullptr, P.face_close.size(), 0x80));
        if (fob && fcb) { std::memcpy(fob, P.face_open.data(), P.face_open.size()); std::memcpy(fcb, P.face_close.data(), P.face_close.size()); }
        else { heap2_free_now(fob); heap2_free_now(fcb); fob = fcb = nullptr; logf("model %s: no heap 2 room for the helmet pieces (heap differs between copies?)", label.c_str()); }
    }
    char area[16]; current_area(area);
    std::string folder = std::string(region_dir()) + "/stage/" + area + "/cache/";
    uint64_t pend0 = at<uint64_t>(0xAAA478);
    using HdReg = void* (*)(intptr_t, const char*, const char*, void*, int);
    auto hdreg = reinterpret_cast<HdReg>(g_base + 0x017F90);
    int hd = 0;
    for (auto& h : P.hd) {
        if (!need_tri && ends_with(h.name_tail, ".ctxr")) continue;   // the bank's textures are already bound
        std::string name = folder + h.name_tail;
        std::vector<unsigned char> copy(h.data);
        hdreg(0, name.c_str(), h.src.c_str(), copy.data(), static_cast<int>(copy.size()));
        ++hd;
    }
    for (size_t i = 0; i < P.banks.size(); ++i) {   // an accessory bank's textures, when its tri is new
        if (!bank_tri[i]) continue;
        for (auto& h : P.banks[i].ctxr) {
            std::string name = folder + h.name_tail;
            std::vector<unsigned char> copy(h.data);
            hdreg(0, name.c_str(), h.src.c_str(), copy.data(), static_cast<int>(copy.size()));
            ++hd;
        }
    }
    for (auto& a : P.acc) {   // the accessories' HD models
        std::string name = folder + a.cmdl.name_tail;
        std::vector<unsigned char> copy(a.cmdl.data);
        hdreg(0, name.c_str(), a.cmdl.src.c_str(), copy.data(), static_cast<int>(copy.size()));
        ++hd;
    }
    using Reg = int (*)(void*, uint32_t, int);
    auto reg = reinterpret_cast<Reg>(g_base + 0x0AEB40);
    // Every tri before any kms: a kms binds its textures when it is registered (0x95D0F -> 0x83520).
    reinterpret_cast<void (*)(intptr_t, const char*)>(g_base + 0x025530)(0, folder.c_str());
    int rt = tb ? reg(tb, kt, 1) : 1;
    bool acc_ok = true;
    for (size_t i = 0; i < P.banks.size(); ++i)
        if (btb[i]) {
            int r = reg(btb[i], 0x13000000u | P.banks[i].newbank, 1);
            logf("model %s: accessory bank %06X -> %d", label.c_str(), P.banks[i].newbank, r);
            acc_ok = acc_ok && r == 1;
        }
    int rk = reg(kb, kk, 1);
    int rc = reg(cb, kc, 1);
    int rfo = fob ? reg(fob, 0x0A000000u | P.FO, 1) : 0, rfc = fcb ? reg(fcb, 0x0A000000u | P.FC, 1) : 0;
    if (fob) logf("model %s: helmet pieces %06X -> %d, %06X -> %d", label.c_str(), P.FO, rfo, P.FC, rfc);
    for (size_t i = 0; i < P.acc.size(); ++i) {
        int r = reg(akb[i], 0x0A000000u | P.acc[i].priv, 1);
        logf("model %s: accessory %zu %06X -> %d", label.c_str(), i, P.acc[i].priv, r);
        acc_ok = acc_ok && r == 1;
    }
    reinterpret_cast<void (*)()>(g_base + 0x025550)();
    uint64_t pend = at<uint64_t>(0xAAA478);
    char msg[200];
    std::snprintf(msg, sizeof msg, "tri %d kms %d cv2 %d, %zu accessories, %d HD files, HD pending %llu -> %llu", rt, rk, rc, P.acc.size(), hd,
                  static_cast<unsigned long long>(pend0), static_cast<unsigned long long>(pend));
    P.loaded = true; P.kb = kb; P.cb = cb; P.tb = tb; P.fob = fob; P.fcb = fcb;
    for (size_t i = 0; i < P.banks.size(); ++i) P.banks[i].tb = btb[i];
    for (size_t i = 0; i < P.acc.size(); ++i) P.acc[i].kb = akb[i];
    for (auto& a : P.acc) if (cache_find(0x0A000000u | a.priv) != a.kb) acc_ok = false;
    if (rt != 1 || rk != 1 || rc != 1 || !acc_ok || !find(kk) || !find(kc)) {   // what did register is taken out again
        size_t freed = look_unload_record(P);
        hd_pending_clear(pend0, ("model " + label).c_str());
        heap2_log((std::string("model ") + label + ": registration failed (heap differs between copies?), " + std::to_string(freed) + " bytes freed").c_str());
        return std::string("registration failed: ") + msg;
    }
    logf("model %s: loaded into %s as %06X (%s)", label.c_str(), area, P.S, msg);
    heap2_log((std::string("model ") + label + " loaded").c_str());
    return "READY";
}
// ---- gear loader (test only: gear models the area's resident lacks) ------------------------------
// The HF blade (weapon 13; ctor 0x4C3AC0 -> 0x4C39C0 -> 0x4C3530) builds four models through 0x67DF70 (0x4C3559..0x4C3687): hfb_mt 0x928AEA
// (+0x60 and +0x160), hfb_sub_mt 0xEBB2CE, hfb_mineuchi_mt 0x19A17D (+0xA0 / +0x1A0) and
// hfb_mineuchi_sub_mt 0x142438. A missing one makes 0x4C3530 return -1 (0x4C3971), 0x4C39C0 frees
// the actor (0x4C3A65), and the weapon builder 0x53B510 then leaves work+0xB90 and the change flag
// [0x16E9940] as they were (0x53B600 -> 0x53B7AA), so the player's handler 0x526D10 builds again in
// each update (0x526E68..0x526EDE, +0x104 != work+0xB90; a new work has +0xB90 = 0). That retry needs
// a non-null ctor in the table entry 13 [0x97E798], which only the stage's blade plugin NewPluginBlade
// 0x519D30 (run by a blade stage's script, never from code) writes (0x519D7C / 0x519D8A, with
// [0x97E7B8] = 0x51A670, BladeMngAlive [0x16E8F9C] = 1 at 0x519D61 and the attack hook [0x17DF6D8]
// at 0x519E46); its die 0x518ED0 clears them (0x518EEE..0x518EFB). With ctor 0 the builder commits
// work+0xB90 = 13 and work+0xB98 = 0 (0x53B5A5 -> 0x53B608, 0x53B726 / 0x53B72C): no actor, no
// model in hand, no blade attack. On the Plant (w14a) the plugin has not run, so loading the models
// alone does not make the blade usable: gear_missing_model refuses weapon 13 while [0x97E798] is 0,
// and diag.gear reports the plugin's state. Enabling it would also need the rai_blade motions, the
// plugin's table entries and hook, and its shared globals (0x16E8F9C, 0x16E8CF0..CF8, 0x16E8550,
// 0x17DF6D8) made per player; not done. hfb_syutsugen_mt
// 0xEA6EF5 is looked up only when [0x1540048] & 0x800000, and tested (0x4C36C0..0x4C36E9). The
// Plant's resident r_plt0 has none of the four (only the holster helper's hfb_sht / hfb_grip_mount);
// r_vr_b and 17 stages (w43a, a43a, ...) have them, all four with texture bank 0x928AEA (hfb_mt.tri,
// 8 textures). A set is loaded as model_load does, except that each kms goes under the game's own
// key 0x0A000000|hash (0x67DF70 finds it, and ls.give / ls.equip's model check passes) with
// its cmdl as _win/<key>.cmdl, and the bank under a private id (kms+0x10 patched), so a smaller bank
// of the same id in another area is never mixed in. A key the area already has is left alone.
// The area's cache entries are wiped at every area change (0x69FCC -> 0xAAAD0 -> 0xAEAC0): while a
// set is switched on (test command ls.gearload, applied at a lockstep tick on both copies), it is
// loaded again at each epoch's model tick (g_p2cv2_tick, the tick of P2's look), on both copies at
// the same point of the same tick. Until then a player holding the gear has no weapon (the model
// guard skips the build, the handler retries every update while the ctor is set), and it is built on
// the model tick's update on both copies. Real play never switches a set on; lobby starts clear the
// switches.
struct GearSrc { const char* label; const char* stage; uint32_t bank; uint32_t keys[4]; };
const GearSrc kGearCatalogue[] = {
    {"hfb", "w43a", 0x928AEA, {0x928AEA, 0xEBB2CE, 0x19A17D, 0x142438}},   // HF blade (weapon 13)
};
struct PreparedGear {
    std::string error;
    bool ok = false;
    uint32_t bank = 0, newbank = 0;   // the kms' bank in the source stage; the private id it is registered under
    std::vector<std::pair<uint32_t, std::vector<unsigned char>>> kms;   // (hash, kms with kms+0x10 = newbank)
    std::vector<unsigned char> tri;
    std::vector<HdFile> ctxr;         // the bank's HD textures (newbank/_win/...)
    std::map<uint32_t, HdFile> cmdl;  // each kms' HD model (_win/<hash>.cmdl)
    // What gear_load put in heap 2 in this area (look heap budget; gear is never unloaded): each kms
    // block under its key, and the tri (null: the bank was already there). Stale once the cache no
    // longer holds the first kms (an area change).
    std::vector<HeapBlk> held;
    unsigned char* tb = nullptr;
};
std::map<std::string, PreparedGear> g_gear;
bool gear_live(const PreparedGear& P) { return !P.held.empty() && cache_find(P.held[0].key) == P.held[0].p; }
std::vector<std::string> g_gear_on;            // sets switched on (ls.gearload)
std::map<std::string, std::string> g_gear_last;   // each set's last load result (diag.gear)
struct GearReq { std::string set; bool on; uint32_t epoch, tick; };
std::vector<GearReq> g_gear_reqs;                 // ls.gearload requests waiting for their tick
std::map<std::string, uint32_t> g_gear_retry;     // set -> epoch of a pending retry (gear_epoch_tick)
std::map<std::string, int> g_gear_retry_n;
const GearSrc* gear_src(const std::string& label) {
    for (auto& c : kGearCatalogue) if (label == c.label) return &c;
    return nullptr;
}
bool gear_is_on(const std::string& label) { return std::find(g_gear_on.begin(), g_gear_on.end(), label) != g_gear_on.end(); }
// Reads the set's files (no game state is changed: only the region index is read).
PreparedGear& gear_prepare(const std::string& label) {
    auto& P = g_gear[label];
    if (P.ok || !P.error.empty()) return P;
    const GearSrc* g = gear_src(label);
    if (!g) { P.error = "unknown gear set"; return P; }
    ULONGLONG t0 = GetTickCount64();
    std::string base = std::string(region_dir()) + "/stage/" + g->stage + "/";
    auto man = read_csv(base + "manifest.txt"), bp = read_csv(base + "bp_assets.txt");
    if (man.empty() || bp.empty()) { P.error = "no manifest / bp_assets for " + base; return P; }
    auto col1_for = [&](const std::string& suffix) -> std::string {
        for (auto& r : man) if (r.size() >= 2 && ends_with(r[1], suffix)) return r[0];
        return "";
    };
    P.bank = g->bank;
    P.newbank = h24("coop_tex_gear_" + label);
    if (!P.newbank || P.newbank == P.bank) P.newbank = h24("coop_tex_gear2_" + label);
    char b8[16], n8[16];
    std::snprintf(b8, sizeof b8, "%08x", P.bank); std::snprintf(n8, sizeof n8, "%08x", P.newbank);
    for (uint32_t key : g->keys) {
        if (!key) continue;
        char k8[16]; std::snprintf(k8, sizeof k8, "%08x", key);
        std::string kp = col1_for(std::string("/") + k8 + ".kms");
        std::vector<unsigned char> d;
        if (kp.empty() || !read_whole(resolve_path(kp), d)) { P.error = std::string("kms ") + k8 + " not found"; return P; }
        uint32_t km = d.size() >= 0x40 ? *reinterpret_cast<uint32_t*>(d.data()) : 0;
        if (!(km == 0xC81371 || km == 0xB253A3 || km == 0x4DD2C1 || km == 0x4E9AE2)) { P.error = std::string("kms ") + k8 + " check failed"; return P; }
        if ((*reinterpret_cast<uint32_t*>(d.data() + 0x10) & 0xFFFFFF) != P.bank) { P.error = std::string("kms ") + k8 + " uses another bank"; return P; }
        *reinterpret_cast<uint32_t*>(d.data() + 0x10) = P.newbank;
        for (auto& r : bp)
            if (r.size() >= 3 && ends_with(r[2], std::string("/") + k8 + ".cmdl")) {
                HdFile h; h.src = insert_win(r[0]); h.name_tail = std::string("_win/") + k8 + ".cmdl";
                if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "MODL", 4) != 0) { P.error = "cmdl " + h.src; return P; }
                P.cmdl[key] = std::move(h);
                break;
            }
        if (!P.cmdl.count(key)) { P.error = std::string("no cmdl for ") + k8 + " in bp_assets"; return P; }
        P.kms.emplace_back(key, std::move(d));
    }
    std::string tri_p = col1_for(std::string("/") + b8 + ".tri");
    if (tri_p.empty() || !read_whole(resolve_path(tri_p), P.tri)) { P.error = "tri for bank " + std::string(b8) + " not found"; return P; }
    uint32_t tn = P.tri.size() >= 0x20 ? *reinterpret_cast<uint32_t*>(P.tri.data() + 0x10) : 0;
    if (!tn || P.tri.size() < 0x20 + tn * 0xC0ull) { P.error = "tri check failed"; return P; }
    for (auto& r : bp) {
        if (r.size() < 3 || r[2].find(std::string("/") + b8 + "/") == std::string::npos || !ends_with(r[2], ".ctxr")) continue;
        HdFile h; h.src = insert_win(r[0]);
        h.name_tail = std::string(n8) + "/_win/" + r[2].substr(r[2].rfind('/') + 1);
        if (!read_whole(resolve_path(h.src), h.data) || h.data.size() < 4 || std::memcmp(h.data.data(), "TXTR", 4) != 0) { P.error = "ctxr " + h.src; return P; }
        P.ctxr.push_back(std::move(h));
    }
    if (P.ctxr.empty()) { P.error = "no HD textures for bank " + std::string(b8); return P; }
    size_t bytes = P.tri.size(); for (auto& k : P.kms) bytes += k.second.size(); for (auto& h : P.ctxr) bytes += h.data.size(); for (auto& c : P.cmdl) bytes += c.second.data.size();
    P.ok = true;
    logf("gear %s: prepared from %s (%zu kms, bank %06X -> %06X with %u textures, %zu HD textures, %zu bytes, %llu ms)", label.c_str(), g->stage, P.kms.size(), P.bank, P.newbank, tn,
         P.ctxr.size(), bytes, static_cast<unsigned long long>(GetTickCount64() - t0));
    return P;
}
// Registers the set's kms the current area's cache lacks. Returns "READY" (also when nothing was
// missing) or why not.
std::string gear_load(const std::string& label) {
    auto& P = gear_prepare(label);
    if (!P.ok) return "prepare failed: " + P.error;
    std::vector<size_t> need;
    for (size_t i = 0; i < P.kms.size(); ++i) if (!cache_find(0x0A000000u | P.kms[i].first)) need.push_back(i);
    if (need.empty()) return "READY";
    if (!stage_loader_idle()) return "stage loader busy";
    if (at<int>(0x15520E4) >= 127) return "tri table full";
    bool need_tri = !tri_bank_present(P.newbank);
    size_t heap_need = need_tri ? look_blk(P.tri.size()) + look_blk(0x460) : 0;
    for (size_t i : need) heap_need += look_blk(P.kms[i].second.size());
    if (std::string b = look_budget_check(heap_need, ("gear " + label).c_str()); !b.empty()) return b;
    if (std::string b = cache_room(static_cast<int>(need.size()), ("gear " + label).c_str()); !b.empty()) return b;
    using Alloc = void* (*)(int, void**, uint64_t, int);
    auto alloc = reinterpret_cast<Alloc>(g_base + 0x0AAEA0);
    unsigned char* tb = need_tri ? static_cast<unsigned char*>(alloc(2, nullptr, P.tri.size(), 0x80)) : nullptr;
    std::vector<unsigned char*> kb;
    bool got = !need_tri || tb;
    for (size_t i : need) {
        if (!got) break;
        auto* b = static_cast<unsigned char*>(alloc(2, nullptr, P.kms[i].second.size(), 0x80));
        if (!b) { got = false; break; }
        std::memcpy(b, P.kms[i].second.data(), P.kms[i].second.size());
        kb.push_back(b);
    }
    if (!got) {   // nothing registered yet: freed at once
        heap2_free_now(tb); for (auto* b : kb) heap2_free_now(b);
        heap2_log(("gear " + label + ": heap 2 allocation failed (heap differs between copies?)").c_str());
        return "heap 2 allocation failed";
    }
    if (tb) std::memcpy(tb, P.tri.data(), P.tri.size());
    char area[16]; current_area(area);
    std::string folder = std::string(region_dir()) + "/stage/" + area + "/cache/";
    using HdReg = void* (*)(intptr_t, const char*, const char*, void*, int);
    auto hdreg = reinterpret_cast<HdReg>(g_base + 0x017F90);
    uint64_t pend0 = at<uint64_t>(0xAAA478);
    int hd = 0;
    auto hd_add = [&](const HdFile& h) {
        std::string name = folder + h.name_tail;
        std::vector<unsigned char> copy(h.data);
        hdreg(0, name.c_str(), h.src.c_str(), copy.data(), static_cast<int>(copy.size()));
        ++hd;
    };
    if (need_tri) for (auto& h : P.ctxr) hd_add(h);   // else the bank's textures are already bound
    for (size_t i : need) hd_add(P.cmdl[P.kms[i].first]);
    using Reg = int (*)(void*, uint32_t, int);
    auto reg = reinterpret_cast<Reg>(g_base + 0x0AEB40);
    reinterpret_cast<void (*)(intptr_t, const char*)>(g_base + 0x025530)(0, folder.c_str());
    int rt = tb ? reg(tb, 0x13000000u | P.newbank, 1) : 1;
    std::string ks;
    bool all = rt == 1;
    for (size_t j = 0; j < need.size(); ++j) {
        uint32_t key = P.kms[need[j]].first;
        int rk = reg(kb[j], 0x0A000000u | key, 1);
        char b[32]; std::snprintf(b, sizeof b, " %06X %d", key, rk); ks += b;
        all = all && rk == 1;
    }
    reinterpret_cast<void (*)()>(g_base + 0x025550)();
    for (auto& k : P.kms) if (!cache_find(0x0A000000u | k.first)) all = false;
    char msg[96];
    std::snprintf(msg, sizeof msg, "tri %d (%s), %d HD files, kms", rt, need_tri ? "new" : "kept", hd);
    std::vector<HeapBlk> blocks;
    for (size_t j = 0; j < need.size(); ++j) blocks.push_back({kb[j], P.kms[need[j]].second.size(), 0x0A000000u | P.kms[need[j]].first});
    if (!all) {   // what did register is taken out again
        size_t freed = heap_unload(blocks.data(), static_cast<int>(blocks.size()), tb, P.tri.size());
        hd_pending_clear(pend0, ("gear " + label).c_str());
        heap2_log(("gear " + label + ": registration failed (heap differs between copies?), " + std::to_string(freed) + " bytes freed").c_str());
        return std::string("registration failed: ") + msg + ks;
    }
    if (!gear_live(P)) { P.held.clear(); P.tb = nullptr; }   // the previous area's record: gone with its heap
    P.held.insert(P.held.end(), blocks.begin(), blocks.end());
    if (tb) P.tb = tb;
    logf("gear %s: loaded into %s (%s%s)", label.c_str(), area, msg, ks.c_str());
    heap2_log(("gear " + label + " loaded").c_str());
    return "READY";
}
// The look budget (config / shared setting "lookbudget", bytes, default 6 MB): the mod's loads in the
// current area may hold at most this much of heap 2. It replaces the old checks of heap 2's free-byte
// count [0x17DBC54] (0xAB290(2)): each copy read its own count, so a refusal was not sure to land on
// both copies. "used" is recomputed at each check from the live records only (look_live / gear_live /
// the wig's and p2cv2's cache entries), each block counted as look_blk(file size) (the tri also with its
// 0x460-byte bank record): file sizes and cache contents are the same on both copies, so the refusal
// ("look budget for this area used up") is too. With the unload at P2's rebuild only P2's current look
// is held (two during a switch's 32 ticks; the largest look takes about 1 MB), plus P1's look when P1
// wears one (loaded at P1's constructor, the area's first load, counted here like any look, and kept
// for the area: looks_unload_unused leaves g_p1_look_label alone), so the budget bounds gear, the wig
// and failure cases. Heap 2's real headroom per area is in the "look heap:" log lines.
// Backstop after the budget: heap 2's free bytes (0xAB290(2) = [0x17DBC54]) must stay above need +
// reserve, so heap 2 never drops below the game's 1 MB actor floor (reserve 2 MB; P1's look, loaded at
// P1's constructor before the area has built its actors, passes 5 MB). Both copies' heaps have the same
// layout (helper blocks at a constant 0x6FFF80 offset; the old free-count refusals landed on the same
// ticks), so this fires on both copies at the same tick; in normal play the budget fires first. A
// backstop refusal on one copy only means the heaps have diverged (its "look heap:" line shows it).
// To do: tune the 6 MB down (or base it on the measured headroom) once the "after the unload's heap
// pass" lines have been gathered across areas.
int g_look_budget = 6 * 1024 * 1024;
size_t look_heap_used(std::string* parts = nullptr) {
    size_t used = 0;
    auto note = [&](const std::string& what, size_t n) { used += n; if (parts) *parts += " " + what + " " + std::to_string(n); };
    for (auto& [label, P] : g_models) {
        if (!look_live(P)) continue;
        size_t n = look_blk(P.kms.size()) + look_blk(P.cv2.size());
        if (P.fob) n += look_blk(P.face_open.size()) + look_blk(P.face_close.size());
        if (P.tb) n += look_blk(P.tri.size()) + look_blk(0x460);
        for (auto& a : P.acc) if (a.kb) n += look_blk(a.kms.size());
        for (auto& b : P.banks) if (b.tb) n += look_blk(b.tri.size()) + look_blk(0x460);
        note(label, n);
    }
    if (g_wig.eb && cache_find(0x04000000u | g_wig.SZ) == g_wig.eb)
        note("wig", look_blk(g_wig.evm.size()) + (g_wig.kb ? look_blk(g_wig.kms.size()) : 0) + (g_wig.tb ? look_blk(g_wig.tri.size()) + look_blk(0x460) : 0));
    for (auto& [label, G] : g_gear) {
        if (!gear_live(G)) continue;
        size_t n = G.tb ? look_blk(G.tri.size()) + look_blk(0x460) : 0;
        for (auto& b : G.held) n += look_blk(b.n);
        note("gear " + label, n);
    }
    if (g_p2cv2_buf && cache_find(0x02000000u | g_p2cv2_hash) == g_p2cv2_buf) note("p2cv2", look_blk(g_p2cv2_n));
    return used;
}
std::string look_budget_check(size_t need, const char* what, size_t reserve) {
    std::string parts;
    size_t used = look_heap_used(&parts);
    if (used + need > static_cast<size_t>(std::max(g_look_budget, 0))) {
        logf("look heap: %s refused at epoch %u tick %u: needs %zu, %zu of %d used (%s)", what, g_ls_epoch, g_ls_T, need, used, g_look_budget, parts.empty() ? "nothing" : parts.c_str() + 1);
        return "look budget for this area used up";
    }
    uint32_t fr = reinterpret_cast<uint32_t (*)(int)>(g_base + 0x0AB290)(2);
    if (static_cast<uint64_t>(fr) < need + reserve) {
        heap2_log((std::string(what) + ": refused (needs " + std::to_string(need) + " + " + std::to_string(reserve) + "), heap 2 near the game's 1 MB actor floor").c_str());
        return "heap 2 too full";
    }
    return "";
}

// The model P2 should use: a catalogue label (loaded at the load tick) or P1's model ("").
std::string g_p2_model_label;
int g_model_switch = 2;   // "modelswitch": 0 off, 1 controller 2's Select + R1 / L1 cycles P2's tested looks, 2 the guest's look picker in lobby sessions (host's value), the cycle in config-mode lockstep
// The guest's look picker in game (config "lookmenu X Y ROWS", this copy's own): the left column under
// the notices (y 170..266); title at Y, "..." at Y + 16 and Y + 32 + ROWS * 16. Not checked against the
// item box: see a screenshot.
int g_look_x = 20, g_look_y = 282, g_look_rows = 6;
bool g_p1_probe = false;   // config "p1probe 1": log what a P1 look would meet at P1's constructor (logging only)
// P1's look (experimental, p1_look_begin): the catalogue look (LF_P1 only) P1 is built with in story areas.
std::string g_p1_model_label;   // shared (the host's sim setting "p1modellabel", WELCOME); "" = the area's own model
std::string g_p1_own_label;     // this copy's own pick (config p1model, the lobby file's p1look, the host's panel); put back when its guest session ends
std::string g_pref_p1look;      // the lobby file's p1look ("area" or a label; "" not saved yet)
bool g_p1_model_cfg = false;    // config p1model given: the lobby file's p1look does not replace it
bool g_p1_look_on = false;      // P1 was built with g_p1_look_label (its constructor, this area); cleared at that P1's die
std::string g_p1_look_label;
unsigned char* g_p1_look_actor = nullptr;
uint8_t g_p1_look_tag = 0;      // 1 + the look index P1 was last built with (1: the area's own), 0: none yet; sent in the lockstep packets
std::string p2_model_arg() {   // the "model" argument for p2_spawn
    if (g_p2_model_label.empty()) return "";
    auto it = g_models.find(g_p2_model_label);
    if (it == g_models.end() || !it->second.ok) return "";
    char s6[16]; std::snprintf(s6, sizeof s6, "%06x", it->second.S);
    return s6;
}

// P2's saved copy of a per-player global (nullptr if rva is not in kPlayerGlobals).
unsigned char* p2_saved_global(uint32_t rva) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { if (rva >= gl.rva && rva < gl.rva + gl.size) return g_p2_saved.globals + o + (rva - gl.rva); o += gl.size; }
    return nullptr;
}
// Extra per-player globals set at run time (diagnostic: p2.swapextra), swapped like kPlayerGlobals.
std::vector<std::pair<uint32_t, uint32_t>> g_xglobals;
std::vector<unsigned char> g_x_p1, g_x_p2;
void x_save(std::vector<unsigned char>& b) { size_t o = 0; for (auto& [r, n] : g_xglobals) { std::memcpy(b.data() + o, g_base + r, n); o += n; } }
void x_load(const std::vector<unsigned char>& b) { size_t o = 0; for (auto& [r, n] : g_xglobals) { std::memcpy(g_base + r, b.data() + o, n); o += n; } }
// Item HUD suppress bits ([0x17B4974] & 0x3FF; 0x1 = camera viewfinder off) are per player: P2's
// camera item set them every tick and switched P1's viewfinder off too (0x8000, hide all, is shared).
uint32_t g_hb_p1 = 0, g_hb_p2 = 0;
// Weapon status bits [0x17DF7D0] & 0x305 (0x4 Nikita missile flying, 0x100 RGB6 loaded, see the Nikita
// section; 0x1 Stinger missile flying, 0x200 Stinger settling, tested together by the Stinger at
// 0x7156D7, see "Stinger per player") are per player the same way; PSG-1 0x2 stays shared.
constexpr uint32_t kWeaponBitsPerPlayer = 0x305;
uint32_t g_wb_p1 = 0, g_wb_p2 = 0;
void hb_in() {
    auto& w = *reinterpret_cast<uint32_t*>(g_base + 0x17B4974); g_hb_p1 = w & 0x3FF; w = (w & ~0x3FFu) | g_hb_p2;
    auto& b = *reinterpret_cast<uint32_t*>(g_base + 0x17DF7D0); g_wb_p1 = b & kWeaponBitsPerPlayer; b = (b & ~kWeaponBitsPerPlayer) | g_wb_p2;
}
void hb_out() {
    auto& w = *reinterpret_cast<uint32_t*>(g_base + 0x17B4974); g_hb_p2 = w & 0x3FF; w = (w & ~0x3FFu) | g_hb_p1;
    auto& b = *reinterpret_cast<uint32_t*>(g_base + 0x17DF7D0); g_wb_p2 = b & kWeaponBitsPerPlayer; b = (b & ~kWeaponBitsPerPlayer) | g_wb_p1;
}
// A guard update aimed at P2 runs with P2's view exchanged into the live globals (guard_update, see
// "guards see the nearer player"; a sensor update that chose P2 the same, always full: sensor_update);
// P2's saved copy then holds P1's values. A swap nested inside such an update first undoes that
// exchange (so the swap saves and loads true P1 / P2 values) and redoes it after. None is known: the
// hit callbacks and menus run at level 10, outside the guards.
bool g_guard_x = false, g_guard_x_full = false;   // a guard (or sensor) update runs with P2's view (full: guardview 1)
unsigned char* g_guard_p1w = nullptr;             // P1's work while the full view is exchanged
uint64_t g_guard_nested = 0;
void guard_view_xchg(bool full);
// The same for P2's Nikita missile exchanged into a guard update (see "Guards notice P2's missile").
bool g_missile_x = false;
void missile_view_xchg();
void swap_in() {
    if (g_guard_x) { guard_view_xchg(g_guard_x_full); if (g_guard_nested++ < 5) logf("guards: swap inside a guard update (tick %u)", g_ls_T); }
    if (g_missile_x) missile_view_xchg();
    save_globals(g_p1_saved); load_globals(g_p2_saved); if (!g_xglobals.empty()) { x_save(g_x_p1); x_load(g_x_p2); } hb_in(); g_p2_swapped = true;
}
void swap_out() {
    save_globals(g_p2_saved); load_globals(g_p1_saved); if (!g_xglobals.empty()) { x_save(g_x_p2); x_load(g_x_p1); } hb_out(); g_p2_swapped = false;
    if (g_missile_x) missile_view_xchg();
    if (g_guard_x) guard_view_xchg(g_guard_x_full);
}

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

// Script procedure context. Option values can be procedure arguments, read through the current
// frame: [[[0x17DBA00] - 8] + 8][index - 1] (0x0A708D), and locals below the frame (0x0A70C2). The
// player (and the hair) are constructed inside the area's script procedure; the mod constructs P2's
// later, outside any procedure, where that read hit a null frame (crash at 0x0A70A1 after the stairs
// cutscene, whose area builds the player with procedure arguments). So the frame is captured when the
// script runs the constructor and a copy is installed while the mod repeats it.
struct ProcCtx { bool have = false; uint64_t below[32]; uint64_t hdr[2]; uint64_t args[16]; };
bool readable(uint64_t addr, size_t n) {
    MEMORY_BASIC_INFORMATION mi{};
    if (!addr || !VirtualQuery(reinterpret_cast<void*>(addr), &mi, sizeof mi)) return false;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return addr + n <= reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize;
}
bool proc_capture(ProcCtx& c) {
    c.have = false;
    auto f = at<uint64_t>(0x17DBA00);
    if (!f || !readable(f - sizeof c.below, sizeof c.below)) return false;
    std::memcpy(c.below, reinterpret_cast<void*>(f - sizeof c.below), sizeof c.below);   // includes [f-8]
    uint64_t sp = c.below[31];
    if (!readable(sp, sizeof c.hdr)) return false;
    std::memcpy(c.hdr, reinterpret_cast<void*>(sp), sizeof c.hdr);
    std::memset(c.args, 0, sizeof c.args);
    if (c.hdr[1] && readable(c.hdr[1], sizeof c.args)) std::memcpy(c.args, reinterpret_cast<void*>(c.hdr[1]), sizeof c.args);
    c.have = true;
    return true;
}
struct ProcInstall {
    uint64_t old = 0; bool on = false;
    alignas(16) uint64_t frame[33]; uint64_t hdr[2]; uint64_t args[16];
    void install(const ProcCtx& c) {
        if (!c.have) return;
        std::memcpy(frame, c.below, sizeof c.below);
        std::memcpy(args, c.args, sizeof args);
        hdr[0] = c.hdr[0]; hdr[1] = reinterpret_cast<uint64_t>(args);
        frame[31] = reinterpret_cast<uint64_t>(hdr);
        old = at<uint64_t>(0x17DBA00);
        at<uint64_t>(0x17DBA00) = reinterpret_cast<uint64_t>(&frame[32]);
        on = true;
    }
    ~ProcInstall() { if (on) at<uint64_t>(0x17DBA00) = old; }
};
ProcCtx g_p1_proc;
// The script interpreter's own state (0x1674500..: expression/position pointers such as [0x1674530],
// the exec pointer [0x1674968]; 0x17DB900..: argument cursors, the frame [0x17DBA00]). Running a
// constructor from the mod (outside the script that normally runs it) moved [0x1674530], and the area
// script later resumed in the wrong place (crash in the codec after the stairs cutscene). Saved and
// put back around every constructor the mod runs.
struct GclStateGuard {
    unsigned char a[0x500], b[0x120];
    GclStateGuard() { std::memcpy(a, g_base + 0x1674500, sizeof a); std::memcpy(b, g_base + 0x17DB900, sizeof b); }
    ~GclStateGuard() { std::memcpy(g_base + 0x1674500, a, sizeof a); std::memcpy(g_base + 0x17DB900, b, sizeof b); }
};

// ---- P1's leftover drawables --------------------------------------------------------------------
// The draw groups: a pool of 8 slots at 0x17B4CD0 (0x18 bytes each: +0 capacity, +4 count, +8 array
// of drawable pointers, +0x10 tag, nonzero while in use; taken by 0x089990, reset only at startup by
// 0x0895C0). Add 0x0946D0 (sorted by the int16 at +6), remove 0x0940A0 -> 0x089510 (first match,
// nothing when missing); no area change sweeps them, each owner must dequeue before its free. A
// player's die leaves one drawable of its own in group 1 (0x17B4CE8, drawn by 0x095410) behind: the
// mod removes P2's (p2_prims_purge), and P1's leaked the same way, one per P1 life ending (area
// change, game-over CONTINUE). The next area's allocations reuse that memory and 0x095410 then calls
// a garbage +0x20 (guest crash at w01f -> w01b, 2026-12-11, return address 0x095500). So: record the
// drawables that appear during P1's constructor and its first updates, and right after P1's die
// remove any still listed from all 8 groups, each logged with its +0x48 source-file string, +0x30
// and +0x20 (to name the owner). Drawing only: no sim decision reads the groups (an add to a full
// group fails silently). Config "p1drawables 0": log the leftovers, leave them listed (diagnostic).
size_t readable_span(unsigned char* p, size_t want);
int g_p1_prims_mode = 1;                  // config "p1drawables 0|1"
std::vector<unsigned char*> g_p1_prims;   // drawables that appeared with P1 (its ctor and first updates)
int g_p1_prim_watch = 0;                  // P1 updates left to watch for new drawables
unsigned char* g_p1_prims_actor = nullptr;   // the P1 actor they belong to (its die purges them)
unsigned char* draw_group(int i) { return g_base + 0x17B4CD0 + i * 0x18; }
// a group slot's array, or nullptr when the slot is unused or does not look sane
unsigned char** draw_group_arr(unsigned char* grp, int& n) {
    n = 0;
    if (!*reinterpret_cast<uint64_t*>(grp + 0x10)) return nullptr;
    int cap = *reinterpret_cast<int*>(grp), cnt = *reinterpret_cast<int*>(grp + 4);
    auto** arr = *reinterpret_cast<unsigned char***>(grp + 8);
    if (!arr || cnt <= 0 || cap <= 0 || cnt > cap || cap > 4096) return nullptr;
    if (readable_span(reinterpret_cast<unsigned char*>(arr), static_cast<size_t>(cnt) * 8) < static_cast<size_t>(cnt) * 8) return nullptr;
    n = cnt;
    return arr;
}
std::vector<unsigned char*> group_snapshot() {
    std::vector<unsigned char*> v;
    for (int g = 0; g < 8; ++g) {
        int n; auto** arr = draw_group_arr(draw_group(g), n);
        for (int i = 0; i < n; ++i) v.push_back(arr[i]);
    }
    std::sort(v.begin(), v.end());
    return v;
}
void p1_prims_note(const std::vector<unsigned char*>& before) {
    for (auto* q : group_snapshot())
        if (!std::binary_search(before.begin(), before.end(), q) && std::find(g_p1_prims.begin(), g_p1_prims.end(), q) == g_p1_prims.end())
            g_p1_prims.push_back(q);
}
// committed memory that can be read (read-only too, unlike readable_span); 0 when not, else the bytes
// left in its region from p
size_t mem_readable(uint64_t p) {
    MEMORY_BASIC_INFORMATION mi{};
    if (p < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof mi) || mi.State != MEM_COMMIT ||
        (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || mi.Protect == 0) return 0;
    return static_cast<size_t>(static_cast<unsigned char*>(mi.BaseAddress) + mi.RegionSize - reinterpret_cast<unsigned char*>(p));
}
// up to 47 characters of a C string at p ("?" when it is not readable memory); .rdata is read-only
std::string mem_str(uint64_t p) {
    MEMORY_BASIC_INFORMATION mi{};
    if (!mem_readable(p) || !VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof mi)) return "?";
    size_t room = static_cast<size_t>(static_cast<unsigned char*>(mi.BaseAddress) + mi.RegionSize - reinterpret_cast<unsigned char*>(p));
    const char* c = reinterpret_cast<const char*>(p);
    std::string out;
    for (size_t i = 0; i < room && i < 47 && c[i]; ++i) out += (c[i] >= 0x20 && c[i] < 0x7F) ? c[i] : '.';
    return out;
}
void p1_prims_purge(unsigned char* actor) {
    if (!actor || actor != g_p1_prims_actor) return;   // only the P1 that registered them (never P2's die)
    g_p1_prims_actor = nullptr;
    if (g_p1_prims.empty()) return;
    int found = 0;
    for (int g = 0; g < 8; ++g) {
        auto* grp = draw_group(g);
        int n; auto** arr = draw_group_arr(grp, n);
        if (!arr) continue;
        int w = 0;
        for (int i = 0; i < n; ++i) {
            if (std::find(g_p1_prims.begin(), g_p1_prims.end(), arr[i]) == g_p1_prims.end()) { arr[w++] = arr[i]; continue; }
            if (++found <= 16) {
                uint64_t s48 = 0, c30 = 0, c20 = 0;
                if (readable_span(arr[i], 0x50) >= 0x50) { std::memcpy(&s48, arr[i] + 0x48, 8); std::memcpy(&c30, arr[i] + 0x30, 8); std::memcpy(&c20, arr[i] + 0x20, 8); }
                auto rel = [](uint64_t a) { uint64_t b = reinterpret_cast<uint64_t>(g_base); return a >= b && a < b + 0x2000000 ? a - b : a; };
                logf("P1 drawables: %s leftover %p in group %p (slot %d): source \"%s\", +0x30 %llX, +0x20 %llX", g_p1_prims_mode ? "removing" : "found",
                     static_cast<void*>(arr[i]), static_cast<void*>(grp), g, mem_str(s48).c_str(), static_cast<unsigned long long>(rel(c30)), static_cast<unsigned long long>(rel(c20)));
            }
            if (!g_p1_prims_mode) arr[w++] = arr[i];
        }
        *reinterpret_cast<int*>(grp + 4) = w;
    }
    logf("P1 drawables: %d leftovers of %zu recorded%s", found, g_p1_prims.size(), found && !g_p1_prims_mode ? " (left listed: p1drawables 0)" : "");
    g_p1_prims.clear(); g_p1_prim_watch = 0;
}

// P1 look probe (config "p1probe 1", logging only, nothing changed): what building P1 with another
// model would meet at P1's constructor. A model load (model_load) needs the six values
// stage_loader_idle reads, and P1's constructor runs from the area script while game control is
// still in state 0 ([0x15400F8]; set to 1 only after the script, 0x6A10A), so it would need a
// relaxed check; logged here are the six values, [0x17B49C0], the area and stage, and the options'
// "-m" (P1's model: the plain form is 55 6D 06 + a 3-byte hash). The hair constructor's lines say
// whether Raiden's hair is built before or after P1 in an area (a P1 look would skip the hair).
uint64_t g_p1_probe_seq = 0, g_p1_probe_frame = 0;
char g_p1_probe_area[16] = {};
std::string p1_probe_gate() {
    char b[200];
    std::snprintf(b, sizeof b, "[15400F8] %u [15400FC] %d [1659BB0] %u [17B49F8] %d [853038] %lld [AAA478] %llX (idle %s); [17B49C0] %X",
                  at<uint32_t>(0x15400F8), static_cast<int32_t>(at<uint32_t>(0x15400FC)), at<uint32_t>(0x1659BB0), static_cast<int32_t>(at<uint32_t>(0x17B49F8)),
                  static_cast<long long>(at<int64_t>(0x853038)), static_cast<unsigned long long>(at<uint64_t>(0xAAA478)), stage_loader_idle() ? "yes" : "no", at<uint32_t>(0x17B49C0));
    return b;
}
void p1_probe_ctor(uint32_t name) {
    char area[16], stage[16] = {}; current_area(area);
    if (auto* blk = state_block()) std::memcpy(stage, blk + 0x1C, 15);
    char m[96] = "no options";
    if (g_p1_opts_ptr) {
        std::snprintf(m, sizeof m, "no -m");
        for (size_t i = 0; i + 5 < sizeof g_p1_opts; ++i) {
            if (g_p1_opts[i] != 0x55 || g_p1_opts[i + 1] != 'm') continue;
            if (g_p1_opts[i + 2] == 0x06) std::snprintf(m, sizeof m, "-m plain at +%zu: model %06X", i, g_p1_opts[i + 3] | (g_p1_opts[i + 4] << 8) | (g_p1_opts[i + 5] << 16));
            else std::snprintf(m, sizeof m, "-m at +%zu NOT plain (type byte %02X)", i, g_p1_opts[i + 2]);
            break;
        }
    }
    ++g_p1_probe_seq; g_p1_probe_frame = g_frames; std::memcpy(g_p1_probe_area, area, sizeof area);
    logf("p1probe: P1 ctor #%llu (name %06X) frame %llu, area %s stage %s: %s; %s", static_cast<unsigned long long>(g_p1_probe_seq), name,
         static_cast<unsigned long long>(g_frames), area, stage, p1_probe_gate().c_str(), m);
}
void p1_probe_hair(uint32_t name, uint32_t owner) {
    char area[16]; current_area(area);
    bool same = g_p1_probe_seq && std::memcmp(area, g_p1_probe_area, sizeof area) == 0;
    logf("p1probe: hair ctor (name %06X owner %06X) frame %llu, area %s: last P1 ctor #%llu at frame %llu in %s (%s); %s", name, owner,
         static_cast<unsigned long long>(g_frames), area, static_cast<unsigned long long>(g_p1_probe_seq), static_cast<unsigned long long>(g_p1_probe_frame),
         g_p1_probe_seq ? g_p1_probe_area : "-", same ? "same area name: after it, unless the area was rebuilt" : "another area: the hair comes first here", p1_probe_gate().c_str());
}

// P1's look (experimental; config "p1model <label>", the host's panel row P1 LOOK (TEST), shared as
// "p1modellabel"). P1's body is built from the options' -m (0x55 'm' 0x06 + a 3-byte hash): the body
// builder at 0x5332D4 reads option 'm' (0xA73F0), calls 0xA6BD0 and then 0x67DF70(work+0x290, hash,
// flags) at 0x533332 (kms 0x0A|hash), and the player init takes the cv2 0x02|hash (0x5333D2). So, in
// P1's constructor hook, the look is loaded into the area (model_load at_p1_ctor: private slot S, as
// P2's looks) and the 3 bytes of the -m in the script's own option bytes are S for the constructor
// only, then put back: g_p1_opts keeps the area's bytes, so p2_spawn's checks and P2's "SAME AS
// PLAYER 1" (the area's model, with the hair replay) are unchanged. Only in story areas (state block
// +0x1C "r_tnk" / "r_plt": not VR), with [0x17B49C0] 0 and the plain -m; otherwise, or when the load
// is refused, P1 is built normally (logged). The look stays loaded for the area (counted by the look
// budget, never unloaded by P2's switches). CONTINUE and rejoin build P1 again through here.
// Lockstep: chosen outside the ticks, during each copy's own area load, from the shared label and
// the loader / heap state, which are the same on both copies; if the copies still differ (a refusal
// on one only) both screens say so (p1_look_peer) and play goes on. Bone lengths differ from Raiden's
// by about 0.98..1.05: the per-tick fingerprint shows it if a bone-derived position ever drifts.
// Cinematics have no player actor (their own models); scenes that build a dummy (pl_dummy) show the
// area's model; P1's first-person hands come from option 'R' and stay the area's (cosmetic). The
// script's Raiden hair (hooked_hair_ctor, looks without LF_RHAIR) and its close-up body (0x547370) are
// not built for P1 (hooked_closeup_ctor).
// Returns the -m hash's offset in the options when it was patched (saved: the 3 bytes to put back).
size_t p1_look_begin(unsigned char* saved) {
    g_p1_look_on = false; g_p1_look_label.clear(); g_p1_look_actor = nullptr; g_p1_look_tag = 1;
    const std::string lab = g_p1_model_label;
    if (lab.empty()) return 0;
    if (!look_flag(lab, LF_P1)) { logf("P1 look %s: not a P1 look in this build: P1 is built with the area's model", lab.c_str()); return 0; }
    char stage[16] = {};
    if (auto* blk = state_block()) std::memcpy(stage, blk + 0x1C, 15);
    if (std::strncmp(stage, "r_tnk", 5) != 0 && std::strncmp(stage, "r_plt", 5) != 0) { logf("P1 look %s: stage %s is not a story area: the area's model", lab.c_str(), stage); return 0; }
    if (at<uint32_t>(0x17B49C0) != 0) { logf("P1 look %s: [17B49C0] %X: the area's model", lab.c_str(), at<uint32_t>(0x17B49C0)); return 0; }
    size_t m_at = 0;
    for (size_t i = 0; g_p1_opts_ptr && i + 5 < sizeof g_p1_opts; ++i)
        if (g_p1_opts[i] == 0x55 && g_p1_opts[i + 1] == 'm') { if (g_p1_opts[i + 2] == 0x06) m_at = i + 3; break; }
    if (!m_at) { logf("P1 look %s: no plain -m in P1's options: the area's model", lab.c_str()); return 0; }
    std::string r = model_load(lab, true);
    auto it = g_models.find(lab);
    if (r != "READY" || it == g_models.end() || !it->second.ok) { logf("P1 look %s refused: %s; P1 is built with the area's model", lab.c_str(), r.c_str()); return 0; }
    uint32_t S = it->second.S;
    std::memcpy(saved, g_p1_opts_ptr + m_at, 3);
    g_p1_opts_ptr[m_at] = S & 0xFF; g_p1_opts_ptr[m_at + 1] = (S >> 8) & 0xFF; g_p1_opts_ptr[m_at + 2] = (S >> 16) & 0xFF;
    g_p1_look_on = true; g_p1_look_label = lab; g_p1_look_tag = static_cast<uint8_t>(1 + look_find(lab));
    logf("P1 look %s on (slot %06X for the area's %06X, stage %s)", lab.c_str(), S, saved[0] | (saved[1] << 8) | (saved[2] << 16), stage);
    return m_at;
}
// The P1 that was built with the look dies (area change, game over): the look's state goes with it.
void p1_look_die(unsigned char* actor) {
    if (!actor || actor != g_p1_look_actor) return;
    g_p1_look_on = false; g_p1_look_label.clear(); g_p1_look_actor = nullptr;
}
unsigned char* hooked_player_ctor(uint32_t name, uint32_t where) {
    if (!g_spawning) {
        g_p1_cursor = at<uint64_t>(kGclArgCursorRva);
        g_p1_opts_ptr = g_p1_cursor ? *reinterpret_cast<unsigned char**>(g_p1_cursor - 8) : nullptr;
        if (g_p1_opts_ptr) std::memcpy(g_p1_opts, g_p1_opts_ptr, sizeof g_p1_opts);
        char hex[3 * 48 + 1] = {};
        for (int i = 0; i < 48 && g_p1_opts_ptr; ++i) std::snprintf(hex + i * 3, 4, "%02X ", g_p1_opts[i]);
        logf("player ctor: name %06X, GCL cursor %llX, options at %p: %s", name, static_cast<unsigned long long>(g_p1_cursor), g_p1_opts_ptr, hex);
        logf("player ctor: script procedure frame %s", proc_capture(g_p1_proc) ? "captured" : "none");
        if (g_p1_probe) p1_probe_ctor(name);
        // P1's drawables: the constructor's and those of its first 120 updates (hooked_player_update)
        g_p1_prims.clear();
        unsigned char m_saved[3] = {0, 0, 0};
        size_t m_at = p1_look_begin(m_saved);
        auto before = group_snapshot();
        auto* w = g_ctor_hook.call<unsigned char*>(name, where);
        if (m_at) {   // the script's -m bytes back as they were (g_p1_opts never changed)
            std::memcpy(g_p1_opts_ptr + m_at, m_saved, 3);
            g_p1_look_actor = w;
            if (!w) { g_p1_look_on = false; g_p1_look_label.clear(); g_p1_look_tag = 1; logf("P1 look: P1's constructor failed"); }
        }
        p1_prims_note(before);
        g_p1_prims_actor = w; g_p1_prim_watch = w ? 120 : 0;
        logf("P1 drawables: %zu registered by the constructor", g_p1_prims.size());
        return w;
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
// selftrap (see "Self-effect traps" by hooked_traprun): a classified trap's commands run in P2's pass
struct SelfClass;
extern const SelfClass* g_p2_self;   // set while a self-effect trap / callback / helper runs for P2
uint32_t g_p2_ctrl_name = 0;         // P2's own control name ([g_p2+0xB0]) at the start of its update
bool self_helper_update(unsigned char* actor, void (*fn)(unsigned char*));   // true: a self helper, run here
void self_helper_died(unsigned char* actor);
void self_p2_removed();
extern bool g_p2_ckpt_pending;
void trap_relay_run(unsigned char* p1w);   // runs trap entries P2 set off, as P1 (see hooked_traprun)
void exit_gate_after_p1(unsigned char* p1w);   // area exits that wait for both players (see hooked_traprun)
void names_apply_player(unsigned char* actor);   // player names on the life bars (see "player names")
extern int g_ls_role;
unsigned char* g_p1w_cache = nullptr;   // P1's work while P2's update runs ([0x17DF780] is swapped then)
// P1's work wherever [0x17DF780] may hold P2's: in P2's update and in a guard update with guardview
unsigned char* p1_work() { return g_p2_updating ? g_p1w_cache : g_guard_x_full ? g_guard_p1w : at<unsigned char*>(kPlayerWorkRva); }
uint32_t g_p2_own_name = 0x4E6010;
bool g_p2_hair_shadow = true;              // P2's hair-shadow actor (see p2_spawn)         // P2's own trap/control name (P1's is lent during P2's update)
void p2_adopt_equipment(unsigned char* p2);   // P2's weapon / item actors run with P2's globals

// ---- P2's drawables -------------------------------------------------------------------------
// The draw step walks a list of draw entries (head [0x1651188], sentinel 0x16511B0, next at +8); an
// entry's +0x20 points at a group {+4 count, +8 array of drawable pointers}, and 0x095410 calls each
// drawable's [+0x30] with [+0x28]. Drawables registered for P2 (at its spawn and in its first updates)
// were left in those arrays after P2 was destroyed (area change back to the roof, cutscenes), and the
// draw step later called into freed memory. So: remember them, and when P2 is gone remove any that are
// still listed (logged with their callback, so the leak can be fixed at the source).
std::vector<unsigned char*> prim_snapshot() {
    std::vector<unsigned char*> v;
    auto* sentinel = g_base + 0x16511B0;
    auto* e = *reinterpret_cast<unsigned char**>(g_base + 0x1651188);
    for (int k = 0; e && e != sentinel && k < 4096; ++k, e = *reinterpret_cast<unsigned char**>(e + 8)) {
        auto* grp = *reinterpret_cast<unsigned char**>(e + 0x20);
        if (!grp) continue;
        int n = *reinterpret_cast<int*>(grp + 4);
        auto** arr = *reinterpret_cast<unsigned char***>(grp + 8);
        if (!arr || n <= 0 || n > 100000) continue;
        for (int i = 0; i < n; ++i) v.push_back(arr[i]);
    }
    std::sort(v.begin(), v.end());
    return v;
}
std::vector<unsigned char*> g_p2_prims;   // drawables that appeared with P2
int g_p2_prim_watch = 0;                  // P2 updates left to watch for new drawables
int g_p2_prim_purge = 0;                  // ticks left to purge after P2 died
void p2_prims_note(const std::vector<unsigned char*>& before) {
    auto after = prim_snapshot();
    for (auto* q : after)
        if (!std::binary_search(before.begin(), before.end(), q) && std::find(g_p2_prims.begin(), g_p2_prims.end(), q) == g_p2_prims.end())
            g_p2_prims.push_back(q);
}
void p2_prims_purge() {
    if (g_p2_prims.empty()) return;
    auto* sentinel = g_base + 0x16511B0;
    auto* e = *reinterpret_cast<unsigned char**>(g_base + 0x1651188);
    int removed = 0;
    for (int k = 0; e && e != sentinel && k < 4096; ++k, e = *reinterpret_cast<unsigned char**>(e + 8)) {
        auto* grp = *reinterpret_cast<unsigned char**>(e + 0x20);
        if (!grp) continue;
        int n = *reinterpret_cast<int*>(grp + 4);
        auto** arr = *reinterpret_cast<unsigned char***>(grp + 8);
        if (!arr || n <= 0 || n > 100000) continue;
        int w = 0;
        for (int i = 0; i < n; ++i) {
            if (std::find(g_p2_prims.begin(), g_p2_prims.end(), arr[i]) != g_p2_prims.end()) {
                ++removed;
                if (removed <= 16) logf("P2 drawables: removing leftover %p from group %p (draw entry %p)", static_cast<void*>(arr[i]), static_cast<void*>(grp), static_cast<void*>(e));
                continue;
            }
            arr[w++] = arr[i];
        }
        *reinterpret_cast<int*>(grp + 4) = w;
    }
    if (removed) logf("P2 drawables: removed %d leftovers of %zu", removed, g_p2_prims.size());
}

void hooked_player_update(unsigned char* actor) {
    names_apply_player(actor);
    // diag.shared / diag.p1update only snapshot .data around the update call; the update's flow
    // must be the same with and without them (they used to take their own path, which skipped the
    // lent name, the P2 pass and the trap relay: armed on one copy, they desynced lockstep, w12b
    // epoch 4).
    const bool sh = g_sh_ticks > 0 && g_p2 && !g_view_active;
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
        g_p2_own_name = p2_name;
        g_p2_ctrl_name = *reinterpret_cast<uint32_t*>(actor + 0xB0);   // before the zone check lends P1's name there
        if (g_cam_twin && p1w) *reinterpret_cast<uint32_t*>(actor + 0x190) = *reinterpret_cast<uint32_t*>(p1w + 0x190);
        std::vector<unsigned char*> pb;
        if (g_p2_prim_watch > 0 || g_p2) pb = prim_snapshot();
        inv_before_p2();
        g_p1w_cache = at<unsigned char*>(kPlayerWorkRva);
        swap_in();
        at<uint32_t>(0x16E9944) = 0;   // P2's item-change flag (the item menu clears only P1's)
        if (sh) sh_snap();             // diag
        g_p2_updating = true;
        g_update_hook.call<void>(actor);
        g_p2_updating = false;
        if (sh) sh_collect(g_sh_p2);   // diag
        p2_adopt_equipment(actor);
        { size_t n0 = g_p2_prims.size(); p2_prims_note(pb); if (g_p2_prim_watch > 0) --g_p2_prim_watch; if (g_p2_prims.size() != n0) logf("P2 drawables: %zu so far", g_p2_prims.size()); }
        // the player writes its camera target into slot 0's entry of the per-slot table 0x15401A0
        // (16 bytes per slot, read by the camera objects of that slot); give it to slot 1
        if (g_cam_twin) std::memcpy(g_base + 0x15401B0, g_base + 0x15401A0, 16);
        // The first-person camera (mode 4, flag 0x100) takes its rotation from a per-slot table,
        // [0x17B4950 + slot*8] (0x6B76C, 0x6BD98); the player writes only slot 0's entry, so P2's
        // first-person camera (slot 1) looked level and straight ahead: give it P2's rotation.
        if (g_cam_twin) std::memcpy(g_base + 0x17B4958, g_base + 0x17B4950, 8);
        swap_out();
        inv_after_p2();
        *reinterpret_cast<uint32_t*>(actor + 0x190) = p2_name;
        trap_relay_run(at<unsigned char*>(kPlayerWorkRva));
        ++g_p2_updates;
        if (sh && --g_sh_ticks == 0) sh_report();   // diag
        if (diag) { --g_p2_diag_updates; logf("P2 update %llu diff:", static_cast<unsigned long long>(g_p2_updates)); log_data_diff("p2upd", 120); }
        return;
    }
    const bool p1diag = g_p1_diag_updates > 0 && actor && actor == at<unsigned char*>(kPlayerWorkRva);
    if (p1diag) snap_data();   // diag (g_snap; sh_snap uses g_sh_before)
    if (sh) sh_snap();         // diag
    if (g_p1_prim_watch > 0 && actor && actor == g_p1_prims_actor) {   // P1's first updates (see P1's leftover drawables)
        auto before = group_snapshot();
        g_update_hook.call<void>(actor);
        size_t n0 = g_p1_prims.size();
        p1_prims_note(before);
        if (--g_p1_prim_watch == 0 || g_p1_prims.size() != n0) logf("P1 drawables: %zu so far", g_p1_prims.size());
    } else g_update_hook.call<void>(actor);
    if (sh) sh_collect(g_sh_p1);   // diag
    if (p1diag) { --g_p1_diag_updates; logf("P1 update diff:"); log_data_diff("p1upd", 120); }
    if (g_ls_role && actor && actor == at<unsigned char*>(kPlayerWorkRva)) exit_gate_after_p1(actor);
}

// ---- P2's helper actors (p2helpers 1, default on) ----------------------------------------------
// The player constructor runs while P1's "current player" globals are loaded, so the helper actors
// it creates for P2 (e.g. 0x5ADFD0, 0x57DCE0: they kept [0x17DF790] = P1's work+0x1690) point into
// P1's work, and they update outside the players' updates, where the globals are P1's. After the
// spawn, pointers into P1's work in those actors are moved to the same offset in P2's work, and
// their updates run with P2's globals swapped in (like P2's own update). P2's cameras are left alone.
bool g_p2_helpers = true;
bool g_p2_bit37 = true;   // config "p2bit37 0": leave P2's init tests of status bit 37 alone
std::string g_p2_model;   // config "p2model <name|hash>": P2's model in lockstep (default: P1's)
std::map<unsigned char*, uint64_t> g_p2h_orig;   // P2 helper actor -> its real update
std::map<unsigned char*, uint64_t> g_p2h_die;    // P2 helper actor -> its real die callback
bool g_p2h_active = false;                       // inside a P2 helper's update (globals swapped to P2)
uint64_t g_p2h_dies = 0;
// Ninja look on the Tanker: the visor is closed. The face actor (update 0x578FD0) shows +0x60 (open
// piece) unless P2 wears goggles, then +0x64 (closed); after its update the open one is swapped for
// the closed one (what 0x578FD0 itself writes at 0x57900F with goggles). Render state only.
bool g_nin_visor_tanker = true;
bool tanker_now();
// Helmet pieces (attach actors, update 0x276530; the attached model at +0x68) only get view 0's hide
// bit 0x1000 from their update; P2's first person hides P2's body with 0x2000 (view 1), so P2's own
// view looked out from inside the helmet. They now copy the body's per-view hide bits. The same for
// a look's accessories (p2_make_accessories: attach actors adopted as twins).
void p2_attach_hide(unsigned char* a, uint64_t orig) {
    if (orig != reinterpret_cast<uint64_t>(g_base + 0x276530) || !g_p2) return;
    auto* obj = *reinterpret_cast<unsigned char**>(a + 0x68);
    auto* body = *reinterpret_cast<unsigned char**>(g_p2 + 0x290);
    if (!obj || !body) return;
    auto& f = *reinterpret_cast<uint32_t*>(obj + 0x58);
    f = (f & ~0x3000u) | (*reinterpret_cast<uint32_t*>(body + 0x58) & 0x3000u);
}
// P2's held camera (item update 0x4EDA20, model at +0x60): in first person the game hides it with
// view 0's bit 0x1000 only (both players' models read D012; its own attachment update rewrites the
// bits every frame, so a change after the item's update does not stick). At draw time: the guest's
// draw (view 1) also hides it when 0x1000 is set; the host's draw (view 0) shows it (P2's own hide).
extern std::map<unsigned char*, uint64_t> g_p2h_orig;
unsigned char* p2_held_item_model() {
    if (!g_p2) return nullptr;
    auto* it = *reinterpret_cast<unsigned char**>(g_p2 + 0xBC0);
    if (!it) return nullptr;
    auto o = g_p2h_orig.find(it);
    uint64_t upd = o != g_p2h_orig.end() ? o->second : *reinterpret_cast<uint64_t*>(it + 8);
    if (upd != reinterpret_cast<uint64_t>(g_base + 0x4EDA20)) return nullptr;
    return *reinterpret_cast<unsigned char**>(it + 0x60);
}
void p2_visor_force(unsigned char* a, uint64_t orig) {
    p2_attach_hide(a, orig);
    if (!g_nin_visor_tanker || orig != reinterpret_cast<uint64_t>(g_base + 0x578FD0) || !tanker_now()) return;
    auto* open = reinterpret_cast<int32_t*>(a + 0x60); auto* close = reinterpret_cast<int32_t*>(a + 0x64);
    if (*open != 0) { *close = *open; *open = 0; }
}
void p2_adopt_tree(unsigned char* a, int d);
void p2_adopt_singletons();
void p2h_thunk(unsigned char* actor) {
    auto it = g_p2h_orig.find(actor);
    if (it == g_p2h_orig.end()) return;
    auto fn = reinterpret_cast<void (*)(unsigned char*)>(it->second);
    uint64_t orig = it->second;
    if (self_helper_update(actor, fn)) return;   // selftrap: a self-effect trap's timer / effect
    if (!g_p2 || g_p2_updating || g_p2h_active) { fn(actor); p2_visor_force(actor, orig); return; }
    auto pb = prim_snapshot();
    swap_in();
    g_p2h_active = true;
    fn(actor);
    // What P2's weapon / item makes in its own update (the PSG-1's scope HUD 0x4E7120 and the scope
    // overlay 0x70ED20, the goggles' screen filter 0x71D6E0 / 0x71D760) is adopted at once, before
    // its first update could run with P1's globals (it would make or show P1's scope overlay).
    if (g_p2 && (actor == *reinterpret_cast<unsigned char**>(g_p2 + 0xB98) || actor == *reinterpret_cast<unsigned char**>(g_p2 + 0xBC0))) {
        p2_adopt_tree(actor, 0);
        p2_adopt_singletons();
    }
    g_p2h_active = false;
    swap_out();
    p2_visor_force(actor, orig);
    p2_prims_note(pb);
}
// Their die callbacks too: they unlink what they registered (draw entries etc.) through the
// "current player" globals; run with P1's, P2's entries stayed in the draw lists after the helper
// was freed, and a cutscene that removes P2 mid-area crashed the draw step (call through freed memory).
void p2h_die_thunk(unsigned char* actor) {
    auto it = g_p2h_die.find(actor);
    if (it == g_p2h_die.end()) return;
    auto fn = reinterpret_cast<void (*)(unsigned char*)>(it->second);
    g_p2h_die.erase(it);
    g_p2h_orig.erase(actor);
    self_helper_died(actor);
    ++g_p2h_dies;
    if (g_p2_updating || g_p2h_active) { fn(actor); return; }
    swap_in();
    g_p2h_active = true;
    fn(actor);
    g_p2h_active = false;
    swap_out();
}
// P2's weapon and item actors (work+0xB98 / +0xBC0, built by 0x53B510 / 0x53AC80 inside P2's
// update when P2's equipped id changes) are adopted like the helpers, so the gun's update and die
// (player index, hands pointer, magazine, status bits) run with P2's globals.
void p2_adopt_one(unsigned char* a, uint32_t off);
void p2_adopt_tree(unsigned char* a, int d);
void p2_adopt_equipment(unsigned char* p2) {
    for (uint32_t off : {0xB98u, 0xBC0u}) {
        auto* a = *reinterpret_cast<unsigned char**>(p2 + off);
        p2_adopt_one(a, off);
        // The BDU (update 0x4B4C90) keeps a second actor at +0x160 (L3, update 0x4B5370, made at
        // 0x4B5998 and not linked as a child) that copies the body / hands hide bits and tests the
        // state block's +0x114 bit 0x40 (per player) before 0x5514D0 on the wearer's body: P2's
        // must run with P2's block. The BDU's die destroys it (0x4B55B2).
        if (a && off == 0xBC0) {
            auto o = g_p2h_orig.find(a);
            if (o != g_p2h_orig.end() && o->second == reinterpret_cast<uint64_t>(g_base + 0x4B4C90))
                p2_adopt_one(*reinterpret_cast<unsigned char**>(a + 0x160), 0x160);
        }
        // its children (camera: zoom sound, viewfinder HUD + its text actor, film-slot batch, photo
        // actor...): the game links them first child +0x38, next sibling +0x48 (0xA9470 / 0xA8910)
        if (a) p2_adopt_tree(a, 0);
    }
    p2_adopt_singletons();
}
// P2's scope overlay ([0x16ED100] in P2's globals: call with them loaded) is not a child of anything
// (0x70ED20 makes it with 0xA89E0 and keeps only the global); its die (0x70E4E0) clears the global,
// so it must run with P2's.
// P2's Nikita missile ([0x16E8950] in P2's globals) is not a child either (0x4EBC20 makes it with
// 0xA89E0); adopted right after the launcher's update that fired it, before its first update.
void p2_adopt_singletons() {
    if (auto* ov = at<unsigned char*>(0x16ED100)) p2_adopt_one(ov, 0x2000);
    if (auto* m = at<unsigned char*>(0x16E8950)) p2_adopt_one(m, 0x3000);
}
void p2_adopt_tree(unsigned char* a, int d) {
    if (d > 4) return;
    int n = 0;
    for (auto* c = *reinterpret_cast<unsigned char**>(a + 0x38); c && n < 64; c = *reinterpret_cast<unsigned char**>(c + 0x48), ++n) {
        uint64_t u = *reinterpret_cast<uint64_t*>(c + 8);
        if (u != reinterpret_cast<uint64_t>(g_base + 0x57A800)) p2_adopt_one(c, 0x1000);   // not the zoom camera (a camera actor)
        p2_adopt_tree(c, d + 1);
    }
}
void p2_adopt_one(unsigned char* a, uint32_t off) {
    {
        if (!a || g_p2h_orig.count(a)) return;
        uint64_t upd; std::memcpy(&upd, a + 8, 8);
        uint64_t die; std::memcpy(&die, a + 0x20, 8);
        if (!upd || upd == reinterpret_cast<uint64_t>(&p2h_thunk)) return;
        g_p2h_orig[a] = upd;
        self_helper_died(a);   // a stale self-helper entry at a reused address (self_run marks its own after this)
        uint64_t t = reinterpret_cast<uint64_t>(&p2h_thunk); std::memcpy(a + 8, &t, 8);
        if (die) { g_p2h_die[a] = die; uint64_t dt = reinterpret_cast<uint64_t>(&p2h_die_thunk); std::memcpy(a + 0x20, &dt, 8); }
        if (upd == reinterpret_cast<uint64_t>(g_base + 0x4EDA20))   // the camera item reads its pad at +0xD0 (0x4EDB50): P2's
            *reinterpret_cast<uint64_t*>(a + 0xD0) = reinterpret_cast<uint64_t>(g_base + 0x167D738);
        logf("P2 equip adopt: +%X actor %p update %06X (frame %llu)", off, static_cast<void*>(a),
             static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)), static_cast<unsigned long long>(g_frames));
    }
}

// The knock-down / stun path (0x52789A, 0x52797E) indexes a slot array at 0x17DF7E4 by the pad
// index; for P2 (pad 1) that is 0x17DF7E8, P2's player index, which it rewrote to 3. P2 uses its
// own (swapped) slot 0 instead.
// The player creates its first-person aim camera (id 0x1BF6B8) in its own director slot (init
// 0x52F8DF: slot = player index [0x17DF7E8]), but the hands helper (0x57D4B9) and a scope weapon
// (0x715E45) look it up with the slot hard-coded to 0 (xor edx,edx; call 0x075560). P2's hands drove
// P1's aim camera and P2's own stayed at the origin (P2's screen went blue when aiming). They now
// look in the current player's slot.
// The camera item's zoom camera (0x4EE18D), the scope zooms (0x713542, 0x717690) are created with
// P1's first-person camera [0x17DF6A0] and pad 0 (0x167D710) hard-coded; P2's went into slot 0.
// They now take the current player's (P2 while P2's update or an adopted P2 helper runs).
SafetyHookMid g_zoomcam_mid[3];
extern bool g_p2h_active;
void zoomcam_mid(SafetyHookContext& ctx) {
    // the zoom camera registers in the slot of the camera it is given ([cam+0xA4], 0x57ADF1);
    // [0x17DF7E8] reads 0 in P2's update too, so the current player is taken from the swap state
    uint32_t i = (g_p2_updating || g_p2h_active) ? 1 : 0;
    ctx.rdx = at<uint64_t>(0x17DF6A0 + i * 8);
    ctx.r8 = reinterpret_cast<uintptr_t>(g_base + 0x167D710 + i * 0x28);
}
// The camera's viewfinder (0x4A3F10) takes slot 0's chosen camera (xor ecx,ecx; call 0x80E90 at
// 0x4A3F1D) to draw against: P2's (adopted, runs as P2) takes slot 1, where P2's zoom camera is.
SafetyHookMid g_vfslot_mid, g_vfslot_more[7];
void vfslot_mid(SafetyHookContext& ctx) { if (g_p2_updating || g_p2h_active) ctx.rcx = 1; }
// The same slot-0 lookup (call 0x80E90 with ecx 0) in the other item HUDs and scopes (all run as P2
// for P2's: weapon / item actors and their children are adopted): the PSG-1 scope HUD 0x4E6F10's
// first state (0x4E706B) and the scope overlay's init (0x70E582: it follows that camera's zoom
// +0x20); the PSG-1 itself (0x713688: its zoom step writes the chosen camera's +0x20, so P2's zoom
// changed P1's camera); the thermal goggle HUD's states (0x71A7A1, 0x71A964, 0x71AD03, 0x71AF5A); the
// NVG HUD's (0x71B45B, 0x71B763, 0x71B9BB, 0x71BB28); the Stinger lock-on HUD (0x4A0381, 0x4A2A80,
// 0x4A3DCC: it projects targets with that camera). The running states take it again every tick and
// subtract the angles the first state stored (scope HUD +0x68 at 0x4E70DE, goggle HUDs +0x118 at
// 0x71A90C / 0x71B5C8) from the chosen camera's +0x90/+0x92, so both must come from the same slot:
// the PSG-1 scope HUD's running state 0x4E7210 -> 0x4E72A0 (0x4E72CA), the thermal HUD's 0x71AC90
// (0x71ACC5, 0x71AE73, 0x71B17E) and the NVG HUD's 0x71B700 (0x71B72E, 0x71B8D7, 0x71BD42).
// The Nikita missile HUD (0x4F8DF0, a child of the launcher: adopted for P2's) the same way: its
// first state stores the chosen camera's +0x90 (0x4F8F1A), the running state 0x4F98D0 takes it
// again (0x4F98E9, 0x4F9A7F; stored back at 0x4F9C80) and moves the reticle by the change (0x4F9040,
// 0x4F9064): P2's followed P1's camera. HUD state only (layout elements and the HUD's own fields).
// Each site is checked to be a call to 0x80E90.
constexpr uint32_t kHudSlotCalls[] = {0x4E706B, 0x4E72CA, 0x70E582, 0x713688,
                                      0x71A7A1, 0x71A964, 0x71ACC5, 0x71AD03, 0x71AE73, 0x71AF5A, 0x71B17E,
                                      0x71B45B, 0x71B72E, 0x71B763, 0x71B8D7, 0x71B9BB, 0x71BB28, 0x71BD42,
                                      0x4A0381, 0x4A2A80, 0x4A3DCC,
                                      0x4F8F1A, 0x4F9064, 0x4F98E9, 0x4F9A7F};
SafetyHookMid g_hudslot_mid[sizeof kHudSlotCalls / sizeof kHudSlotCalls[0]];
// The Stinger lock-on HUD also takes slot 0's eye (ecx 0; call 0x80E60: [0x1540C40]+0xAE0+slot*0xBD0)
// for the eye-to-target distance (0xAF5C0 to [0x16753C0]) that scales the lock frame [0x16753F8]
// (0x4A16F3, 0x4A345F) and its size (0x4A09F2..0x4A0A2E): P2's frame was sized for P1's distance.
// hudslot_mid gives P2's slot 1 (only when slot 1 has a chosen camera, so its eye is live).
// The Nikita missile HUD's target marks (0x4F9250) take slot 0's eye too (0x4F95EC) for the distance
// that sizes each mark.
constexpr uint32_t kHudEyeCalls[] = {0x4A0846, 0x4A09F2, 0x4A16C0, 0x4A342C, 0x4F95EC};
SafetyHookMid g_hudeye_mid[sizeof kHudEyeCalls / sizeof kHudEyeCalls[0]];
// Only when slot 1 has a chosen camera (0x80E90: [[0x1540C40] + slot*0xBD0 + 0xBF0]; the callers use
// the result without a null test), e.g. not with "camtwin 0" before P2 zooms: then slot 0 as before.
void hudslot_mid(SafetyHookContext& ctx) {
    if (!(g_p2_updating || g_p2h_active)) return;
    auto* dir = at<unsigned char*>(0x1540C40);
    if (dir && *reinterpret_cast<uint64_t*>(dir + 0xBD0 + 0xBF0)) ctx.rcx = 1;
}
// The Stinger (ctor 0x7158C0) takes the first-person camera [0x17DF6A0 + i*8] with i = [0x17DF7E8]
// (0x715975), which reads 0 in P2's update: P2's Stinger kept P1's camera at +0x110. At 0x71597C
// (mov rax,[rcx+rax*8]) the index becomes 1 for P2, as zoomcam_mid does.
SafetyHookMid g_stgcam_mid;
void stgcam_mid(SafetyHookContext& ctx) { if (g_p2_updating || g_p2h_active) ctx.rax = 1; }
// The Stinger's update 0x7151F0 tests the fire button in pad 0's held bits [0x167D714] (0x715388,
// 0x71555D) & [0x97FEE4]: P2's Stinger fired and locked with P1's buttons. Right after each load
// (0x715394, 0x715569: ecx holds the bits at both) P2's are put in: [0x167D73C] (pad 1, +0x28).
SafetyHookMid g_stgpad_mid[2];
void stgpad_mid(SafetyHookContext& ctx) {
    if (g_p2_updating || g_p2h_active) ctx.rcx = (ctx.rcx & ~0xFFFFFFFFull) | *reinterpret_cast<uint32_t*>(g_base + 0x167D73C);
}
// Stinger per player. The lock target [0x17DF6D0], the missile spawn gate / count [0x16E83F0] /
// [0x16E83F4] (kPlayerGlobals) and the weapon bits 0x1 / 0x200 of [0x17DF7D0] (kWeaponBitsPerPlayer)
// are per player: each player's HUD keeps its own lock, P2's shot is not dropped while P1's missile
// flies (the gate 0x4AB2E9) or settles (0x7156D7: test [0x17DF7D0],0x201), and the reverse.
// P2's missile must then run with P2's globals: its update clears the gate (0x4A9C30), its die the
// gate and count (0x4A9FCA..0x4A9FEA) and it homes on [0x17DF6D0] (0x4A89EF, 0x4A8C33, 0x4AA44E). The
// spawn 0x4AB2D0 makes it with 0xA89E0(8, 0x490, 0x2000) (L8, not a child), sets update 0x4A88E0 and
// die 0x4A9F80 (0xA9460 at 0x4AB39D) and calls its init 0x4AA000 at 0x4AB3D2 (rcx = rbx = the missile):
// a P2 missile is adopted there, before its init. A failed init destroys it at 0x4AB3E0 (its die then
// runs through p2h_die_thunk, directly: P2's globals are live). Adopt tag 0x5000 (0x4000 is selftrap).
// The missile position [0x16E99A0] stays shared (last writer wins), the HUD-off bit 0x8000 of
// [0x17B4974] too. INFERRED: enemy 0x5937A0 sees only P1's missile bit (0x593892 / 0x59392E).
SafetyHookMid g_stgmsl_mid;
uint64_t g_stg_adopts = 0;
void stgmsl_mid(SafetyHookContext& c) {
    if (!(g_p2_updating || g_p2h_active)) return;
    p2_adopt_one(reinterpret_cast<unsigned char*>(c.rbx), 0x5000);
    ++g_stg_adopts;
}
// The camera item's "looking through" test reads the holder's body flags & 0x1000 (0x4EDA63): view
// 0's first-person hide bit; P2's first person sets 0x2000 (0x1000 << pad index, 0x52A3F2).
SafetyHookMid g_camfp_mid;
void camfp_mid(SafetyHookContext& c) {
    if (!(g_p2_updating || g_p2h_active) || !g_p2 || !c.rax) return;
    uint32_t f = *reinterpret_cast<uint32_t*>(c.rax + 0x58), own = 0x1000u << *reinterpret_cast<int*>(g_p2 + 0x1428);
    static unsigned char fake[0x60];
    *reinterpret_cast<uint32_t*>(fake + 0x58) = (f & ~0x1000u) | ((f & own) ? 0x1000u : 0u);
    c.rax = reinterpret_cast<uintptr_t>(fake);
}
// The goggles' update 0x717A60 turns its HUD on only in first person, tested as view 0's hide bit on
// the holder's body (0x717ADE: test [body+0x58],0x1000; else HUD-off bits 0xC of [0x17B4974], per
// player); P2's first person sets 0x2000. camfp_mid serves this test too (g_gogfp_mid).
SafetyHookMid g_gogfp_mid;
// The player's Stinger action 0x51F080 writes the fire event (work+0xB94 = 2, read by the launcher's
// update at 0x7156D2 through its +0xF8) only when [body+0x58] & 0x1000 (0x51F1A4) and the fire button
// is down; otherwise 1. P2's first person sets 0x2000, so P2's Stinger never fired. camfp_mid serves
// this test too (g_stgfp_mid); rax is reloaded at 0x51F1AD and unused at the je target 0x51F1C5.
SafetyHookMid g_stgfp_mid;
// The viewfinder's shutter reads pad 0's presses [0x167D718] (0x4A3FDD, 0x4A4019): P2's are [0x167D740].
SafetyHookMid g_shutter_mid[2];
void shutter_mid(SafetyHookContext& c) { if (g_p2_updating || g_p2h_active) c.rax = (c.rax & ~0xFFFFFFFFull) | *reinterpret_cast<uint32_t*>(g_base + 0x167D740); }
SafetyHookMid g_aimcam_mid[2];
void aimcam_slot_mid(SafetyHookContext& ctx) { ctx.rdx = at<uint32_t>(0x17DF7E8); }
SafetyHookMid g_p2_index_mid[2];
void p2_index_mid(SafetyHookContext& ctx) {
    if (g_p2 && ctx.rdi == reinterpret_cast<uintptr_t>(g_p2)) ctx.rcx = 0;
}

// ---- Nikita (weapon 6) for P2 -------------------------------------------------------------------
// The launcher (weapon update 0x4B8CD6.., ctor 0x4B9760) fires at 0x4B8ED9: the missile's start point
// is P1's first-person camera [0x17DF6A0] (hard-coded entry 0), its direction the look angles
// [0x17B4950] (per player, swapped), and it builds the missile 0x4EBC20(matrix, owner control, 3,
// index = launcher +0x184 = [0x17DF7E8] at the launcher's ctor 0x4B96D3, 0 in P2's update).
// The missile (0x5F0 bytes, L6, update 0x4EA050, die 0x4EB0E0, init 0x4EB1D0) keeps that index at
// +0x5A0 and uses it for two kinds of things:
// - per player state arrays: [0x17DF7E4 + i*4] (missile state 1 flying / 2 / 3 / 4, read by the player
//   and the launcher at index 0; i = 1 would be 0x17DF7E8, the player index) and the camera target
//   [0x15401A0 + i*16] (0x4EB584). Both are P2's swapped copies at index 0.
// - per view / camera slot things: the camera slot flag 0x80BB0(i) (0x4EA220, 0x4EB4FB, 0x4EBE99),
//   the slot's eye / chosen camera 0x80E60(i) / 0x80E90(i) (0x4EBD75, 0x4EBDBD: hide the missile
//   model when the camera is on it), the model's view hide bit 0x1000 << i (0x4EAD45, 0x4EBDAF,
//   0x4EBDEF) and the view's room [0x17B4910 + i*4] (0x4EADAB). These must be view 1 for P2.
// Its camera (0x6BAF0(0x167507, slot, 2, 0) at 0x4EB454: one per slot, 0x75560 matches id and slot)
// goes in slot [0x17DF7E8] (0x4EB442), its pad pointer +0x598 = 0x167D710 + i*0x28 (0x4EB537: buttons
// +4, analog +0x12/+0x16 in the throttle 0x4EBD50), but the steering 0x4EAED0 reads pad 0's analog
// bytes +0x14 / +0x15 [0x167D724] / [0x167D725] hard-coded (0x4EAEFB, 0x4EAF2F; which stick these are
// is not verified: the raw report's order is right x, right y, left x, left y).
// Missile globals, per player now (kPlayerGlobals): the pointer [0x16E8950] (set 0x4EBCFD, cleared
// by the die 0x4EB18C, read only by 0x4EB1A0), the fuel left word [0x17DF7E2] (the missile HUD's fuel
// bar, 0x4F9C38 in its running state 0x4F98D0, reads it with the shared max [0x17DF7E0]; P2's HUD is
// adopted, so it reads P2's), the position copy [0x16E9990] (written only by the
// missile: 0x4EAD62, 0x4EB5D2) and the bits 0x104 of [0x17DF7D0] (0x4 missile flying: init 0x4EB5BA,
// die 0x4EB134, read by the player 0x5162E9; 0x100 RGB6 loaded: launcher 0x4B8D46/52, player
// 0x51C024), swapped in hb_in / hb_out. Enemies and gimmicks that look for the missile (0x5B6689, 0x3A87B8,
// 0x43DA05) read P1's: P2's missile is not seen by them.
// The room set calls on P1's room set [0x17DF7D8] (0x71B50 / 0x71BD0, missile mode 0x71C40 / 0x71C10:
// P1's visible rooms follow the missile) are skipped for P2's missile: they made the host draw P2's
// missile's rooms and P2's missile's end reset P1's room set; the guest's draw follows P2's missile's
// rooms instead (render_inner, p2rooms).
// The throttle (0x4EBE9E..0x4EC016) also reads the PC input actions 2 / 3 (0xAB850: the table at
// 0x167D448, +0xC of the entry whose descriptor id matches; outside the lockstep pads): the mouse X
// delta right / left (0xB0110). Either one not 0 opens the gate (0x4EBEB2 / 0x4EBEC8: neg; sbb), and
// act3 - act2 scaled by this PC's sensitivity (0xAB750: x *= [0x167D704] * tbl 0x730A18[min(setting 4,
// 2)] * [0x730A6C], local configuration) is the term at [rsp+0x50] (0x4EBFAA) that replaces the pad
// speed when not 0. Read from each PC's own mouse, P1's missile changed speed on one copy only (a
// desync the fingerprint missed: it hashed no missile). Now (nikmouse 1, under lockstep) each copy
// captures its own player's moved flag and scaled term into its input entry (nik_mouse_capture, bytes
// 0xA and 0xC..0xF, after the memcpy in ls_pads; ls_apply never reads them), both copies take host ->
// [0], guest -> [1] for the tick (nik_mouse_take) and the throttle of each missile reads its owner's
// (nik_owner: P2 while P2's update or an adopted P2 helper runs, the same on both copies). The float
// is copied byte for byte. With nikmouse 0 (or outside lockstep) P1's missile reads this PC's mouse
// as before and P2's reads 0. The player's own first-person mouse look reads the same table
// (0x53E180 at 0x53E5AD.., 0x5327DA..) and is not covered here.
// P2's missile is adopted (p2_adopt_singletons) and every hook below acts only while P2's update or
// an adopted P2 helper runs, the same on both copies. For P2 the missile is built with index 0.
bool nik_p2() { return g_p2_updating || g_p2h_active; }
SafetyHookMid g_nik_start_mid, g_nik_index_mid, g_nik_camslot_mid, g_nik_pad_mid, g_nik_stick_mid[2], g_nik_input_mid[3];
// 0x4B8EEE (lea rcx,[rsp+0x30]): rax still holds [0x17DF6A0] loaded at 0x4B8ED9 (the lea rdx / and at
// 0x4B8EE0 / 0x4B8EE7 do not touch it) and is first read at 0x4B8EF3. The hook sits after those two
// instructions on purpose: MGSHDFix finds its GM_CameraDir variable by scanning for them, and a hook
// on 0x4B8EE0 made its scan fail and crashed it at start-up.
void nik_start_mid(SafetyHookContext& c) {   // rax = [0x17DF6A0] -> P2's first-person camera
    if (nik_p2() && at<uint64_t>(0x17DF6A0 + 8)) c.rax = at<uint64_t>(0x17DF6A0 + 8);
}
void nik_index_mid(SafetyHookContext& c) { if (nik_p2()) c.r15 = 0; }   // 0x4EB1F6: index (r15) 0
void nik_camslot_mid(SafetyHookContext& c) { if (nik_p2()) c.rdx = 1; }  // 0x4EB448: camera slot 1
void nik_pad_mid(SafetyHookContext& c) { if (nik_p2()) c.rax = reinterpret_cast<uintptr_t>(g_base + kPad1Rva); }   // 0x4EB550
void nik_stickx_mid(SafetyHookContext& c) { if (nik_p2()) c.r8 = g_base[kPad1Rva + 0x14]; }   // 0x4EAF03
void nik_sticky_mid(SafetyHookContext& c) { if (nik_p2()) c.r8 = g_base[kPad1Rva + 0x15]; }   // 0x4EAF37
extern bool g_ls_active;
bool g_nik_mouse_on = true;                 // sim setting "nikmouse" (host's)
float g_nik_mouse[2]; uint8_t g_nik_moved[2]; uint64_t g_nik_mouse_ticks[2];   // tick T's: [0] host's (P1), [1] guest's (P2)
// test aid ls.mousepoke (this copy only, deliberately not agreed): act 2 / 3 reads as value for the next
// frames captures; table 1 writes the PC action slot itself, so the game's own readers see it too
int g_mpoke_act = 0, g_mpoke_frames = 0; uint32_t g_mpoke_val = 0; bool g_mpoke_table = false, g_mpoke_clear = false;
bool nik_mouse() { return g_ls_active && g_nik_mouse_on; }
int nik_owner() { return nik_p2() ? 1 : 0; }
uint32_t* pc_action_held(uint32_t id) {     // the +0xC slot of action id, found as 0xAB850 finds it
    for (auto* e = g_base + 0x167D448; e < g_base + 0x167D700; e += 0x18) {
        auto* d = *reinterpret_cast<uint32_t**>(e);
        if (d && *d == id) return reinterpret_cast<uint32_t*>(e + 0xC);
    }
    return nullptr;
}
// ls_pads step 1, this copy's entry for T + delay: byte 0xA bit 0 = moved, 0xC..0xF = the scaled term
// (as 0x4EBF6E..0x4EBFA5 make it, with this PC's sensitivity, the owner's). Byte 0xB is cleared.
void nik_mouse_capture(unsigned char* e) {
    auto act = reinterpret_cast<uint32_t (*)(uint32_t)>(g_base + 0xAB850);
    if (g_mpoke_table && (g_mpoke_frames > 0 || g_mpoke_clear))
        if (uint32_t* s = pc_action_held(static_cast<uint32_t>(g_mpoke_act))) *s = g_mpoke_frames > 0 ? g_mpoke_val : 0;
    g_mpoke_clear = g_mpoke_table && g_mpoke_frames > 0;   // the frame after the last poke puts the slot back to 0
    uint32_t a2 = act(2), a3 = act(3);
    if (g_mpoke_frames > 0) { if (!g_mpoke_table) (g_mpoke_act == 2 ? a2 : a3) = g_mpoke_val; --g_mpoke_frames; }
    float x = static_cast<float>(static_cast<int32_t>(a3 - a2)), y = 0.0f;   // sub eax,ebx; cvtdq2ps (0x4EBF84..0x4EBF9C)
    reinterpret_cast<void (*)(float*, float*)>(g_base + 0xAB750)(&x, &y);
    e[0xA] = (a2 | a3) ? 1 : 0; e[0xB] = 0;
    std::memcpy(e + 0xC, &x, 4);
}
// ls_pads step 3, both copies: tick T's entries (host -> P1, guest -> P2)
void nik_mouse_take(const unsigned char* host, const unsigned char* guest) {
    const unsigned char* in[2] = {host, guest};
    for (int k = 0; k < 2; ++k) {
        g_nik_moved[k] = in[k][0xA] & 1;
        std::memcpy(&g_nik_mouse[k], in[k] + 0xC, 4);
        if (g_nik_moved[k]) ++g_nik_mouse_ticks[k];
    }
}
// after 0xAB850(2) / (3) (0x4EBEB2 / 0x4EBEC8; ecx is dead after 0x4EBED4): the owner's moved flag
void nik_action_mid(SafetyHookContext& c) { if (nik_mouse()) c.rax = g_nik_moved[nik_owner()]; else if (nik_p2()) c.rax = 0; }
void nik_wheel_mid(SafetyHookContext& c) { if (nik_p2()) { c.rax = 0; c.rbx = 0; } }   // 0x4EBF84 (overwritten at 0x4EBFAA under nikmouse)
// 0x4EBFAA movss xmm1,[rsp+0x50]: the owner's term
void nik_term_mid(SafetyHookContext& c) { if (nik_mouse()) std::memcpy(reinterpret_cast<void*>(c.rsp + 0x50), &g_nik_mouse[nik_owner()], 4); }
SafetyHookMid g_nik_term_mid;
// The fire test is the player's, not the launcher's. The weapon table entry 6 (0x97E590 + 6*0x28:
// ctor 0x4B9760, action 0x51D160) gets the player's event word work+0xB94 as the launcher's +0x178
// (0x53B5EA); the launcher switches on it (0x4B8D5C, table 0x4B9188): 2 = fire (0x4B8DE3: ammo
// 0x74AC0, then 0x4B8ED9). The Nikita action 0x51D160 writes it at 0x51DA20: 1 while the fire button
// ([0x97FEF0] in the held bits [work+0xD00]+4) is held, 2 on its release (0x51D6B4) only if the
// player's missile state is 0: cmp [0x17DF7E4 + i*4], 0 at 0x51D646 with i = the pad index
// work+0x1428, plus [0x1540048] & 0x90 clear and 0x576680 (pad i's flags [0x167D734 + i*0x28] & 0x103
// clear). For P2 (pad 1) that slot is [0x17DF7E8], the player index, which the player update sets to
// work+0x1428 = 1 (0x52102B): P2's press always took 0x51D700 (no fire). The steering state (+0xCA0 6)
// waits on the same slot (0x51D97D: ends when & ~4 is 0), and the life-zero path (0x541394: state 1
// flying -> 3) wrote 3 into P2's player index. P2 uses its own swapped slot 0 at the three (as the
// knock-down's p2_index_mid): rax (the loaded pad index) is 0 for P2's work, on both copies alike.
SafetyHookMid g_nik_slot_mid[3];
void nik_slot_rdi_mid(SafetyHookContext& c) { if (g_p2 && c.rdi == reinterpret_cast<uintptr_t>(g_p2)) c.rax = 0; }   // 0x51D63F, 0x51D976
void nik_slot_rbx_mid(SafetyHookContext& c) { if (g_p2 && c.rbx == reinterpret_cast<uintptr_t>(g_p2)) c.rax = 0; }   // 0x54138A
// A missile hitting a player: its hit entries are +0x390 (side 2, the player attacks' side) and
// +0x480 (side 3, 0x4EB3D8: includes the player bodies' side 1), with the callback 0x4EB820 that
// only sets the missile's hit bit +0x5AC & 8 (no globals). So either player's missile meets both
// bodies as the game's own missile meets its own player, without the friendly-fire filter; the hit
// player's callbacks run as that player (hit_call), and a knock-down or death stops that player's
// own flying missile (state 3) in that player's slot (p2_index_mid, nik_slot_rbx_mid).
// Index -> view 1 for P2 (rcx holds the index at each site; see above).
constexpr uint32_t kNikView1[] = {0x4EA220, 0x4EB4FB, 0x4EBD75, 0x4EBDBD, 0x4EBE8F, 0x4EAD36, 0x4EBD9C, 0x4EBDDC, 0x4EADA5};
SafetyHookMid g_nik_view_mid[sizeof kNikView1 / sizeof kNikView1[0]];
void nik_view_mid(SafetyHookContext& c) { if (nik_p2()) c.rcx = 1; }
// 0x4EBDBD uses 0x80E90's result without a null test: slot 1 only when it has a chosen camera (as
// hudslot_mid; e.g. not with "camtwin 0"), else slot 0 as before.
void nik_chosen_mid(SafetyHookContext& c) {
    if (!nik_p2()) return;
    auto* dir = at<unsigned char*>(0x1540C40);
    if (dir && *reinterpret_cast<uint64_t*>(dir + 0xBD0 + 0xBF0)) c.rcx = 1;
}
// Room set calls skipped for P2's missile (each a 5-byte call; execution resumes after it).
constexpr uint32_t kNikRoomCalls[] = {0x4EA087, 0x4EB163, 0x4EB171, 0x4EB182, 0x4EBBF4, 0x4EBC02, 0x4EBD04, 0x4EBD19, 0x4EBD2A};
template <size_t I> void nik_skip_mid(SafetyHookContext& c) { if (nik_p2()) c.rip = reinterpret_cast<uintptr_t>(g_base + kNikRoomCalls[I] + 5); }
template <size_t... I> constexpr auto nik_skip_fns(std::index_sequence<I...>) { return std::array<void (*)(SafetyHookContext&), sizeof...(I)>{&nik_skip_mid<I>...}; }
SafetyHookMid g_nik_skip_mid[sizeof kNikRoomCalls / sizeof kNikRoomCalls[0]], g_nik_tail_mid;
// 0x4EBBF0 ends with a tail jump to 0x71B50 (0x4EBC17, after add rsp,0x28): return instead (0x4EB198 is a ret).
void nik_tail_mid(SafetyHookContext& c) { if (nik_p2()) c.rip = reinterpret_cast<uintptr_t>(g_base + 0x4EB198); }
unsigned char* p2_missile() {   // P2's missile ([0x16E8950] in P2's saved globals; call outside swap_in)
    unsigned char* m = nullptr;
    if (auto* q = p2_saved_global(0x16E8950)) std::memcpy(&m, q, 8);
    return m;
}

// ---- players collide and can hit each other (collide, friendlyfire) -----------------------------
// Collision: the game has no player-vs-player push (characters push only the control at
// [0x1552088], P1). Mid-hook at 0x521593 (the player update's call to its control routine 0x0730D0,
// after the player's own step logic): each player adds a push away from the other player to its own
// step (control +0x10/+0x18) before the engine integrates it and runs the wall check. Pure function
// of simulation state, the same on both copies.
bool g_collide = true;
float g_collide_r = 450.0f;   // body half-width is 286; melee reach is short, so keep it tight
SafetyHookMid g_collide_mid;
void door_brake(unsigned char* w, unsigned char* p1w);   // a player waiting at an area exit (see "Door brake")
void collide_push(unsigned char* w, unsigned char* p1w) {
    if (!g_collide) return;
    unsigned char* c = w + 0x60;
    unsigned char* o = (w == g_p2 ? p1w : g_p2) + 0x60;
    if ((*reinterpret_cast<uint32_t*>(c + 0x44) & 0x100) || (*reinterpret_cast<uint32_t*>(o + 0x44) & 0x100)) return;
    if ((*reinterpret_cast<uint32_t*>(c + 0xC4) & *reinterpret_cast<uint32_t*>(o + 0xC4)) == 0) return;
    auto* cp = reinterpret_cast<float*>(c); auto* op = reinterpret_cast<float*>(o);
    if (std::fabs(cp[1] - op[1]) >= 1000.0f) return;
    float dx = cp[0] - op[0], dz = cp[2] - op[2], d = std::sqrt(dx * dx + dz * dz);
    if (d >= g_collide_r) return;
    float ux, uz;
    if (d < 1.0f) { if (w != g_p2) return; ux = 1.0f; uz = 0.0f; }   // coincident (spawn): only P2 steps aside
    else { ux = dx / d; uz = dz / d; }
    float push = (g_collide_r - d) * 0.5f;
    if (p2_age() < 60) {   // P2 was just built on P1's spot: only P2 steps aside, at full push
        if (w != g_p2) return;
        push = g_collide_r - d;
    }
    reinterpret_cast<float*>(c + 0x10)[0] += ux * push;
    reinterpret_cast<float*>(c + 0x18)[0] += uz * push;
}
// The same mid hook also runs the door brake, after the push (so a push cannot shove a waiting player
// through the door either); the brake works with collide off.
void collide_mid(SafetyHookContext& ctx) {
    if (!g_p2) return;
    auto* w = reinterpret_cast<unsigned char*>(ctx.rbx);
    unsigned char* p1w = p1_work();
    if (!p1w || p1w == g_p2 || (w != p1w && w != g_p2)) return;
    collide_push(w, p1w);
    door_brake(w, p1w);
}
// Hits: both player bodies (target at work+0x7D0) are on side mask 1 and player attacks use mask 2,
// so the hit manager's pair filter (0x798F5: mov eax,[rbx+0x10]; test [rsi+0x10],eax) skipped every
// player-vs-player pair. With friendly fire, a body (rbx) passes against the other player's attack
// (rsi): their melee target (inside the other work) or a bullet tagged as theirs. Bullets from the
// player gun path (0x4CB6E0 returning to 0x4AFE6C) are tagged with the player running the shot.
bool g_friendly_fire = true;
int g_ff_punch = 0;   // extra life damage for player punches (vanilla punches only stun: damage 0, stun 2)
uint64_t g_ff_pairs = 0;
std::map<unsigned char*, int> g_bullet_owner;   // bullet actor -> 1 P1, 2 P2
SafetyHookMid g_ff_filter_mid, g_ff_bullet_mid;
int ff_owner(unsigned char* t, unsigned char* p1w) {
    if (!t) return 0;
    if (p1w && t >= p1w && t < p1w + 0x14D0) return 1;
    if (g_p2 && t >= g_p2 && t < g_p2 + 0x14D0) return 2;
    if (*reinterpret_cast<uint64_t*>(t + 0xD8) == reinterpret_cast<uint64_t>(g_base + 0x4CB140)) {
        auto it = g_bullet_owner.find(*reinterpret_cast<unsigned char**>(t + 0xE0));
        if (it != g_bullet_owner.end()) return it->second;
    }
    return 0;
}
void ff_filter_mid(SafetyHookContext& ctx) {
    if (!g_friendly_fire || !g_p2) return;
    auto* tgt = reinterpret_cast<unsigned char*>(ctx.rbx);
    unsigned char* p1w = p1_work();
    if (!p1w) return;
    int body = tgt == p1w + 0x7D0 ? 1 : tgt == g_p2 + 0x7D0 ? 2 : 0;
    if (!body) return;
    int atk = ff_owner(reinterpret_cast<unsigned char*>(ctx.rsi), p1w);
    if (!atk || atk == body) return;
    ctx.rax = 0xFFFFFFFF;   // the side-mask test passes; later class/group checks still apply
    if (g_ff_pairs++ < 20) logf("friendlyfire: P%d's attack %p may hit P%d's body (frame %llu)", atk, reinterpret_cast<void*>(ctx.rsi), body, static_cast<unsigned long long>(g_frames));
}
void ff_bullet_mid(SafetyHookContext& ctx) {
    if (!g_p2 || !ctx.rax) return;
    g_bullet_owner[reinterpret_cast<unsigned char*>(ctx.rax)] = at<unsigned char*>(kPlayerWorkRva) == g_p2 && !g_guard_x_full ? 2 : 1;   // [0x17DF780] is P2's in P2's update (and in a guard's with guardview)
    if (g_bullet_owner.size() > 4096) g_bullet_owner.clear();
}
alignas(16) unsigned char g_ff_blk[32];
int g_ff_trace = 0;   // ticks left to trace the clock after a cross-player hit
int g_ff_logs = 0;

// Hit callbacks: the player registers 0x53FB60 (with its work as context, init 0x52FB8F) and
// 0x540E20 (work+0xA30, 0x52FC43) with the hit manager, which calls them at level 10 (0x79570 /
// 0x795B6), outside every P2 swap. P2's ran with P1's globals: its bleed bit landed in P1's status,
// and P1's state (dead, invulnerable, damage scale) decided P2's damage. They now run as P2.
SafetyHookInline g_hit_hooks[2];
bool g_hit_wrap = true;
uint64_t hit_call(int i, uint64_t a, uint64_t b, uint64_t ctx) {
    auto* w = reinterpret_cast<unsigned char*>(ctx);
    // Friendly fire, melee: player punches carry the engine's zeroed placeholder damage block
    // (0x1551990, set by 0x79373..0x79388 for attackers without one); for a punch from the other
    // player, give it a real block for this call (mode 3, damage ffpunch).
    unsigned char* atk = reinterpret_cast<unsigned char*>(a);
    unsigned char* p1w = p1_work();
    bool ff = false;
    unsigned char* ff_saved_blk = nullptr;
    if (i == 0 && g_friendly_fire && g_ff_punch > 0 && g_p2 && p1w && atk && *reinterpret_cast<unsigned char**>(atk + 0xB8)) {
        unsigned char* other = w == g_p2 ? p1w : w == p1w ? g_p2 : nullptr;
        if (other && atk >= other && atk < other + 0x14D0) {
            // the punch's own block (mode 3, damage 0, stun 2 for Raiden's punches) plus ffpunch damage
            ff_saved_blk = *reinterpret_cast<unsigned char**>(atk + 0xB8);
            std::memcpy(g_ff_blk, ff_saved_blk, sizeof g_ff_blk);
            *reinterpret_cast<int16_t*>(g_ff_blk + 0x14) = static_cast<int16_t>(*reinterpret_cast<int16_t*>(g_ff_blk + 0x14) + g_ff_punch);
            *reinterpret_cast<unsigned char**>(atk + 0xB8) = g_ff_blk;
            ff = true;
            if (g_ff_logs++ < 30) logf("friendlyfire: %s punches %s (damage %d, frame %llu)", w == g_p2 ? "P1" : "P2", w == g_p2 ? "P2" : "P1", g_ff_punch, static_cast<unsigned long long>(g_frames));
        }
    }
    if (g_friendly_fire && g_p2 && p1w && atk && g_ff_logs < 60) {
        unsigned char* other = w == g_p2 ? p1w : w == p1w ? g_p2 : nullptr;
        if (other && atk >= other && atk < other + 0x14D0) {
            ++g_ff_logs;
            g_ff_trace = 40;
            auto* blk = *reinterpret_cast<unsigned char**>(atk + 0xB8);
            char hex[100] = {}; if (blk) for (int k = 0; k < 32; ++k) std::snprintf(hex + k * 3, 4, "%02X ", blk[k]);
            logf("friendlyfire: hit callback %d on %s from +%llX, block %p [%s], frame %llu", i, w == g_p2 ? "P2" : "P1",
                 static_cast<unsigned long long>(atk - other), static_cast<void*>(blk), hex, static_cast<unsigned long long>(g_frames));
        }
    }
    bool p2 = g_hit_wrap && g_p2 && (w == g_p2 || w == g_p2 + 0xA30) && !g_p2_updating && !g_p2h_active;
    uint64_t r;
    if (!p2) r = g_hit_hooks[i].call<uint64_t>(a, b, ctx);
    else {
        swap_in(); g_p2h_active = true;
        r = g_hit_hooks[i].call<uint64_t>(a, b, ctx);
        g_p2h_active = false; swap_out();
    }
    if (ff) *reinterpret_cast<unsigned char**>(atk + 0xB8) = ff_saved_blk;
    return r;
}
uint64_t hit_cb0(uint64_t a, uint64_t b, uint64_t c) { return hit_call(0, a, b, c); }
uint64_t hit_cb1(uint64_t a, uint64_t b, uint64_t c) { return hit_call(1, a, b, c); }

// Pickups (update 0x2B7190; box test of the pickup at +0x260 against the player position 0x16E9AE0,
// then grant 0x074930 into the current inventory): run with P2's globals when P2 is nearer, so the
// item goes to whoever picks it up.
SafetyHookInline g_pickup_hook;
void hooked_pickup(unsigned char* a) {
    if (!g_p2 || !g_inv_per_player || g_block_swap_full || g_p2_updating || g_p2h_active) { g_pickup_hook.call<void>(a); return; }
    auto* p2pos = reinterpret_cast<float*>(p2_saved_global(0x16E9AE0));
    float pk[3]; std::memcpy(pk, a + 0x260, 12);
    auto d2 = [&](const float* q) { float dx = q[0] - pk[0], dy = q[1] - pk[1], dz = q[2] - pk[2]; return dx * dx + dy * dy + dz * dz; };
    if (!p2pos || d2(p2pos) >= d2(reinterpret_cast<float*>(g_base + 0x16E9AE0))) { g_pickup_hook.call<void>(a); return; }
    swap_in(); g_p2h_active = true;
    g_pickup_hook.call<void>(a);
    g_p2h_active = false; swap_out();
}

// Weapon / item menus (menu manager 0x1E2FC0 builds them on pad 0 only: +0x38 = pad 0; they run
// at level 10, outside the player swaps, and write the equipped ids into the state block +0x104 /
// +0x106 through 0x1E4F30.. and the change flag 0x16E9940). P2 borrows a menu: while it is idle
// (+0x44 == 0) and only controller 2 holds its button (R2 weapon, L2 item), the menu belongs to P2
// until it is idle again; then it reads pad 1 and runs with P2's globals (P2's state block, so it
// equips for P2; P2's update then builds P2's gun). The world pauses for both, as in single player.
SafetyHookInline g_menu_hooks[4];
int g_menu_owner[2];   // [0] weapon, [1] item: 0 = P1, 1 = P2
bool g_menu_lend = true;
// Per-screen menus and HUD icons (render-only, each copy for its own player). The menus and the
// idle weapon / item icons draw by appending commands to three command streams owned by the menu
// manager ([0x16CBB80]: cursors +0x68 / +0xA0 / +0xD8, each left on an end byte 0x1E) and to the
// font stream (cursor 0x15410D8, nesting 0x15410E4, scale 0x15410EC). The menu update always runs in
// full on both copies; afterwards, on the copy whose player does not own the output, the cursors are
// wound back (as if the menu drew nothing) and that copy draws its own player's icon with one extra
// call to the icon routine (weapon 0x1E3F30 draws only; item 0x1E38E0 also writes 0x16CBDE8..F7,
// saved and put back), with P2's globals for P2.
extern int g_ls_role;
bool g_menu_screens = true;
struct DrawCursors { unsigned char* mgr = nullptr; unsigned char* c[3] = {}; unsigned char b[3] = {}; unsigned char* f = nullptr; unsigned char fb = 0; int fcnt = 0; float fscale = 0; };
constexpr int kStreamOff[3] = {0x68, 0xA0, 0xD8};
DrawCursors draw_save() {
    DrawCursors d;
    d.mgr = at<unsigned char*>(0x16CBB80);
    if (!d.mgr) return d;
    for (int i = 0; i < 3; ++i) { d.c[i] = *reinterpret_cast<unsigned char**>(d.mgr + kStreamOff[i]); d.b[i] = d.c[i] ? *d.c[i] : 0; }
    d.f = at<unsigned char*>(0x15410D8); d.fb = d.f ? *d.f : 0;
    d.fcnt = at<int>(0x15410E4); d.fscale = at<float>(0x15410EC);
    return d;
}
void draw_rewind(const DrawCursors& d) {
    if (!d.mgr || d.mgr != at<unsigned char*>(0x16CBB80)) return;
    for (int i = 0; i < 3; ++i) if (d.c[i]) { *reinterpret_cast<unsigned char**>(d.mgr + kStreamOff[i]) = d.c[i]; *d.c[i] = d.b[i]; }
    if (d.f) { at<unsigned char*>(0x15410D8) = d.f; *d.f = d.fb; }
    at<int>(0x15410E4) = d.fcnt; at<float>(0x15410EC) = d.fscale;
}
void draw_local_icon(int k, int L, uint32_t f) {
    if (L == 1) swap_in();
    int16_t id = *reinterpret_cast<int16_t*>(state_block() + (k ? 0x106 : 0x104));
    uint32_t mask = (k == 0 ? 0x001u : 0x002u) | (g_menu_owner[1 - k] == L ? (k == 0 ? 0x200u : 0x100u) : 0u);
    bool ok = id != 0 && !(at<uint8_t>(0x17DBC7C) & 2) && !(at<uint64_t>(0x1552098) & 0x2080) && !(f & mask);
    if (ok) {
        using Icon = void (*)(int, int, int, int, int, int);
        if (k == 0) reinterpret_cast<Icon>(g_base + 0x1E3F30)(0x195, 0x126, id, 0x80, 0x80, 0);
        else {
            unsigned char keep[16]; std::memcpy(keep, g_base + 0x16CBDE8, 16);
            reinterpret_cast<Icon>(g_base + 0x1E38E0)(0x22, 0x126, id, 0x80, 0x80, 0);
            std::memcpy(g_base + 0x16CBDE8, keep, 16);
        }
    }
    if (L == 1) swap_out();
}
// For the other player's menu notice (lobby_draw): whether menu k is open (+0x44 != 0) and for how
// many updates in a row, whose it is, and the frame it last ran (read only, after the update).
int g_menu_open_n[2] = {}, g_menu_open_owner[2] = {};
uint64_t g_menu_seen_frame[2] = {};
void menu_note(int k, unsigned char* m) {
    g_menu_open_n[k] = *reinterpret_cast<int*>(m + 0x44) != 0 ? g_menu_open_n[k] + 1 : 0;
    g_menu_open_owner[k] = g_menu_owner[k];
    g_menu_seen_frame[k] = g_frames;
}
void menu_update(int hk, int k, unsigned char* m) {
    auto& h = g_menu_hooks[hk];
    if (!g_p2 || g_p2_updating || g_p2h_active) { g_menu_owner[k] = 0; h.call<void>(m); if (!g_p2_updating && !g_p2h_active) menu_note(k, m); return; }
    if (g_menu_lend) {
        const uint32_t btn = k == 0 ? 0x2 : 0x1;
        uint32_t b0 = at<uint32_t>(0x167D710 + 4), b1 = at<uint32_t>(kPad1Rva + 4);
        // The choice is applied after the menu has gone idle again (no button held any more): the
        // menu stays P2's for a while after P2 used it, or that apply ran with P1's state block and
        // equipped P1 (owner: P2 chose the camera, P1 got it). P1 pressing its button takes it back.
        static int hold[2] = {0, 0};
        if (*reinterpret_cast<int*>(m + 0x44) == 0) {
            int was = g_menu_owner[k];
            if (b0 & btn) { g_menu_owner[k] = 0; hold[k] = 0; }
            else if (b1 & btn) g_menu_owner[k] = 1;
            else if (hold[k] > 0) --hold[k];
            else g_menu_owner[k] = 0;
            if (g_menu_owner[k] != was) logf("menu: %s menu now %s (frame %llu)", k == 0 ? "weapon" : "item", g_menu_owner[k] ? "P2's" : "P1's", static_cast<unsigned long long>(g_frames));
        } else if (g_menu_owner[k] == 1) hold[k] = 30;
    } else g_menu_owner[k] = 0;
    bool screens = g_menu_screens && g_ls_role && at<unsigned char*>(0x16CBB80);
    DrawCursors d;
    if (screens) d = draw_save();
    if (g_menu_owner[k] == 0) h.call<void>(m);
    else {
        uint64_t pad; std::memcpy(&pad, m + 0x38, 8);
        uint64_t p1 = reinterpret_cast<uint64_t>(g_base + kPad1Rva); std::memcpy(m + 0x38, &p1, 8);
        swap_in(); g_p2h_active = true;
        h.call<void>(m);
        g_p2h_active = false; swap_out();
        std::memcpy(m + 0x38, &pad, 8);
    }
    menu_note(k, m);
    if (!screens) return;
    int L = g_ls_role == 2 ? 1 : 0;
    bool open = *reinterpret_cast<int*>(m + 0x44) != 0;
    uint32_t f = at<uint32_t>(0x1540050) | at<uint32_t>(0x1540054);
    bool cross_other = (f & (k == 0 ? 0x200u : 0x100u)) && g_menu_owner[1 - k] != L;
    if (g_menu_owner[k] == L && (open || !cross_other)) return;   // this screen shows this output as is
    draw_rewind(d);
    draw_local_icon(k, L, f);
}
void menu_w_raiden(unsigned char* m) { menu_update(0, 0, m); }
void menu_w_snake(unsigned char* m) { menu_update(1, 0, m); }
void menu_i_raiden(unsigned char* m) { menu_update(2, 1, m); }
void menu_i_snake(unsigned char* m) { menu_update(3, 1, m); }

std::vector<unsigned char*> all_actors() {
    std::vector<unsigned char*> v;
    for (int lvl = 0; lvl < 12; ++lvl)
        for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + lvl * 0x78); p && v.size() < 20000; p = *reinterpret_cast<unsigned char**>(p))
            v.push_back(p);
    return v;
}
void p2_adopt_helpers(const std::vector<unsigned char*>& before, unsigned char* p2, unsigned char* p1w) {
    g_p2h_orig.clear(); g_p2h_die.clear();
    if (!g_p2_helpers || !p1w) return;
    constexpr size_t kWork = 0x1800;
    for (auto* a : all_actors()) {
        if (a == p2 || std::find(before.begin(), before.end(), a) != before.end()) continue;
        uint64_t upd; std::memcpy(&upd, a + 8, 8);
        uint32_t u = upd > reinterpret_cast<uint64_t>(g_base) ? static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)) : 0;
        if (!upd || u == 0x06B5F0 || u == kPlayerUpdateRva) continue;   // cameras, players
        uint32_t size = *reinterpret_cast<uint32_t*>(a - 4);
        if (size > 0x4000) size = 0x4000;
        int moved = 0;
        for (uint32_t o = 0x10; o + 8 <= size; o += 8) {   // past the list link and update pointer
            uint64_t q; std::memcpy(&q, a + o, 8);
            uint64_t lo = reinterpret_cast<uint64_t>(p1w);
            if (q >= lo && q < lo + kWork) { uint64_t n = reinterpret_cast<uint64_t>(p2) + (q - lo); std::memcpy(a + o, &n, 8); ++moved; }
        }
        g_p2h_orig[a] = upd;
        self_helper_died(a);
        uint64_t t = reinterpret_cast<uint64_t>(&p2h_thunk); std::memcpy(a + 8, &t, 8);
        uint64_t die; std::memcpy(&die, a + 0x20, 8);
        if (die) { g_p2h_die[a] = die; uint64_t dt = reinterpret_cast<uint64_t>(&p2h_die_thunk); std::memcpy(a + 0x20, &dt, 8); }
        logf("P2 helper: actor %p update %06X size %#x, %d pointers moved from P1 to P2", static_cast<void*>(a), u, size, moved);
    }
}

void p2_destroy_twins();
void p2_shadow_release(unsigned char* p2);
void p2_doors_release();
void p2_team_release();
void hooked_player_die(unsigned char* actor) {
    if (g_view_active) {
        if (actor && actor == g_p2) {
            logf("P2 die in view (after %llu updates)", static_cast<unsigned long long>(g_p2_updates));
            // The twins first (p2_remove's order): the attach twins' die (0x2766A0) needs the body alive;
            // g_p2h_active makes p2h_die_thunk call each twin's die directly (in view the globals are
            // already P2's). Also clears g_p2_twins. P2's shadow slots are dropped before it is freed.
            as_p2_in_view([&] {
                g_p2h_active = true;
                p2_destroy_twins();
                p2_shadow_release(actor);
                g_die_hook.call<void>(actor);
                g_p2h_active = false;
            });
            // Hand the globals back to P1 for the rest of the tick and forget P2.
            load_ptrs(g_p1_saved);
            if (g_view >= 2) std::memcpy(state_block() + kBlockPosOff, g_p1_blockpos, kBlockPosLen);
            g_view_active = false;
            g_p2 = nullptr;
        } else {
            as_p1_in_view([&] { g_die_hook.call<void>(actor); });
            p1_prims_purge(actor);
            p1_look_die(actor);
        }
        return;
    }
    if (actor && actor == g_p2) {
        logf("P2 die (after %llu updates, %llu helper dies so far)", static_cast<unsigned long long>(g_p2_updates), static_cast<unsigned long long>(g_p2h_dies));
        p2_doors_release();
        p2_team_release();   // queues the team's leaves; they run after P1's update, not in here
        swap_in();
        g_p2h_active = true;   // helpers destroyed from inside run without a second swap
        self_p2_removed();     // selftrap: P2's script values and callback go, its self helpers are removed
        p2_destroy_twins();
        p2_shadow_release(actor);
        g_die_hook.call<void>(actor);
        g_p2h_active = false;
        swap_out();
        p2_persist_save();
        g_p2 = nullptr;
        p2_prims_purge();
        g_p2_prim_purge = 30;
        return;
    }
    g_die_hook.call<void>(actor);
    p1_prims_purge(actor);   // P1's die: its leftovers before the next area's allocations reuse them
    p1_look_die(actor);
}

// ---- P2's hair (stage-script actor) ------------------------------------------------------------
// Raiden's hair is not part of the player: the stage script makes it (chara ctor 0x0C9820, update
// 0x0C2D00 L8, model rai_hair_mh_mt) and ties it to its owner by name (option -y 0x9B1527, resolved
// by 0x074250 through the control registry 0x17B3D00). So only P1 had hair. The script's call is
// recorded at area load; at P2's spawn the same constructor runs again for P2: owner name patched to
// P2's (in place, the options can hold script expressions), P2's globals swapped in (registry slot 0 =
// P2's control), the new actors' update/die wrapped like P2's helpers. It is destroyed before P2 is.
struct ScriptCtorRec { uint32_t name, where; unsigned char* opts; size_t owner_at; unsigned char check[32]; ProcCtx proc; char area[16]; };
void current_area(char* out) {   // state block +0x2C: area name
    std::memset(out, 0, 16);
    if (auto* blk = state_block()) std::memcpy(out, blk + 0x2C, 15);
}
std::vector<ScriptCtorRec> g_hair_recs;
std::vector<unsigned char*> g_p2_twins;
SafetyHookInline g_hair_ctor_hook;
bool g_p2_hair = true;   // config "p2hair 0" to turn off
unsigned char* hooked_hair_ctor(uint32_t name, uint32_t where) {
    if (!g_spawning) {
        uint64_t cur = at<uint64_t>(kGclArgCursorRva);
        auto* opts = cur ? *reinterpret_cast<unsigned char**>(cur - 8) : nullptr;
        if (opts) {
            ScriptCtorRec r{name, where, opts, 0, {}, {}, {}};
            proc_capture(r.proc);
            current_area(r.area);
            for (size_t i = 0; i + 5 < 96; ++i)
                if (opts[i] == 0x55 && opts[i + 1] == 'y' && opts[i + 2] == 0x06) { r.owner_at = i + 3; break; }
            std::memcpy(r.check, opts, sizeof r.check);
            uint32_t owner = r.owner_at ? (opts[r.owner_at] | (opts[r.owner_at + 1] << 8) | (opts[r.owner_at + 2] << 16)) : 0;
            if (owner == 0x9B1527) {
                if (g_hair_recs.size() > 8) g_hair_recs.erase(g_hair_recs.begin());
                g_hair_recs.push_back(r);
            }
            logf("hair ctor: name %06X owner %06X options %p (recorded %zu)", name, owner, opts, g_hair_recs.size());
            if (g_p1_probe) { void p1_probe_hair(uint32_t, uint32_t); p1_probe_hair(name, owner); }
            // P1 wears a look with a head of its own (not LF_RHAIR): Raiden's script hair is not built
            // for P1 (it would float over the look); the call stays recorded for P2's hair replay. The
            // probe found the hair constructor right after P1's, in the same frame, in every area, so
            // g_p1_look_on is this area's. The script's chara command 0x7E930 ignores the return value
            // (call rsi at 0x7E972, then xor eax,eax) and restores the GCL cursor [0x17B4944] itself.
            if (owner == 0x9B1527 && g_p1_look_on && !look_flag(g_p1_look_label, LF_RHAIR)) {
                logf("hair ctor: P1 wears %s: Raiden's hair not built for P1", g_p1_look_label.c_str());
                return nullptr;
            }
        }
    }
    return g_hair_ctor_hook.call<unsigned char*>(name, where);
}
// ---- P1's close-up body (stage-script actor) ----------------------------------------------------
// Plant area scripts (w12a/b/c, w13a, w14a, w20b, w31a; proc 8513AE in w14a) build, right after P1 and
// its hair, chara 0x547370 "-n #9B1527 -t 2 -m #B41E89 [#B41E89] -v .. -A ..": Raiden's close-up body
// rai_def_sh_mt bound to the owner's skeleton (0x67DE30), built hidden. Its update 0x547010 shows it
// while camera 0 (0x80E60(0) / 0xAF5C0) is within -A of the owner or a -v status bit is set: it hides
// the owner's body ([body+0x58] |= 0x3000 at 0x5471BF / 0x547261), copies its pose (0x547550 + joints),
// sets [0x15520A0] |= 0x40 and [0x17DF790] / [0x17DF788]; a level-3 actor 0x547300 from the same ctor
// puts the body's bits back. With a P1 look it drew Raiden (no hair) over the look. While P1 wears a
// look (any, LF_RHAIR too) it is not built for P1: P1 draws its own body at every distance, as P2
// always does (returning null before the ctor skips both actors). The owner is read with the ctor's
// own reader (0xA73F0('n'), 0xA6BD0, 0x74250 as at 0x547385..0x547393; 0xA73F0 and 0xA6BD0 only move
// the value pointer [0x17DB920], put back) and is P1 when its control's +0x100 is P1's work+0x290
// (0x73990 at 0x532EB3), whatever the -n name. Without -n it passes through. 0x7E930 ignores the
// return value. Decided from g_p1_look_on, as the hair skip: the same on both copies (the update read
// camera 0, so P1's hide bits and [0x15520A0] bit 0x40 could differ per copy; with the skip they don't).
SafetyHookInline g_closeup_ctor_hook;
unsigned char* hooked_closeup_ctor(uint32_t name, uint32_t where) {
    if (!g_spawning && g_p1_look_on && g_p1_look_actor) {
        uint64_t keep = at<uint64_t>(0x17DB920);
        uint32_t owner = 0; unsigned char* ctrl = nullptr;
        if (reinterpret_cast<void* (*)(char)>(g_base + 0x0A73F0)('n')) {
            owner = reinterpret_cast<uint32_t (*)()>(g_base + 0x0A6BD0)();
            ctrl = reinterpret_cast<unsigned char* (*)(uint32_t)>(g_base + 0x074250)(owner);
        }
        at<uint64_t>(0x17DB920) = keep;
        bool p1 = ctrl && *reinterpret_cast<unsigned char**>(ctrl + 0x100) == g_p1_look_actor + 0x290;
        logf("close-up body ctor (0x547370): name %06X owner %06X%s", name, owner, p1 ? "" : " (not P1: built)");
        if (p1) { logf("close-up body: P1 wears %s: not built for P1", g_p1_look_label.c_str()); return nullptr; }
    }
    return g_closeup_ctor_hook.call<unsigned char*>(name, where);
}
// The actors a twin's constructor made (not in before) become P2's twins: update / die wrapped like
// P2's helpers (p2h_thunk / p2h_die_thunk: they run with P2's globals) and destroyed before P2 is.
int p2_adopt_twins(const std::vector<unsigned char*>& before, const char* tag) {
    int adopted = 0;
    for (auto* n : all_actors()) {
        if (std::find(before.begin(), before.end(), n) != before.end()) continue;
        uint64_t upd; std::memcpy(&upd, n + 8, 8);
        if (!upd) continue;
        g_p2h_orig[n] = upd;
        uint64_t t = reinterpret_cast<uint64_t>(&p2h_thunk); std::memcpy(n + 8, &t, 8);
        uint64_t die; std::memcpy(&die, n + 0x20, 8);
        if (die) { g_p2h_die[n] = die; uint64_t dt = reinterpret_cast<uint64_t>(&p2h_die_thunk); std::memcpy(n + 0x20, &dt, 8); }
        g_p2_twins.push_back(n);
        ++adopted;
        if (tag) logf("%s: actor %p update %06X", tag, static_cast<void*>(n), static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)));
    }
    return adopted;
}
void p2_make_hair(unsigned char* p2, uint32_t p2name) {
    g_p2_twins.clear();
    if (!g_p2_hair || !g_hair_ctor_hook) return;
    char area[16]; current_area(area);
    for (auto it = g_hair_recs.rbegin(); it != g_hair_recs.rend(); ++it) {   // newest first, this area only
        auto& r = *it;
        if (std::memcmp(r.area, area, sizeof area) != 0) continue;           // recorded in another area: its script is gone
        if (!r.owner_at || std::memcmp(r.opts, r.check, sizeof r.check) != 0) continue;   // script memory changed: stale
        alignas(16) static uint64_t holder[512] = {};   // the script pushes argument entries past the cursor: keep room after it
        holder[0] = reinterpret_cast<uint64_t>(r.opts);
        uint64_t old_cursor = at<uint64_t>(kGclArgCursorRva);
        unsigned char saved[3]; std::memcpy(saved, r.opts + r.owner_at, 3);
        r.opts[r.owner_at] = p2name & 0xFF; r.opts[r.owner_at + 1] = (p2name >> 8) & 0xFF; r.opts[r.owner_at + 2] = (p2name >> 16) & 0xFF;
        auto before = all_actors();
        at<uint64_t>(kGclArgCursorRva) = reinterpret_cast<uint64_t>(&holder[1]);
        GclStateGuard gcl;
        ProcInstall pi; pi.install(r.proc);
        swap_in();
        g_p2h_active = true; g_spawning = true;
        unsigned char* a = g_hair_ctor_hook.call<unsigned char*>(r.name, r.where);
        g_p2h_active = false; g_spawning = false;
        swap_out();
        at<uint64_t>(kGclArgCursorRva) = old_cursor;
        std::memcpy(r.opts + r.owner_at, saved, 3);
        int adopted = p2_adopt_twins(before, "P2 hair");
        { int used = 0; for (int k = 2; k < 512; ++k) if (holder[k]) used = k; logf("P2 hair: ctor -> %p, %d actors adopted; argument holder written up to slot %d", static_cast<void*>(a), adopted, used); }
        break;   // one hair
    }
}
struct WigFiles; extern WigFiles g_wig; bool wig_ready(uint32_t& SZ, uint32_t& SB);
void p2_make_wig(unsigned char* p2) {   // the brown-wig hair for P2 (0x4B6520's 0xC9CC0 call, P2 as owner)
    g_p2_twins.clear();
    uint32_t SZ = 0, SB = 0;
    if (!wig_ready(SZ, SB)) { logf("P2 wig: not loaded"); return; }
    static const unsigned char kJ[4] = {0x02, 0x0B, 0x0C, 0};   // joints the wig follows (0x4B65A0)
    using HairCtor = unsigned char* (*)(uint32_t, uint32_t, uint32_t, void*, uint32_t, uint64_t, uint64_t, float, uint32_t, const unsigned char*, uint32_t, uint32_t, uint32_t);
    auto before = all_actors();
    swap_in();
    g_p2h_active = true; g_spawning = true;
    unsigned char* w = reinterpret_cast<HairCtor>(g_base + 0x0C9CC0)(h24("coop_p2wig"), SZ, 0, p2 + 0x290, 0x0C, 0, 0, 1.0f, 3, kJ, 0, 0, SB);
    g_p2h_active = false; g_spawning = false;
    swap_out();
    int adopted = p2_adopt_twins(before, nullptr);
    logf("P2 wig: ctor -> %p, %d actors adopted", static_cast<void*>(w), adopted);
}
// ---- P2's accessories (AccDef: a look's rigid pieces on a body joint) ------------------------------
// Built after the hair / wig (those clear g_p2_twins), for the look P2 was built with (model == the
// look's slot S), in the table's order: the attach actor 0x276850(body = P2's work+0x290, joint,
// kms hash, mode null, flags 0) as Emma's 0x25A2A0 / Snake's 0x52FE5A build them (0x8AD90 with
// flags | 0x12). It allocates the actor (0xA89E0, level 8; update 0x276530, die 0x2766A0), looks the
// kms up (0xAEA60(hash, 'k') -> 0xAEAE0) and links the model to the body (0x8A320, 0x8C680); null when
// the kms is missing. Its update copies the joint's matrix and body+0x5C and, with mode null, sets the
// model's hide bits 0x3000 when [0x1552098] & 0x4000 or the body has any of 0x3000 (else clears
// them): no RNG, no allocation. It is not linked as a child (Snake's 0xA9470) but adopted as a twin:
// its update runs with P2's globals and p2h_thunk's p2_attach_hide then copies the body's per-view bits,
// so P2's own first person hides it as it hides the body. Its die (0x8A350(body, model), 0x893C0,
// 0x8A3B0) needs the body alive: P2's die destroys the twins first (p2_destroy_twins), p2_remove marks
// them with P2. The decision reads only the catalogue, the look and the cache (the same on both copies).
void p2_make_accessories(unsigned char* p2, uint32_t model) {
    auto it = g_models.find(g_p2_model_label);
    if (g_p2_model_label.empty() || it == g_models.end() || !it->second.ok || it->second.acc.empty()) return;
    auto& P = it->second;
    if (model != P.S) { logf("P2 acc %s: P2 was built with %06X, not the look's %06X: no accessories", g_p2_model_label.c_str(), model, P.S); return; }
    auto* body = *reinterpret_cast<unsigned char**>(p2 + 0x290);
    if (!body) { logf("P2 acc %s: no body", g_p2_model_label.c_str()); return; }
    using Attach = unsigned char* (*)(void*, int, uint32_t, int*, int);
    for (size_t i = 0; i < P.acc.size(); ++i) {
        auto& A = P.acc[i];
        if (!cache_find(0x0A000000u | A.priv)) { logf("P2 acc %s/%zu: %06X not loaded", g_p2_model_label.c_str(), i, A.priv); continue; }
        // the joint's matrix is the body's object A.joint (body+0x110 + joint * 0x180; count at body+0x64)
        if (A.joint >= *reinterpret_cast<int16_t*>(body + 0x64)) { logf("P2 acc %s/%zu: the body has no joint %d", g_p2_model_label.c_str(), i, A.joint); continue; }
        auto before = all_actors();
        swap_in();
        g_p2h_active = true; g_spawning = true;
        unsigned char* a = reinterpret_cast<Attach>(g_base + 0x276850)(body, A.joint, A.priv, nullptr, 0);
        g_p2h_active = false; g_spawning = false;
        swap_out();
        int adopted = p2_adopt_twins(before, nullptr);
        uint64_t upd = 0;
        if (a) { auto o = g_p2h_orig.find(a); if (o != g_p2h_orig.end()) upd = o->second - reinterpret_cast<uint64_t>(g_base); }
        logf("P2 acc %s/%zu: actor %p update %06llX (%06X on joint %d), %d actors adopted", g_p2_model_label.c_str(), i, static_cast<void*>(a),
             static_cast<unsigned long long>(upd), A.key, A.joint, adopted);
    }
}
void p2_destroy_twins() {
    auto live = all_actors();
    for (auto* t : g_p2_twins)
        if (std::find(live.begin(), live.end(), t) != live.end())
            reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8D40)(t);
    g_p2_twins.clear();
}

// ---- P2's shadow (stage-script shadow-light manager, update 0x588210 L8) ------------------------
// The manager keeps slots of 0xF0 bytes at +0x60: +0 character name, +8 bound body, +0x40.. an
// embedded light (position +0x70, caster +0xE0). Each frame it looks every named slot up in the
// control registry (0x17B3D00, count [0x17B4900]; match ctrl+0x50 == name and ctrl+0xC0 & [mgr+0x3C])
// and binds that body, or releases the slot when the name is not registered. Only P1's slot existed,
// and P2's control is not in the registry outside its own update. So while P2 exists the manager runs
// with a slot copied from P1's under P2's name and with P2's control appended to the registry.
SafetyHookInline g_shadowmgr_hook;
bool g_p2_shadow = true;   // config "p2shadow 0" to turn off
std::vector<unsigned char*> g_shadow_mgrs;   // managers that got a P2 slot
void hooked_shadowmgr(unsigned char* mgr) {
    if (!g_p2_shadow || !g_p2) { g_shadowmgr_hook.call<void>(mgr); return; }
    uint32_t p2name = *reinterpret_cast<uint32_t*>(g_p2 + 0xB0);   // control +0x50
    auto* p1w = at<unsigned char*>(kPlayerWorkRva);
    uint32_t p1name = p1w ? *reinterpret_cast<uint32_t*>(p1w + 0xB0) : 0;
    unsigned char* slots = mgr + 0x60;
    unsigned char* src = nullptr; unsigned char* mine = nullptr; unsigned char* freeslot = nullptr;
    for (int i = 0; i < 0x40; ++i) {
        unsigned char* sl = slots + i * 0xF0;
        uint32_t n = *reinterpret_cast<uint32_t*>(sl);
        if (n == p1name && !src) src = sl;
        if (n == p2name && !mine) mine = sl;
        if (!n && !freeslot) freeslot = sl;
    }
    int& count = at<int>(0x17B4900);
    auto** reg = reinterpret_cast<unsigned char**>(g_base + 0x17B3D00);
    bool added = false;
    if (count >= 0 && count < 0x100) { reg[count] = g_p2 + 0x60; ++count; added = true; }
    // Add P2 the game's way (0x5889C0(manager, name, param, caster flag): fills a free slot from the
    // registry, marks the body as a caster and registers the slot's light with the renderer 0x089AE0),
    // with P1's slot param.
    if (!mine && src && freeslot && added) {
        uint32_t param = *reinterpret_cast<uint32_t*>(src + 0xD8);
        reinterpret_cast<void (*)(unsigned char*, uint32_t, uint32_t, uint32_t)>(g_base + 0x5889C0)(mgr, p2name, param, 1);
        if (std::find(g_shadow_mgrs.begin(), g_shadow_mgrs.end(), mgr) == g_shadow_mgrs.end()) g_shadow_mgrs.push_back(mgr);
        logf("P2 shadow: manager %p: added P2 (name %06X, param %X) -> slot name %06X body %p", static_cast<void*>(mgr), p2name, param,
             *reinterpret_cast<uint32_t*>(freeslot), *reinterpret_cast<void**>(freeslot + 8));
    }
    g_shadowmgr_hook.call<void>(mgr);
    if (added) { --count; reg[count] = nullptr; }
}
void p2_shadow_release(unsigned char* p2) {   // before P2 is freed: drop its slots
    uint32_t p2name = *reinterpret_cast<uint32_t*>(p2 + 0xB0);
    auto live = all_actors();
    for (auto* mgr : g_shadow_mgrs) {
        if (std::find(live.begin(), live.end(), mgr) == live.end()) continue;
        for (int i = 0; i < 0x40; ++i) {
            unsigned char* sl = mgr + 0x60 + i * 0xF0;
            if (*reinterpret_cast<uint32_t*>(sl) == p2name) {   // the game's removal: clear the name, unregister the light
                *reinterpret_cast<uint32_t*>(sl) = 0;
                reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0894A0)(sl + 0x40);
            }
        }
    }
    g_shadow_mgrs.clear();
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
    size_t model_at = 0;
    for (size_t i = 0; i + 5 < sizeof g_p1_opts; ++i)
        if (g_p1_opts[i] == 0x55 && g_p1_opts[i + 1] == 'm' && g_p1_opts[i + 2] == 0x06) {
            model = g_p1_opts[i + 3] | (g_p1_opts[i + 4] << 8) | (g_p1_opts[i + 5] << 16);
            model_at = i + 3;
            break;
        }
    // Optional "model": another model for P2, by name (e.g. "rai_mag") or 24-bit hash (hex). It must
    // already be loaded in this area (resource cache); P1's option bytes are copied and the -m hash
    // in the copy replaced. The name hash is the game's (0x0AE990: h = ((h >> 19) | (h << 5)) + c).
    uint32_t p1_model = model;
    std::string want = p.get("model").asString("");
    if (!want.empty() && model) {
        uint32_t h = 0;
        bool hex = want.size() <= 6 && want.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
        if (hex) h = static_cast<uint32_t>(std::stoul(want, nullptr, 16));
        else for (unsigned char c : want) h = (((h >> 19) | (h << 5)) + c) & 0xFFFFFF;
        model = h;
    }
    using Lookup = void* (*)(uint32_t);
    if (!model || !reinterpret_cast<Lookup>(g_base + 0x0AEAE0)((('k' - 'a') << 24) | model))
        throw coopbridge::Error(-32000, "the -m model is not in this area's resource cache; not spawning");
    // the player init also takes the model's 'c' (cv2) entry (0x5333D2) and uses it unchecked (0x6895D0)
    if (!reinterpret_cast<Lookup>(g_base + 0x0AEAE0)((('c' - 'a') << 24) | model))
        throw coopbridge::Error(-32000, "the -m model's cv2 is not in this area's resource cache; not spawning");
    // GCL_GetOption reads the option list from [[cursor]-8]; P1's cursor slot has been reused by
    // other script calls since, so point a holder of our own at P1's option bytes (in place: the
    // options can hold script expressions that do not survive being copied elsewhere). A model
    // choice patches the 3-byte -m hash in place for the constructor only.
    alignas(16) static uint64_t holder[512] = {};   // the script pushes argument entries past the cursor: keep room after it
    holder[0] = reinterpret_cast<uint64_t>(g_p1_opts_ptr);
    unsigned char model_saved[3] = {0, 0, 0};
    if (model_at) {
        std::memcpy(model_saved, g_p1_opts_ptr + model_at, 3);
        g_p1_opts_ptr[model_at] = model & 0xFF; g_p1_opts_ptr[model_at + 1] = (model >> 8) & 0xFF; g_p1_opts_ptr[model_at + 2] = (model >> 16) & 0xFF;
    }
    uint64_t old_cursor = at<uint64_t>(kGclArgCursorRva);

    snap_data();
    std::vector<unsigned char*> actors_before = all_actors();
    std::vector<unsigned char*> prims_before = prim_snapshot();
    g_p2_prims.clear(); g_p2_prim_purge = 0;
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
    // P2's constructor sets status bit 37 ([0x1552098] 0x2000000000) where P1 has it clear, and the
    // init then takes the other branch: no hair and body shadow helpers (rai_hair_shadow_mt,
    // 0x57C2C0 / 0x579490) and another option table. While P2 is built, the init's two tests of that
    // bit (mov rcx, 0x2000000000 at 0x52F9F3 and 0x52FDCD) test P1's value instead.
    static const unsigned char bit37_mov[] = {0x48, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00};
    const uint32_t bit37_sites[] = {0x52F9F3, 0x52FDCD};
    bool p1_bit37 = (at<uint64_t>(0x1552098) & 0x2000000000ull) != 0 || !g_p2_bit37;
    int patched = 0;
    for (uint32_t rva : bit37_sites) {
        if (p1_bit37 || std::memcmp(g_base + rva, bit37_mov, sizeof bit37_mov) != 0) continue;
        DWORD op = 0; VirtualProtect(g_base + rva, sizeof bit37_mov, PAGE_EXECUTE_READWRITE, &op);
        std::memset(g_base + rva + 2, 0, 8);   // mov rcx, 0: the test then sees "bit clear", as for P1
        VirtualProtect(g_base + rva, sizeof bit37_mov, op, &op);
        FlushInstructionCache(GetCurrentProcess(), g_base + rva, sizeof bit37_mov);
        ++patched;
    }
    // P2's name is not P1's script name 0x9B1527, and the init (0x532F42: cmp esi, 0x9B1527; jnz) then
    // takes Snake's branch: status bit 37, the sna_shadow proxy, Snake values in the shared table
    // 0x97F154. While P2 is built the jnz at 0x532F48 is skipped, so P2 is set up as P1 is.
    static const unsigned char snake_jnz[] = {0x75, 0x04};
    bool snake_patched = false;
    // (on the Tanker P1 is Snake and took that branch itself: P2 does too, else its init rewrote the
    // shared table 0x97F154.. from Snake's values to Raiden's under P1)
    if (std::memcmp(g_base + 0x532F48, snake_jnz, 2) == 0 && g_p2_bit37 && !(at<uint64_t>(0x1552098) & 0x2000000000ull)) {
        DWORD op = 0; VirtualProtect(g_base + 0x532F48, 2, PAGE_EXECUTE_READWRITE, &op);
        g_base[0x532F48] = 0x90; g_base[0x532F49] = 0x90;
        VirtualProtect(g_base + 0x532F48, 2, op, &op); FlushInstructionCache(GetCurrentProcess(), g_base + 0x532F48, 2);
        snake_patched = true;
    }
    // "p2hairshadow 0": P2 gets no hair-shadow actor (0x57C2C0, rai_hair_shadow_mt): the je at
    // 0x52FE2A that skips it when that model is missing is made a jmp while P2 is built.
    bool hs_patched = false;
    if (!g_p2_hair_shadow && g_base[0x52FE2A] == 0x74) {
        DWORD op = 0; VirtualProtect(g_base + 0x52FE2A, 1, PAGE_EXECUTE_READWRITE, &op);
        g_base[0x52FE2A] = 0xEB;
        VirtualProtect(g_base + 0x52FE2A, 1, op, &op); FlushInstructionCache(GetCurrentProcess(), g_base + 0x52FE2A, 1);
        hs_patched = true;
    }
    // Ninja look: the init builds the helmet (0x579560: the two face pieces on head joint 12, in
    // place of the holster / hair helpers 0x579490) only when the player's -f option has 0x40 (the
    // VR ninja stage sets it). While P2 is built: the je at 0x52FDEF that skips it is nopped, and
    // the two kms hashes it attaches (imm32 at 0x5795C2 / 0x57960B) are the mod's private keys.
    struct CodePatch { uint32_t rva; std::vector<unsigned char> old_, new_; };
    std::vector<CodePatch> ninja;
    if (g_p2_model_label == "nin") {
        auto it = g_models.find("nin");
        auto findk = reinterpret_cast<void* (*)(uint32_t)>(g_base + 0x0AEAE0);
        static const unsigned char je7[] = {0x74, 0x07}, imm_open[] = {0x05, 0xFA, 0x77, 0x00}, imm_close[] = {0xB3, 0x69, 0x3D, 0x00};
        if (it != g_models.end() && it->second.FO && findk(0x0A000000u | it->second.FO) && findk(0x0A000000u | it->second.FC) &&
            std::memcmp(g_base + 0x52FDEF, je7, 2) == 0 && std::memcmp(g_base + 0x5795C2, imm_open, 4) == 0 && std::memcmp(g_base + 0x57960B, imm_close, 4) == 0) {
            auto u32 = [](uint32_t v) { return std::vector<unsigned char>{static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v >> 16), 0}; };
            ninja.push_back({0x52FDEF, {je7, je7 + 2}, {0x90, 0x90}});
            // on the Tanker P1 is Snake (status bit 37), and P2's init took Snake's jne at 0x52FDE2 before
            // the helmet test: its bit-37 test (mov rcx, 0x2000000000 at 0x52FDCD) is made to test 0
            static const unsigned char b37[] = {0x48, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00};
            if ((at<uint64_t>(0x1552098) & 0x2000000000ull) && std::memcmp(g_base + 0x52FDCD, b37, sizeof b37) == 0)
                ninja.push_back({0x52FDCD, {b37, b37 + sizeof b37}, {0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0}});
            ninja.push_back({0x5795C2, {imm_open, imm_open + 4}, u32(it->second.FO)});
            ninja.push_back({0x57960B, {imm_close, imm_close + 4}, u32(it->second.FC)});
        } else logf("P2 spawn: ninja helmet not available (pieces not loaded or code differs)");
    }
    auto apply = [&](bool on) {
        for (auto& c : ninja) {
            DWORD op = 0; VirtualProtect(g_base + c.rva, c.old_.size(), PAGE_EXECUTE_READWRITE, &op);
            std::memcpy(g_base + c.rva, on ? c.new_.data() : c.old_.data(), c.old_.size());
            VirtualProtect(g_base + c.rva, c.old_.size(), op, &op); FlushInstructionCache(GetCurrentProcess(), g_base + c.rva, c.old_.size());
        }
    };
    apply(true);
    unsigned char* actor = nullptr;
    {
        GclStateGuard gcl;
        ProcInstall pi; pi.install(g_p1_proc);
        g_spawning = true;
        actor = ctor(name, 0);
        g_spawning = false;
    }
    apply(false);
    if (!ninja.empty()) logf("P2 spawn: built with the ninja helmet");
    if (hs_patched) {
        DWORD op = 0; VirtualProtect(g_base + 0x52FE2A, 1, PAGE_EXECUTE_READWRITE, &op);
        g_base[0x52FE2A] = 0x74;
        VirtualProtect(g_base + 0x52FE2A, 1, op, &op); FlushInstructionCache(GetCurrentProcess(), g_base + 0x52FE2A, 1);
    }
    if (snake_patched) {
        DWORD op = 0; VirtualProtect(g_base + 0x532F48, 2, PAGE_EXECUTE_READWRITE, &op);
        std::memcpy(g_base + 0x532F48, snake_jnz, 2);
        VirtualProtect(g_base + 0x532F48, 2, op, &op); FlushInstructionCache(GetCurrentProcess(), g_base + 0x532F48, 2);
    }
    if (model_at) std::memcpy(g_p1_opts_ptr + model_at, model_saved, 3);
    for (uint32_t rva : bit37_sites) {
        if (p1_bit37 || std::memcmp(g_base + rva, bit37_mov, sizeof bit37_mov) == 0) continue;
        DWORD op = 0; VirtualProtect(g_base + rva, sizeof bit37_mov, PAGE_EXECUTE_READWRITE, &op);
        std::memcpy(g_base + rva, bit37_mov, sizeof bit37_mov);
        VirtualProtect(g_base + rva, sizeof bit37_mov, op, &op);
        FlushInstructionCache(GetCurrentProcess(), g_base + rva, sizeof bit37_mov);
    }
    logf("P2 spawn: status bit 37 for P1 %d; init tests patched %d", p1_bit37 ? 1 : 0, patched);
    std::memcpy(g_base + kIdxStoreRva, idx_store, sizeof idx_store);
    FlushInstructionCache(GetCurrentProcess(), g_base + kIdxStoreRva, sizeof idx_store);
    VirtualProtect(g_base + kIdxStoreRva, sizeof idx_store, oldp, &oldp);
    at<uint64_t>(kGclArgCursorRva) = old_cursor;
    save_globals(g_p2_saved);
    load_globals(g_p1_saved);
    if (auto* q = p2_saved_global(0x16E9950)) std::memset(q, 0, 0xC);   // P2 starts with no pending life changes
    p2_persist_restore();
    if (g_p2_persist_on && g_p2_persist_ok && !g_block_swap_full) {   // the player's life is work+0x8D2 (the ctor copied P1's)
        int16_t life; std::memcpy(&life, g_p2_saved.block + 0xFA, 2);
        if (life < 1) life = 1;
        *reinterpret_cast<int16_t*>(actor + 0x8D2) = life;
    }
    g_inv_prev_ok = false;
    g_hb_p2 = 0;   // as 0x6B40B zeroes the word for a new stage
    g_wb_p2 = 0;
    if (auto* q = p2_saved_global(0x16ED100)) std::memset(q, 0, 8);   // the constructor ran with P1's: P2 has no scope overlay yet
    if (auto* q = p2_saved_global(0x16E9AB8)) std::memset(q, 0, 0x10);   // nor BDU models (P2's own BDU writes them in P2's update)
    if (auto* q = p2_saved_global(0x16E8950)) std::memset(q, 0, 8);   // nor a Nikita missile (P1's pointer was copied)
    if (auto* q = p2_saved_global(0x17DF7E2)) std::memset(q, 0, 2);   // nor its fuel left
    if (auto* q = p2_saved_global(0x17DF6D0)) std::memset(q, 0, 8);   // no Stinger lock inherited from P1
    if (auto* q = p2_saved_global(0x16E83F0)) std::memset(q, 0, 8);   // nor P1's Stinger spawn gate / count
    if (auto* q = p2_saved_global(0x16E9428)) std::memset(q, 0, 0xC);    // nor P1's locker target point
    if (auto* q = p2_saved_global(0x16E9458)) std::memset(q, 0, 0x24);   // nor P1's current locker (P2 is in none)
    {
        size_t o98 = 0, o = 0;
        for (auto& gl : kPlayerGlobals) { if (gl.rva == 0x1552098) o98 = o; o += gl.size; }
        uint64_t s1, s2, s1b, s2b;
        std::memcpy(&s1, g_p1_saved.globals + o98, 8); std::memcpy(&s2, g_p2_saved.globals + o98, 8);
        std::memcpy(&s1b, g_p1_saved.globals + o98 + 8, 8); std::memcpy(&s2b, g_p2_saved.globals + o98 + 8, 8);
        if (!(s1 & 0x2000000000ull) && (s2 & 0x2000000000ull)) {   // P2 keeps P1's value of bit 37
            uint64_t fixed = s2 & ~0x2000000000ull; std::memcpy(g_p2_saved.globals + o98, &fixed, 8);
        }
        logf("P2 spawn: status [0x1552098] P1 %016llX P2 %016llX, [0x15520A0] P1 %016llX P2 %016llX",
             static_cast<unsigned long long>(s1), static_cast<unsigned long long>(s2), static_cast<unsigned long long>(s1b), static_cast<unsigned long long>(s2b));
    }
    { int used = 0; for (int k = 2; k < 512; ++k) if (holder[k]) used = k; logf("P2 spawn: argument holder written up to slot %d", used); }
    logf("P2 spawn: ctor %llX name %06X model %06X index %u -> actor %p", static_cast<unsigned long long>(reinterpret_cast<unsigned char*>(ctor) - g_base), name, model, index, actor);
    size_t changed = log_data_diff("spawn", 300);
    if (!actor) throw coopbridge::Error(-32000, "player constructor failed");
    g_p2 = actor;
    squad_reset();   // a new P2 starts its alert squad record again from P1's
    p2_adopt_helpers(actors_before, actor, at<unsigned char*>(kPlayerWorkRva));
    // P2's first-person hands actor (ctor 0x57D3D0, die 0x57D3B0) keeps the view it is drawn in at
    // +0x238 (from work+0x1428 at construction, 0x57D4B3), which is still 0 while P2 is built, so
    // P2's hands and gun showed in view 0 (the host's screen) and were hidden on the guest's (view 1).
    for (auto& [h, die] : g_p2h_die)
        if (die == reinterpret_cast<uint64_t>(g_base + 0x57D3B0)) {
            *reinterpret_cast<int*>(h + 0x238) = 1;
            logf("P2 spawn: hands actor %p drawn in view 1", static_cast<void*>(h));
        }
    // Raiden's hair on Raiden's model and on the looks with Raiden's bare head (LF_RHAIR: the guard
    // disguise, naked Raiden); on the Tanker those wear the brown wig (LF_WIG). Then the look's
    // accessories (after: the hair / wig start the twin list again).
    bool wig_look(const std::string& label);
    bool look_flag(const std::string& label, uint8_t f);
    if (tanker_now() && wig_look(g_p2_model_label)) p2_make_wig(actor);
    else if (model == p1_model || look_flag(g_p2_model_label, LF_RHAIR)) p2_make_hair(actor, name);
    else { g_p2_twins.clear(); logf("P2 spawn: model %06X is not P1's %06X: no hair replay", model, p1_model); }
    p2_make_accessories(actor, model);
    p2_prims_note(prims_before);
    g_p2_prim_watch = 120;
    logf("P2 drawables: %zu registered by the constructor", g_p2_prims.size());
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
        std::memcpy(actor + 0x620, pos, sizeof pos);   // the init's copies of the start point (0x52F1CF..0x52F217)
        std::memcpy(actor + 0x630, pos, sizeof pos);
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
    uint32_t rng0 = at<uint32_t>(0x85278C), rng1 = at<uint32_t>(0x16CB9C4), rng2 = at<uint32_t>(0x98AE08);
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
    at<uint32_t>(0x85278C) = rng0; at<uint32_t>(0x16CB9C4) = rng1; at<uint32_t>(0x98AE08) = rng2;
}

// Diagnostic: log every change of the current camera (0x014090(cam), cam = camera object + 0x40)
// with the calling code, to find what switches cameras between zones.
SafetyHookInline g_setcam_hook;
unsigned char* g_setcam_last = nullptr;
// At most 10 logged changes a second: the guest's two views switch the camera twice a frame (about
// 4000 lines a minute, hundreds of MB over a long session); the rest are counted and summarised.
uint64_t g_setcam_sec = 0; int g_setcam_in_sec = 0; uint64_t g_setcam_quiet = 0;
void hooked_setcam(unsigned char* cam) {
    if (cam != g_setcam_last) {
        uint64_t sec = GetTickCount64() / 1000;
        if (sec != g_setcam_sec) {
            if (g_setcam_quiet) logf("setcam: %llu more changes not logged", static_cast<unsigned long long>(g_setcam_quiet));
            g_setcam_sec = sec; g_setcam_in_sec = 0; g_setcam_quiet = 0;
        }
        if (++g_setcam_in_sec > 10) { ++g_setcam_quiet; g_setcam_last = cam; return g_setcam_hook.call<void>(cam); }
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

std::vector<uint32_t> g_zone_cam_ids;   // cameras switched from a player's zone check (0x0730D0)
uint64_t hooked_gclcam(uint32_t id) {
    void* frames[20] = {};
    USHORT n = RtlCaptureStackBackTrace(0, 20, frames, nullptr);
    // Zone-driven cameras: requested from a player's zone check (return address 0x073664 / 0x07367F
    // in the player's control routine on the stack). The system stack walk cannot get out of the hook
    // trampoline, so the raw stack is scanned (bounded by this thread's stack).
    {
        auto* sp = reinterpret_cast<uint64_t*>(__builtin_frame_address(0));
        ULONG_PTR slo = 0, shi = 0; GetCurrentThreadStackLimits(&slo, &shi);
        uint64_t z1 = reinterpret_cast<uint64_t>(g_base + 0x073664), z2 = reinterpret_cast<uint64_t>(g_base + 0x07367F);
        for (int i = 0; i < 0x400 && reinterpret_cast<ULONG_PTR>(sp + i + 1) <= shi; ++i)
            if (sp[i] == z1 || sp[i] == z2) {
                if (std::find(g_zone_cam_ids.begin(), g_zone_cam_ids.end(), id) == g_zone_cam_ids.end()) {
                    g_zone_cam_ids.push_back(id);
                    logf("camtwin: camera %06X is zone-driven", id);
                }
                break;
            }
    }
    // selftrap: cameras a self-effect run switches (P2's twin) are driven by P2's own commands, not
    // mirrored from P1's (cam_twin_tick), also when the switch comes from a timer or a callback
    if (g_p2_self && std::find(g_zone_cam_ids.begin(), g_zone_cam_ids.end(), id) == g_zone_cam_ids.end()) {
        g_zone_cam_ids.push_back(id);
        logf("camtwin: camera %06X is driven by a self-effect trap", id);
    }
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
    // selftrap: a self-effect trap's timer and callback cut P2's twins (they run outside P2's update too)
    if (g_p2_updating || g_p2_self) { ++g_twin_redirects; return find(id, 1); }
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
    // Cameras the stage switches on by itself (not from a zone, e.g. the area's default camera
    // 3D568C on the Strut A roof) are on for P2 whenever they are on for P1.
    for (auto& [t, src] : g_twin_pairs) {
        uint32_t id = *reinterpret_cast<uint32_t*>(src + 0x9C);
        if (std::find(g_zone_cam_ids.begin(), g_zone_cam_ids.end(), id) != g_zone_cam_ids.end()) continue;
        *reinterpret_cast<int*>(t + 0x2C) = *reinterpret_cast<int*>(src + 0x2C);
    }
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
std::vector<uint64_t> g_p2_blocked_seen;   // (trap, command) pairs logged this epoch (cleared in ls_epoch_begin)
extern uint32_t g_cur_trap;
int64_t gcl_noop(void*) { return 0; }
struct { uint32_t hash, pad; void* fn; } g_noop_entry{0, 0, reinterpret_cast<void*>(&gcl_noop)};
extern bool g_p2h_active;
int g_blocked_stack_logs = 0;
// rsp: the game's stack at the block; the raw qwords above it that point into the game's code
// (return-address candidates, plus noise) show which routine ran the script in P2's pass.
void note_blocked(uint32_t h, uintptr_t rsp) {
    ++g_p2_blocked;
    if (g_blocked_stack_logs < 60) {
        ++g_blocked_stack_logs;
        char stack[700] = {}; size_t sl = 0;
        auto lo = reinterpret_cast<uint64_t>(g_base) + 0x1000, hi = reinterpret_cast<uint64_t>(g_base) + 0x722000;
        ULONG_PTR slo = 0, shi = 0; GetCurrentThreadStackLimits(&slo, &shi);
        for (int i = 0; i < 0x300 && rsp && sl < sizeof stack - 12; ++i) {
            if (rsp + (i + 1) * 8 > shi || rsp < slo) break;   // stay inside this thread's stack
            uint64_t a = reinterpret_cast<uint64_t*>(rsp)[i];
            if (a >= lo && a < hi)
                sl += std::snprintf(stack + sl, sizeof stack - sl, " %06llX", static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(g_base)));
        }
        logf("P2 pass block %06X (frame %llu, %s, exec %llX) stack:%s", h, static_cast<unsigned long long>(g_frames),
             g_p2h_active ? "helper" : "P2", static_cast<unsigned long long>(at<uint64_t>(0x1674968)), stack);
    }
    uint64_t k = (static_cast<uint64_t>(g_cur_trap) << 32) | h;
    if (std::find(g_p2_blocked_seen.begin(), g_p2_blocked_seen.end(), k) == g_p2_blocked_seen.end() && g_p2_blocked_seen.size() < 512) {
        g_p2_blocked_seen.push_back(k);
        if (g_cur_trap) logf("camtwin: P2 pass blocked script command %06X (trap %06X)", h, g_cur_trap);
        else logf("camtwin: P2 pass blocked script command %06X", h);
    }
}
extern int g_p2_trap_wild;
// chara / chara-call in P2's pass are decided here, at the dispatch, from the command's first argument
// (rcx = the argument start; a literal strcode, type 6 / 8 + 3 bytes, or an int, type 9 / 0xA / 0xD + 4
// bytes: the encodings of the value reader 0xA6DE0), resolved with the original lookup (a pure binary
// search). The lookup hook (hooked_charaid) cannot tell its caller any more: MGSHDFix 5.0.4 hooks
// GM_GetCharaID (0x767C0) on top of ours, so the return address it sees is MGSHDFix's, and every chara
// command in P2's pass went through unfiltered (seen live: P2 set off w12a's exit trap and its pad lock,
// caption and fade to black ran; the load did not, both copies stayed black).
bool gcl_peek_hash(const unsigned char* a, uint32_t* h) {
    if (!a) return false;
    unsigned char t = a[0];
    if (t == 6 || t == 8) { *h = a[1] | (a[2] << 8) | (a[3] << 16); return true; }
    if (t == 9 || t == 0xA || t == 0xD) { std::memcpy(h, a + 1, 4); return true; }
    return false;
}
bool p2_query_chara(void* fn);
extern SafetyHookInline g_charaid_hook;
int64_t gcl_noop_query(void*) { at<int64_t>(0x17DB928) = 0; return 0; }   // what chara-call leaves for a chara that returned 0
struct { uint32_t hash, pad; void* fn; } g_noop_query_entry{0, 0, reinterpret_cast<void*>(&gcl_noop_query)};
int64_t gcl_noop_miss(void*) { return -1; }
struct { uint32_t hash, pad; void* fn; } g_noop_miss_entry{0, 0, reinterpret_cast<void*>(&gcl_noop_miss)};
uint64_t g_p2_chara_checked = 0;
// Handlers a relayed trap never runs (team relay): doorway / collision walls, player-work writers
// (hang, press-button and fall traps), the status word 0x15520A0, the player message registration.
const char* team_deny_fn(void* f) {
    auto is = [&](uint32_t rva) { return f == g_base + rva; };
    if (!f) return nullptr;
    if (is(0x547C50) || is(0x547BC0)) return "doorway wall";
    if (is(0x4C21A0) || is(0x4C21B0)) return "player status word";
    if (is(0x550780)) return "player message hook";
    // 0x516600..0x5169FF: player-work writers, except the pure queries 0x516630 / 0x5166F0 / 0x516720
    // and the status bit 48 pair 0x516810 (8B19F0, sets) / 0x5167F0 (2981FA, clears): those go with
    // the team's scripted scenes and pad locks (w12b 8BC637, w13a 624638, w14a 79C638 are TEAM_MOVE
    // only with them allowed), and a relayed trap acts on P1 as the team on purpose
    uintptr_t r = static_cast<uintptr_t>(static_cast<unsigned char*>(f) - g_base);
    if (r >= 0x516600 && r < 0x516A00 && r != 0x516630 && r != 0x5166F0 && r != 0x516720 && r != 0x516810 && r != 0x5167F0)
        return "player-work writer";
    return nullptr;
}
extern bool g_trap_relaying;
uint64_t g_relay_denied = 0;
int g_relay_deny_logs = 0;
void* chara_fn(uint32_t h);
bool self_fn_ok(void* f);         // selftrap: handlers a self-effect trap may run for P2
uint64_t g_self_dropped = 0;      // selftrap: commands / messages dropped in self runs (rumble, foreign mesg)
bool g_p2_cam_block = false;      // selftrap phase 0: P2's pass runs a trap that stores a player callback
bool g_p2_lockers = true;         // P2 uses lockers (see "P2 uses lockers"; shared sim setting "p2lockers")
void hooked_gcldisp(SafetyHookContext& ctx) {
    if (g_trap_relaying) {   // a trap run as P1 for the team: the deny list again (defence in depth)
        auto* entry = reinterpret_cast<unsigned char*>(ctx.rdi);
        auto* fn = *reinterpret_cast<unsigned char**>(entry + 8);
        if (fn != g_base + 0x07E930 && fn != g_base + 0x07E9A0) return;
        uint32_t h = 0;
        if (!gcl_peek_hash(reinterpret_cast<const unsigned char*>(ctx.rcx), &h)) return;
        const char* why = team_deny_fn(chara_fn(h & 0xFFFFFF));
        if (!why) return;
        ++g_relay_denied;
        if (g_relay_deny_logs < 40) { ++g_relay_deny_logs; logf("trap relay: dropped chara %06X (%s)", h & 0xFFFFFF, why); }
        ctx.rdi = fn == g_base + 0x07E9A0 ? reinterpret_cast<uintptr_t>(&g_noop_query_entry) : reinterpret_cast<uintptr_t>(&g_noop_entry);
        return;
    }
    if (!(g_p2_updating || g_p2_self) || !g_cam_twin) return;
    auto* entry = reinterpret_cast<unsigned char*>(ctx.rdi);
    auto* fn = *reinterpret_cast<unsigned char**>(entry + 8);
    if (g_p2_self) {   // selftrap: a self-effect trap's commands for P2 (with P2's globals)
        if (fn == g_base + 0x07E930 || fn == g_base + 0x07E9A0) {
            bool query = fn == g_base + 0x07E9A0;
            uint32_t h = 0;
            bool peeked = gcl_peek_hash(reinterpret_cast<const unsigned char*>(ctx.rcx), &h);
            void* target = peeked ? g_charaid_hook.call<void*>(h) : nullptr;
            ++g_p2_chara_checked;
            if (peeked && !target) { ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_miss_entry); return; }
            if (target == g_base + 0x06F120) {   // vibration: its update always drives pad 0 (the host's controller)
                ++g_self_dropped;
                ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_entry);
                return;
            }
            if (target && self_fn_ok(target)) return;
            note_blocked((query ? 0x2000000 : 0x1000000) | (h & 0xFFFFFF), ctx.rsp);
            ctx.rdi = query ? reinterpret_cast<uintptr_t>(&g_noop_query_entry) : reinterpret_cast<uintptr_t>(&g_noop_entry);
            return;
        }
        if (fn == g_base + 0x07E9F0) return;                                  // mesg: rewritten / filtered in hooked_msgsend
        if (fn >= g_base + 0x0A8000 && fn < g_base + 0x0A8400) return;        // the interpreter's own built-ins
        note_blocked(*reinterpret_cast<uint32_t*>(entry), ctx.rsp);
        ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_entry);
        return;
    }
    if (fn == g_base + 0x07E930 || fn == g_base + 0x07E9A0) {             // chara / chara-call with a result
        bool query = fn == g_base + 0x07E9A0;
        uint32_t h = 0;
        bool peeked = gcl_peek_hash(reinterpret_cast<const unsigned char*>(ctx.rcx), &h);
        void* target = peeked ? g_charaid_hook.call<void*>(h) : nullptr;
        ++g_p2_chara_checked;
        if (peeked && !target) {   // not in the stage / resident tables: the vanilla command returns -1 and does nothing, but MGSHDFix's
            ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_miss_entry);   // lookup (all stages' tables) would resolve it: do what vanilla does
            return;
        }
        // P2's camera twins / pure player-state queries; the camera not for a trap that stores a player
        // callback (selftrap phase 0: its camera's off switch is in the callback, which P2 never runs)
        if (target && (query ? p2_query_chara(target) : (target == g_base + 0x06C4F0 && !g_p2_cam_block))) return;
        note_blocked((query ? 0x2000000 : 0x1000000) | (h & 0xFFFFFF), ctx.rsp);
        ctx.rdi = query ? reinterpret_cast<uintptr_t>(&g_noop_query_entry) : reinterpret_cast<uintptr_t>(&g_noop_entry);
        return;
    }
    if (g_p2_trap_wild && fn == g_base + 0x07E9F0) return;                // mesg from an "any actor" trap (filtered in hooked_msgsend)
    if (g_p2_lockers && g_p2_updating && fn == g_base + 0x07E9F0) return;  // mesg: only a locker trap's to the lent name goes on (locker_msg_filter)
    if (fn >= g_base + 0x0A8000 && fn < g_base + 0x0A8400) return;        // the interpreter's own built-ins (if, ...)
    note_blocked(*reinterpret_cast<uint32_t*>(entry), ctx.rsp);
    ctx.rdi = reinterpret_cast<uintptr_t>(&g_noop_entry);
}
// Trap runner 0x0B18F0(trap, zone state, event, arg): runs a trap's script procedure for an actor
// entering / staying in / leaving a trap zone (from the player's control routine 0x0730D0 ->
// 0x0B2C10). P2's zone state carries P1's name (camtwin: so P2 switches P1's zone cameras for its
// own twins), so P2 also runs P1's other traps, cutscene triggers included. The script filter
// above blocks their commands, but assignments and nested procedures still ran and changed the
// shared script variables (e.g. a cutscene's step flags: P1 then skipped the stairs-cutscene lean
// and walk). During P2's update the variable areas are saved before a trap runs and put back after
// it, so only its camera commands (P2's own twins) have an effect. Variable areas (0x0A6240, by
// bits 20..23 of the variable code): 0x8 -> [0x949340] + offset (the state block, 0x1598 bytes; the
// first 0x200 are already per player), 0x1 -> 0x1670320 + offset (0x200), other -> [0x949330] + offset (0x1C00).
// Auto-pause: the pause toggle (0x06A46F) pauses when Engine.dll's
// BP_COsContext_ShouldPauseApplication (IAT 0x722350, thunk 0x67DABA) says so (window focus, overlay).
// That is local OS state: under lockstep a copy that lost focus paused on its own (desync), and with
// both windows unfocused both copies sat paused. While lockstep is on it answers "no"; Start still pauses.
using ShouldPauseFn = uint64_t (*)(uint64_t, uint64_t);
ShouldPauseFn g_should_pause_orig = nullptr;
extern int g_ls_role;
extern bool g_bginput; extern uint64_t g_session_ends;
uint64_t hooked_should_pause(uint64_t a, uint64_t b) {
    if (g_ls_role) return 0;
    if (g_bginput && g_session_ends) return 0;   // a same-PC test after its session ended: the unfocused copy must not pause
    return g_should_pause_orig ? g_should_pause_orig(a, b) : 0;
}
void install_should_pause_hook() {
    auto** slot = reinterpret_cast<ShouldPauseFn*>(g_base + 0x722350);
    DWORD oldp;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &oldp)) { logf("pause: IAT hook failed"); return; }
    g_should_pause_orig = *slot;
    *slot = reinterpret_cast<ShouldPauseFn>(&hooked_should_pause);
    VirtualProtect(slot, 8, oldp, &oldp);
    logf("pause: OS auto-pause disabled under lockstep (IAT 0x722350, was %p)", reinterpret_cast<void*>(g_should_pause_orig));
}

// Zone check 0x0B2C10 (called from the player's control routine): traps whose entry has flag 8 match
// the name of the current player's control, [[0x1552088]+0x50] (0x0B1A65..0x0B1A72), not the trap
// name at zone state +0x10 that P2 borrows from P1. In P2's update that was P2's own name, so P2
// never set off those traps (w14a's camera zones: P2 kept the area's default camera where P1 got
// zone camera E1E294). P2's control name reads as P1's for the zone check only (lent for the whole
// update, P2 would also take P1's script messages).
SafetyHookInline g_zonecheck_hook;
// (During P2's update [0x17DF780] already holds P2's work, so the lent name is the trap name P2
// borrows for its update, work+0x190. With the names equal the trap code treats P2 as "the player"
// (0x0B13E0: isPlayer = zs+0x10 == [[0x1552088]+0x50]) and checks P2's own facing, stance and
// buttons; as a non-player those conditions were skipped and conditional stay traps always passed:
// P2 got camera 609A71 on the w14a walkway where P1, facing the same way, did not.)
uint64_t hooked_zonecheck(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    if (!(g_p2_updating && g_cam_twin && g_p2)) return g_zonecheck_hook.call<uint64_t>(a, b, c, d);
    uint32_t own = *reinterpret_cast<uint32_t*>(g_p2 + 0xB0);
    *reinterpret_cast<uint32_t*>(g_p2 + 0xB0) = *reinterpret_cast<uint32_t*>(g_p2 + 0x190);
    // Trap button conditions (-b / -k, 0xB13E0: 0x0B17F3 reads the presses of pad [trap+0x30], 0 unless
    // -H) test pad 0 = P1's pad even in P2's check: a locker's "open" (Triangle facing the door) fired
    // on P1's press, never on P2's. With p2lockers, P2's check sees P2's pad (slot 1) in pad 0's
    // held / press / release words (lockstep pad state on both copies), put back right after.
    unsigned char pad0[12], *p0 = g_base + 0x167D710 + 4, *p1 = g_base + 0x167D738 + 4;
    if (g_p2_lockers) { std::memcpy(pad0, p0, 12); std::memcpy(p0, p1, 12); }
    uint64_t r = g_zonecheck_hook.call<uint64_t>(a, b, c, d);
    if (g_p2_lockers) std::memcpy(p0, pad0, 12);
    *reinterpret_cast<uint32_t*>(g_p2 + 0xB0) = own;
    return r;
}
SafetyHookInline g_traprun_hook;
bool g_trap_sandbox = true;
uint64_t g_trap_sandboxed = 0;
int g_trap_sandbox_logs = 0;
struct VarArea { unsigned char* p = nullptr; size_t n = 0; std::vector<unsigned char> save; };
VarArea g_var_areas[3];
size_t readable_span(unsigned char* p, size_t want) {
    size_t got = 0;
    while (got < want) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(p + got, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !(mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY))) break;
        got = static_cast<size_t>(static_cast<unsigned char*>(mi.BaseAddress) + mi.RegionSize - p);
    }
    return got < want ? got : want;
}
const char* pass_name();
// P2 opens doors like any other actor (p2doors): a door counts the actors inside its zone from
// "any actor" trap scripts (trap name 0x14C9: mesg <door> 1 on enter, 2 on leave; door update
// 0x5C4B50 reads them by its name at +0xB8). In P2's pass those mesg commands now go through, but
// only to live door actors and only types 1/2; the player-only doorway walls (0x547670 actors,
// driven by traps for P1's name) never get P2's messages. A per-door ledger keeps P2's enters and
// leaves paired; P2's open enters are closed when P2 dies (area change, cutscene cut).
bool g_p2_doors = true;
int g_p2_trap_wild = 0;
std::map<uint32_t, int> g_p2_door_net;
char g_p2_door_area[16] = {};
// ---- Team relay (traprelay 1, default on; host's value) -------------------------------------------
// P2 borrows P1's trap name, so P2's zone checks set off the stage's player traps too, but P2's pass
// runs only their camera commands (the script filter above, the variable sandbox below). Story and
// team traps P2 reaches first (w12b's stairs scene 8BC637, codec calls, story flags) are run again
// "as P1" right after P2's update: P1's globals, a zone state with P2's position and P1's name.
// Which traps: a static walk of the trap's script closure (trap_class: the trap is for the player's
// name, is no area exit, no zone camera (-c), has no button condition (-b/-k), the walk is complete,
// reaches nothing on the deny list (doorway walls, player-work writers, hang / fall / clamp
// messages to the player) and at least one team marker (forced codec, pad lock, commit, scene
// controller, skip watcher, script camera, event mode, fade, letterbox, restart, or a write to a
// shared script variable)). Events follow the team's presence (the union of both players, ledger
// g_team): P2's enter is relayed only while P1 is outside, and P1's own enter is then skipped
// (the team is in already); P1's leave while P2 is inside is skipped and P2's later leave relayed;
// a stay is relayed only while P1 is outside. An entry is released once neither player is inside,
// P1 is free (spawnwait's g_p1_free_ticks) and no scripted scene runs. Everything read is simulation
// state (script bytes, zone states, positions, the lockstep epoch): both copies decide alike.
struct TrapRelay { uint64_t trap, key, ev, arg; uint32_t zone = 0; };   // zone: the dispatcher's zone hash (zs+0x18) when queued, 0 = the trap's own
std::vector<TrapRelay> g_trap_relay;
bool g_trap_relay_on = true, g_trap_relaying = false;
std::string g_relay_move = "place";   // config "relaymove place|wait": scripted scenes that act on P1 (TEAM_MOVE)
uint64_t g_team_relays = 0, g_team_kept = 0, g_team_skips = 0, g_team_dropped = 0;
int g_trap_logs = 0;
uint32_t g_cur_trap = 0;   // the trap whose script runs in P2's pass (note_blocked)
// ---- Area exits wait for both players (exitgate 1, default on; host's value) ------------------------
// An area exit is a trap for the player's name (w12a's roof door: trap F2C637 -> `8B3DF5 'w12b'` (a
// stage prefetch, handler 0x7E710), proc 14C221 (pad lock, caption, fade with -p 23ADF5 -> ED23EE ->
// `load 'w12b'`)). An exit trap P1 enters (event 0x670D6B in P1's own zone check) is not run while P2
// is not inside the same trap: it waits ("WAITING FOR PLAYER 2 AT THE DOOR") and runs, as P1, right
// after P1's update on the tick P2's zone state holds it too; it is dropped when P1 leaves the trap
// (enter it again to go). P2 entering first does nothing (its pass runs no commands) until P1 comes.
// With no P2 (solo, scene, model switch) the exit runs at once. Zone states: inside count u16 +0x1E,
// inside list of trap pointers +0x50 (0x0B1B60..0x0B1B78); P1's at work+0x180, P2's at g_p2+0x180.
// Recognising an exit: the trap's script (trap+0x10 bit 2: +0x18 is a proc id, else a block pointer;
// runner 0x0B18F0) is walked for the prefetch 8B3DF5 or `load` 37C884, following proc calls 3 deep.
// Script layout (statement headers as read by the interpreter): low nibble 0..0xC = length, 0xD / 0xE
// / 0xF = 1 / 2 / 3 length bytes (0xA6A40); 0x6x command {hash24, args-length (0xA76C0: one byte
// below 0x80, else two bytes & 0x7FFF), args}, 0x7x proc call
// {id24, args}, 0x3x expression, 0x8x block, 0x00 end. Procs: table [0x1674950] of {id, offset}
// (count [0x1674958], sorted), body at [0x1674960] + offset. Everything read is simulation state
// (the same script on both copies), so both copies decide alike.
extern bool g_session, g_ls_active; extern uint32_t g_ls_T, g_ls_epoch;
bool g_exit_gate = true;
bool g_spawn_wait = true;   // config "spawnwait 0|1": P2's epoch spawn waits for P1's walk-in (ls_pre_tick)
struct ExitPend { uint64_t trap = 0, arg = 0; uint32_t hash = 0; uint64_t since = 0; char area[16] = {}; bool on = false; };
ExitPend g_exit_pend;
struct ExitStay { uint64_t trap = 0, tick = 0; } g_exit_stay;   // the stay exit P1 last waited in (and its last tick)
extern uint32_t g_ls_T;
// P1 waits at an exit: an enter held (g_exit_pend) or a stay held on this or the last tick
bool p1_at_exit() { return g_exit_pend.on || (g_exit_stay.trap && g_ls_T <= g_exit_stay.tick + 1); }
bool g_exit_p2_waiting = false;   // P2 stands in an exit trap that P1 is not in (hint only)
uint64_t g_exit_waits = 0, g_exit_runs = 0;
const unsigned char* gcl_hdr(const unsigned char* p, uint32_t* len) {
    unsigned n = p[0] & 0xF;
    if (n == 0xD) { *len = p[1]; return p + 2; }
    if (n == 0xE) { *len = p[1] | (p[2] << 8); return p + 3; }
    if (n == 0xF) { *len = p[1] | (p[2] << 8) | (p[3] << 16); return p + 4; }
    *len = n; return p + 1;
}
const unsigned char* gcl_proc_body(uint32_t id) {
    auto* tbl = at<unsigned char*>(0x1674950); int n = at<int>(0x1674958); auto* base = at<unsigned char*>(0x1674960);
    if (!tbl || !base || n <= 0 || n > 0x10000 || readable_span(tbl, static_cast<size_t>(n) * 8) < static_cast<size_t>(n) * 8) return nullptr;
    // as the interpreter's lookup 0xA7920: the low 24 bits are the offset (the top byte is the proc's
    // local count); not found, it tries id | [0x17DB930] once more
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t want = pass ? (id | at<uint32_t>(0x17DB930)) : id;
        if (pass && want == id) break;
        for (int i = 0; i < n; ++i)
            if (*reinterpret_cast<uint32_t*>(tbl + i * 8) == want) return base + (*reinterpret_cast<uint32_t*>(tbl + i * 8 + 4) & 0xFFFFFF);
    }
    return nullptr;
}
// A proc reference (value type 0xE, 2-byte index): the reader 0xA7B00 takes entry <index> of the
// u32 table [0x1674978] (bit 31 cleared) as an offset from [0x1674980]. Bounded by the proc count.
const unsigned char* gcl_proc_ref(unsigned idx) {
    auto* tbl = at<unsigned char*>(0x1674978); auto* base = at<unsigned char*>(0x1674980); int n = at<int>(0x1674958);
    if (!tbl || !base || n <= 0 || idx >= static_cast<unsigned>(n) || readable_span(tbl + idx * 4, 4) < 4) return nullptr;
    return base + (*reinterpret_cast<uint32_t*>(tbl + idx * 4) & 0x7FFFFFFF);
}
// ---- Generic GCL walker -------------------------------------------------------------------------
// Walks a script closure statically: command statements (hash, decoded arguments with option
// letters), proc calls (0x7x), blocks in arguments (timer -e, if branches), and, when enabled,
// the tokens of 0x3x expressions (postfix: operands as in arguments, 0xA0 end, 0xA1..0xBF
// operators that each pop two entries and push one (unary ones take a dummy 0 first; 0xB6 assigns
// to the entry below the top, a variable or a 0x9x local: 0xA8420), inline 0x8x blocks) and
// literal strcodes / proc references that name an existing proc (callbacks such as -p #proc). A
// strict walk fails closed: an unknown token, a missing proc or the depth / step cap sets
// `unparsed` and stops it; a lenient walk (the exit test, as before) skips what it cannot read.
struct GclArg { uint8_t kind = 0; uint32_t v = 0; const unsigned char* s = nullptr; };
enum { GA_OTHER = 0, GA_INT, GA_STR, GA_VAR, GA_OPT, GA_LOCAL, GA_ARGREF, GA_TEXT };
constexpr int kGclMaxArgs = 32;
struct GclWalker {
    bool strict = false, follow_literals = false, descend_expr = false;
    int steps = 0, max_steps = 20000;
    const char* unparsed = nullptr;
    bool stop = false;
    bool missed = false;   // a proc call not walked (depth, missing proc), lenient walks included
    std::vector<std::pair<const unsigned char*, int>> seen;   // bodies walked, with the depth they had left
    virtual ~GclWalker() = default;
    virtual void on_cmd(uint32_t, const GclArg*, int) {}
    virtual void on_call(uint32_t, const GclArg*, int) {}
    virtual void on_assign(const GclArg&) {}
    void bad(const char* why) { if (!unparsed) unparsed = why; if (strict) stop = true; }
    // a 0x8x statement with its header (a proc body, a referenced block)
    void body(const unsigned char* b, int depth) {
        if (stop) return;
        if (!b || readable_span(const_cast<unsigned char*>(b), 4) < 4 || (b[0] & 0xF0) != 0x80) { bad("block"); return; }
        for (auto& s : seen) if (s.first == b && s.second >= depth) return;
        seen.emplace_back(b, depth);
        uint32_t ln; const unsigned char* q = gcl_hdr(b, &ln);
        if (ln > 0x40000 || readable_span(const_cast<unsigned char*>(q), ln) < ln) { bad("block length"); return; }
        block(q, q + ln, depth);
    }
    void call(uint32_t id, int depth) {
        if (depth <= 0) { missed = true; if (strict) bad("depth"); return; }
        const unsigned char* b = gcl_proc_body(id);
        if (!b) { missed = true; if (strict) bad("missing proc"); return; }
        body(b, depth - 1);
    }
    // one value; returns the next one (nullptr: the end of the arguments, or unreadable)
    const unsigned char* arg(const unsigned char* p, const unsigned char* end, int depth, bool follow, GclArg* out) {
        *out = GclArg{};
        if (p >= end) return nullptr;
        unsigned b = p[0], hi = b & 0xF0;
        auto need = [&](size_t n) { if (p + n > end) { bad("truncated value"); return false; } return true; };
        if ((b & 0xC0) == 0xC0) { out->kind = GA_INT; out->v = (b & 0x3F) - 1; return p + 1; }
        if (hi == 0) {
            switch (b) {
            case 0: return nullptr;
            case 1: if (!need(3)) return nullptr; out->kind = GA_INT; out->v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(p[1] | (p[2] << 8)))); return p + 3;
            case 2: case 3: case 4: if (!need(2)) return nullptr; out->kind = GA_INT; out->v = p[1]; return p + 2;
            case 6: case 8: {
                if (!need(4)) return nullptr;
                out->kind = GA_STR; out->v = p[1] | (p[2] << 8) | (p[3] << 16);
                if (follow && follow_literals && gcl_proc_body(out->v)) call(out->v, depth);
                return p + 4;
            }
            case 7: if (!need(2) || !need(2 + p[1])) return nullptr; out->kind = GA_TEXT; out->v = p[1]; out->s = p + 2; return p + 2 + p[1];
            case 9: case 0xA: case 0xD: if (!need(5)) return nullptr; out->kind = GA_INT; std::memcpy(&out->v, p + 1, 4); return p + 5;
            case 0xE: {
                if (!need(3)) return nullptr;
                if (follow && follow_literals) {
                    if (depth <= 0) bad("depth");
                    else if (const unsigned char* r = gcl_proc_ref(p[1] | (p[2] << 8))) body(r, depth - 1);
                    else bad("proc reference");
                }
                return p + 3;
            }
            default: bad("value type"); return nullptr;
            }
        }
        if (hi == 0x10 || hi == 0x20) {
            if (!need(4)) return nullptr;
            out->kind = GA_VAR; out->v = (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            const unsigned char* q = p + 4;
            if (hi == 0x20) for (int k = 0; k < 2 && q; ++k) { GclArg ix; q = arg(q, end, depth, false, &ix); if (!q) { bad("variable index"); return nullptr; } }
            return q;
        }
        uint32_t ln;
        if (hi == 0x30) {
            const unsigned char* q = gcl_hdr(p, &ln);
            if (q + ln > end) { bad("expression length"); return nullptr; }
            if (descend_expr) expr(q, q + ln, depth);
            return q + ln;
        }
        if (hi == 0x40) { if ((b & 0xF) == 0xF && !need(2)) return nullptr; out->kind = GA_ARGREF; out->v = (b & 0xF) == 0xF ? p[1] : (b & 0xF); return p + ((b & 0xF) == 0xF ? 2 : 1); }
        if (hi == 0x50) { const unsigned char* q = gcl_hdr(p, &ln); if (q + 1 > end) { bad("option"); return nullptr; } out->kind = GA_OPT; out->v = q[0]; return q + 1; }   // an option letter; its values follow inline
        if (hi == 0x80) {
            const unsigned char* q = gcl_hdr(p, &ln);
            if (q + ln > end) { bad("block length"); return nullptr; }
            block(q, q + ln, depth);
            return q + ln;
        }
        if (hi == 0x90) { out->kind = GA_LOCAL; out->v = b & 0xF; return p + 1; }
        bad("token"); return nullptr;
    }
    void expr(const unsigned char* p, const unsigned char* end, int depth) {
        GclArg st[64]; int sp = 0;
        while (p < end && !stop) {
            if (++steps > max_steps) { bad("step cap"); stop = true; return; }
            unsigned b = p[0];
            if (b == 0xA0) return;
            if ((b & 0xE0) == 0xA0) {
                GclArg y = sp ? st[--sp] : GclArg{}, x = sp ? st[--sp] : GclArg{};
                (void)y;
                if (b == 0xB6) on_assign(x);
                if (sp < 64) st[sp++] = GclArg{};
                ++p; continue;
            }
            GclArg v; const unsigned char* q = arg(p, end, depth, false, &v);
            if (!q) { bad("expression token"); return; }
            if (sp < 64) st[sp++] = v;
            p = q;
        }
    }
    void block(const unsigned char* p, const unsigned char* end, int depth) {
        while (p < end && !stop) {
            if (++steps > max_steps) { bad("step cap"); stop = true; return; }
            unsigned b = p[0], hi = b & 0xF0;
            if (hi == 0) return;
            uint32_t ln; const unsigned char* q = gcl_hdr(p, &ln);
            const unsigned char* nxt = q + ln;
            if (nxt <= p || nxt > end) { bad("statement length"); return; }
            if (hi == 0x60 || hi == 0x70) {
                if (q + 3 > nxt) { bad("statement"); return; }
                uint32_t h = q[0] | (q[1] << 8) | (q[2] << 16); q += 3;
                if (hi == 0x60) { if (q >= nxt) { bad("args header"); return; } q += (q[0] & 0x80) ? 2 : 1; }   // the args-length header, read by 0xA76C0
                else call(h, depth);
                // literal names are not followed where they name a chara or an actor (chara <hash> <name>,
                // chara-call <hash>, mesg <name>): those spaces share hashes with proc ids
                int skip = hi == 0x70 ? 0 : h == 0x6592A7 ? 2 : (h == 0x082BC9 || h == 0x3822C7) ? 1 : 0;
                GclArg a[kGclMaxArgs]; int n = 0;
                while (q && q < nxt && !stop) {
                    GclArg v; q = arg(q, nxt, depth, n >= skip, &v);
                    if (!q) break;
                    if (n < kGclMaxArgs) a[n] = v;
                    ++n;
                }
                if (stop) return;
                if (hi == 0x60) on_cmd(h, a, std::min(n, kGclMaxArgs)); else on_call(h, a, std::min(n, kGclMaxArgs));
            } else if (hi == 0x30) {
                if (descend_expr) expr(q, nxt, depth);
            } else { bad("statement type"); return; }
            p = nxt;
        }
    }
    // a trap's script: trap+0x10 bit 2: +0x18 is a proc id, else a block pointer
    void trap_script(const unsigned char* t, int depth) {
        if (t[0x10] & 2) { call(*reinterpret_cast<const uint32_t*>(t + 0x18), depth + 1); return; }
        auto* b = *reinterpret_cast<unsigned char* const*>(t + 0x18);
        if (!b || readable_span(b, 4) < 4) { bad("trap script"); return; }
        if ((b[0] & 0xF0) == 0x80) body(b, depth);
        else { size_t n = readable_span(b, 0x4000); block(b, b + n, depth); }
    }
};
// GM_GetCharaID's own lookup (stage and resident tables; not MGSHDFix's, which knows every stage)
extern SafetyHookInline g_charaid_hook;
void* chara_fn(uint32_t h) { return g_charaid_hook ? g_charaid_hook.call<void*>(h) : nullptr; }
const char* team_deny_fn(void* f);
// Team markers among chara / chara-call handlers (the trap acts for the whole team)
bool team_strong_mark(void* f, const GclArg* a, int n, const char** what) {
    auto has_opt = [&](char c) { for (int k = 0; k < n; ++k) if (a[k].kind == GA_OPT && a[k].v == static_cast<uint32_t>(c)) return true; return false; };
    auto is = [&](uint32_t rva) { return f == g_base + rva; };
    if (is(0x1C7820)) { if (has_opt('c')) { *what = "forced codec"; return true; } return false; }   // 4A243A: -o / -r are neutral
    if (is(0x06F3C0)) { if (has_opt('r')) { *what = "pad lock"; return true; } return false; }       // 6A725A
    if (is(0x06B050)) { *what = "commit"; return true; }             // 5B316E
    if (is(0x54FAC0)) { *what = "scene controller"; return true; }   // 5C0BAE
    if (is(0x5C4A60)) { *what = "skip watcher"; return true; }       // 8E298D
    if (is(0x06B850)) { *what = "script camera"; return true; }      // 061ADE
    if (is(0x06AAB0)) { *what = "event mode"; return true; }         // 635875
    if (is(0x2BF8D0)) { *what = "fade"; return true; }
    if (is(0x3D8190)) { *what = "letterbox"; return true; }
    return false;
}
// Doorway-wall and letterbox actor names of the loaded script: `chara <ctor> <name>` in any proc
// with the wall ctors 0x547C50 / 0x547BC0 or the letterbox 0x3D8190, also when the name is a proc
// argument (`chara #F91B9F arg1`, w12b proc 4600F1) and a proc call passes it as a literal.
// Also (selftrap) the names of cosmetic followers: `chara <ctor 0x0C9820> <name>` (#2A9DD5, the light
// that follows the player in w31a); a self-effect trap's messages to them are dropped for P2.
struct GclNameMaps { uintptr_t img[3] = {}; std::vector<uint32_t> wall, lbox, cosm; };
GclNameMaps g_gcl_names;
struct NameScan : GclWalker {
    int pass = 0; uint32_t cur = 0;
    std::vector<std::pair<uint32_t, int>> wall_args, lbox_args;   // (proc, argument number) holding a name
    void on_cmd(uint32_t h, const GclArg* a, int n) override {
        if (pass != 0 || h != 0x6592A7 || n < 2 || (a[0].kind != GA_STR && a[0].kind != GA_INT)) return;
        void* f = chara_fn(a[0].v & 0xFFFFFF);
        bool wall = f == g_base + 0x547C50 || f == g_base + 0x547BC0, lbox = f == g_base + 0x3D8190;
        if (f == g_base + 0x0C9820 && (a[1].kind == GA_STR || a[1].kind == GA_INT)) g_gcl_names.cosm.push_back(a[1].v & 0xFFFFFF);
        if (!wall && !lbox) return;
        if (a[1].kind == GA_STR || a[1].kind == GA_INT) (wall ? g_gcl_names.wall : g_gcl_names.lbox).push_back(a[1].v & 0xFFFFFF);
        else if (a[1].kind == GA_ARGREF && a[1].v > 0) (wall ? wall_args : lbox_args).emplace_back(cur, static_cast<int>(a[1].v));
    }
    void on_call(uint32_t h, const GclArg* a, int n) override {
        if (pass != 1) return;
        for (int k = 0; k < 2; ++k)
            for (auto& [pid, an] : k ? lbox_args : wall_args)
                if (pid == h && an <= n && (a[an - 1].kind == GA_STR || a[an - 1].kind == GA_INT))
                    (k ? g_gcl_names.lbox : g_gcl_names.wall).push_back(a[an - 1].v & 0xFFFFFF);
    }
};
void gcl_name_maps() {
    uintptr_t img[3] = { at<uintptr_t>(0x1674950), static_cast<uintptr_t>(at<uint32_t>(0x1674958)), at<uintptr_t>(0x1674960) };
    if (std::memcmp(img, g_gcl_names.img, sizeof img) == 0) return;
    g_gcl_names = GclNameMaps{}; std::memcpy(g_gcl_names.img, img, sizeof img);
    auto* tbl = at<unsigned char*>(0x1674950); int n = at<int>(0x1674958);
    if (!tbl || n <= 0 || n > 0x10000 || readable_span(tbl, static_cast<size_t>(n) * 8) < static_cast<size_t>(n) * 8) return;
    NameScan ns;
    for (ns.pass = 0; ns.pass < 2; ++ns.pass)
        for (int i = 0; i < n; ++i) {
            ns.cur = *reinterpret_cast<uint32_t*>(tbl + i * 8);
            ns.seen.clear(); ns.steps = 0; ns.stop = false;
            if (const unsigned char* b = gcl_proc_body(ns.cur)) ns.body(b, 0);
        }
    for (auto* v : { &g_gcl_names.wall, &g_gcl_names.lbox, &g_gcl_names.cosm }) { std::sort(v->begin(), v->end()); v->erase(std::unique(v->begin(), v->end()), v->end()); }
    logf("traprelay: script names: %zu doorway walls, %zu letterboxes, %zu cosmetic followers", g_gcl_names.wall.size(), g_gcl_names.lbox.size(), g_gcl_names.cosm.size());
}
bool gcl_wall_name(uint32_t n) { gcl_name_maps(); return std::binary_search(g_gcl_names.wall.begin(), g_gcl_names.wall.end(), n & 0xFFFFFF); }
bool gcl_lbox_name(uint32_t n) { gcl_name_maps(); return std::binary_search(g_gcl_names.lbox.begin(), g_gcl_names.lbox.end(), n & 0xFFFFFF); }
bool gcl_cosm_name(uint32_t n) { gcl_name_maps(); return std::binary_search(g_gcl_names.cosm.begin(), g_gcl_names.cosm.end(), n & 0xFFFFFF); }
// Finds exits (lenient: the exit gate's reach as before) or classifies a trap (strict, full closure).
struct TrapScan : GclWalker {
    uint32_t player = 0;   // the trap's name (R1: P1's lent name)
    bool exit = false; char area[16] = {};
    const char* deny = nullptr; uint32_t deny_h = 0;
    const char* mark = nullptr; uint32_t mark_h = 0;   // a team marker (a handler, restart)
    uint32_t vmark = 0; bool has_vmark = false;         // a write to a shared script variable
    bool move = false, pmesg = false;
    void set_deny(const char* w, uint32_t h) { if (!deny) { deny = w; deny_h = h & 0xFFFFFF; } }
    void set_mark(const char* w, uint32_t h) { if (!mark) { mark = w; mark_h = h & 0xFFFFFF; } }
    void on_cmd(uint32_t h, const GclArg* a, int n) override {
        if (h == 0x8B3DF5 || h == 0x37C884) {   // prefetch / load: an area exit
            exit = true;
            if (n > 0 && a[0].kind == GA_TEXT) for (uint32_t k = 0; k < a[0].v && k < 15 && a[0].s[k]; ++k) area[k] = static_cast<char>(a[0].s[k]);
            stop = true; return;
        }
        if (!strict) return;
        if (h == 0x6BB005) { move = true; set_mark("restart", h); return; }
        if (h == 0x6592A7 || h == 0x082BC9) {   // chara / chara-call
            if (n < 1 || (a[0].kind != GA_STR && a[0].kind != GA_INT)) { set_deny("chara with a computed hash", h); return; }
            void* f = chara_fn(a[0].v & 0xFFFFFF);
            if (!f) return;   // not in the stage: the vanilla command does nothing
            if (const char* d = team_deny_fn(f)) { set_deny(d, a[0].v); return; }
            const char* w = nullptr;
            if (team_strong_mark(f, a, n, &w)) set_mark(w, a[0].v);
            return;
        }
        if (h == 0x3822C7) {   // mesg <name> <word0> ...
            if (n < 1 || (a[0].kind != GA_STR && a[0].kind != GA_INT)) { set_deny("mesg to a computed name", h); return; }
            uint32_t to = a[0].v & 0xFFFFFF;
            if (gcl_wall_name(to)) { set_deny("mesg to a doorway wall", to); return; }
            if (to == player) {
                pmesg = true;
                if (n < 2 || (a[1].kind != GA_STR && a[1].kind != GA_INT)) { set_deny("player mesg with a computed code", to); return; }
                uint32_t c = a[1].v;
                if (c == 2 || c == 4 || c == 5 || c == 0xE || c == 0x10) { set_deny("player mesg (clamp/hang/attach/facing/action)", c); return; }
                if (c == 0xC || c == 0xA || c == 0) move = true;
                return;
            }
            if (gcl_lbox_name(to)) set_mark("letterbox", to);
        }
    }
    void on_assign(const GclArg& x) override {
        if (!strict) return;
        if (x.kind == GA_LOCAL) return;
        if (x.kind != GA_VAR) { bad("assignment"); return; }
        unsigned area_bits = (x.v >> 20) & 0xF, off = x.v & 0xFFFF;
        if (area_bits == 8 && off < 0x200) return;      // the per-player part of the state block (swapped)
        if (area_bits != 8 && area_bits != 1 && off == 0x17A) return;   // $HV+17A: the player's floor / action state (slip, hang)
        if (!has_vmark) { has_vmark = true; vmark = x.v & 0xFFFFFF; }
    }
};
// ---- Self-effect traps (selftrap 1, default on; host's value) ---------------------------------------
// Some player traps act on "the current player" only: w31a's electrified floor (trap 8BC657 on the
// player's name, Shell 2 Core 1F) knocks the player back with a forced action (`mesg <player> 0 6 ..`),
// stores a callback for the action's end (chara-call 0x516670 -p 04E904: [[0x17DF8E0]+0x1C], per player)
// and the callback takes 20 life from [[0x17DF780]+0x8D2] (0x516560 -m 1 -v -20). P2's pass ran only its
// camera command, so P2 was immune (and its camera twin stuck on). A self-effect trap runs in P2's pass
// with P2's globals (self_run): its handlers act on P2, its messages to the lent player name go to P2's
// own control name, its script variables (the write-set, e.g. the latch $L8C1 bit 4 and the timer
// counter $L374) have a copy per player, its timer / effect actors run with P2's globals, and P2's
// callback (0x6A670 from 0x535220, return 0x5353DC) runs the same way. Classified statically (the
// rule below, from the trap's script closure); enabled only for the traps of the allow table, other
// matches are logged as candidates. Everything read is simulation state (script bytes, the stage's
// chara tables, the state block's area name); P2's variable copies are mod state reset at each epoch
// start (ls_epoch_begin) and when P2 is removed (hooked_player_die).
// Rule: trap for the player's name (not 0x14C9); a life anchor (chara-call 0x516560 without -m or with
// -m != 0, also inside a callback); every chara in {camera 0x6C4F0, effect 0x2BB7C0, timer 0x5C4860,
// vibration 0x6F120}; every chara-call in {0x516670, 0x516560, 0x5582E0, 0x6FE20} or a pure player
// query (p2_query_chara); mesg only to the player, to a name a chara of the closure makes, or to a
// cosmetic follower (ctor 0x0C9820); only built-ins otherwise (no load / prefetch); the walk complete.
bool g_selftrap = true;
struct SelfClass { uint64_t trap, key; uint32_t hash, player; std::vector<uint32_t> wr, names; };
std::deque<SelfClass> g_self_cls;            // enabled self-effect traps of this epoch (stable addresses)
const SelfClass* g_p2_self = nullptr;
std::map<uint32_t, uint32_t> g_p2_vars;      // P2's values of the write-set variables, by variable code
struct SelfCb { uint32_t id = 0; const SelfClass* sc = nullptr; };
SelfCb g_p2_self_cb;                         // P2's pending callback stored by a self-effect run
std::map<unsigned char*, const SelfClass*> g_p2_self_helpers;   // actors a self-effect run made (timer, effect)
std::vector<unsigned char> g_self_a0[3];     // the variable areas at the epoch start (P2's first values)
bool g_self_a0_have = false;
uint64_t g_self_runs = 0, g_self_cbs = 0, g_self_helper_runs = 0, g_self_cands = 0, g_cam_blocks = 0, g_sparks_p2 = 0;
int g_self_logs = 0;
struct SelfAllow { uint32_t hash; const char* areas[3]; };
constexpr SelfAllow kSelfAllow[] = {
    {0x8BC657, {"w31a", "a31a", "ta31a"}},   // the electrified floor (Shell 2 Core 1F, air purification room)
};
bool self_chara_ok(void* f) {
    return f == g_base + 0x06C4F0 || f == g_base + 0x2BB7C0 || f == g_base + 0x5C4860 || f == g_base + 0x06F120;
}
bool self_ccall_ok(void* f) {
    return f == g_base + 0x516670 || f == g_base + 0x516560 || f == g_base + 0x5582E0 || f == g_base + 0x06FE20 || p2_query_chara(f);
}
bool self_fn_ok(void* f) { return f && (self_chara_ok(f) || self_ccall_ok(f)); }
// GCL command table (dispatcher 0xA8090): list [0x1674998] of {+0 next, +8 count, +0x10 entries {u32 hash, fn at +8}}
void* gcl_cmd_fn(uint32_t h) {
    auto* node = at<unsigned char*>(0x1674998);
    for (int k = 0; node && k < 64; ++k, node = *reinterpret_cast<unsigned char**>(node)) {
        if (readable_span(node, 0x18) < 0x18) return nullptr;
        int n = *reinterpret_cast<int*>(node + 8);
        auto* e = *reinterpret_cast<unsigned char**>(node + 0x10);
        if (!e || n <= 0 || n > 4096 || readable_span(e, static_cast<size_t>(n) * 16) < static_cast<size_t>(n) * 16) continue;
        for (int i = 0; i < n; ++i)
            if (*reinterpret_cast<uint32_t*>(e + i * 16) == h) return *reinterpret_cast<void**>(e + i * 16 + 8);
    }
    return nullptr;
}
// Script variables by code (writer 0xA6770, jump table 0xA687C on the type nibble (code >> 24) & 0xF):
// 1 u16, 2 / 3 u8, 4 bit ((code >> 16) & 0xF, counted from the byte), 6 / 9 u32, 8 24-bit; area
// (0xA6240) (code >> 20) & 0xF: 8 -> [0x949340], 1 -> 0x1670320, else [0x949330]; + (code & 0xFFFF).
// Raw bytes (a bit variable shares its byte with other flags: only its bit is copied).
struct VarBases { unsigned char* p[3] = {}; size_t n[3] = {}; };
VarBases var_live() {
    VarBases b;
    b.p[0] = at<unsigned char*>(0x949340); b.n[0] = b.p[0] ? readable_span(b.p[0], 0x1598) : 0;
    b.p[1] = g_base + 0x1670320; b.n[1] = 0x200;
    b.p[2] = at<unsigned char*>(0x949330); b.n[2] = b.p[2] ? readable_span(b.p[2], 0x1C00) : 0;
    return b;
}
VarBases var_a0() {
    VarBases b;
    for (int i = 0; i < 3; ++i) { b.p[i] = g_self_a0[i].empty() ? nullptr : g_self_a0[i].data(); b.n[i] = g_self_a0[i].size(); }
    return b;
}
bool var_type_ok(uint32_t c) { unsigned t = (c >> 24) & 0xF; return t == 1 || t == 2 || t == 3 || t == 4 || t == 6 || t == 8 || t == 9; }
// width 1..4 bytes, or 0 for a bit (*bit = its number in the byte)
unsigned char* var_ptr(const VarBases& b, uint32_t c, unsigned* width, unsigned* bit) {
    unsigned t = (c >> 24) & 0xF, a = (c >> 20) & 0xF, off = c & 0xFFFF, w = 0, bt = 0;
    int ai = a == 8 ? 0 : a == 1 ? 1 : 2;
    switch (t) {
    case 1: w = 2; break;
    case 2: case 3: w = 1; break;
    case 4: bt = (c >> 16) & 0xF; off += bt >> 3; bt &= 7; w = 0; break;
    case 6: case 9: w = 4; break;
    case 8: w = 3; break;
    default: return nullptr;
    }
    if (!b.p[ai] || off + (w ? w : 1) > b.n[ai]) return nullptr;
    *width = w; *bit = bt;
    return b.p[ai] + off;
}
bool var_get(const VarBases& b, uint32_t c, uint32_t* v) {
    unsigned w, bt; unsigned char* q = var_ptr(b, c, &w, &bt);
    if (!q) return false;
    if (!w) { *v = (*q >> bt) & 1; return true; }
    *v = 0; std::memcpy(v, q, w); return true;
}
bool var_set(const VarBases& b, uint32_t c, uint32_t v) {
    unsigned w, bt; unsigned char* q = var_ptr(b, c, &w, &bt);
    if (!q) return false;
    if (!w) { *q = static_cast<unsigned char>(v & 1 ? (*q | (1u << bt)) : (*q & ~(1u << bt))); return true; }
    std::memcpy(q, &v, w); return true;
}
// The self-effect rule over a trap's closure (lenient walk; anything not read fails the rule).
struct SelfScan : GclWalker {
    uint32_t player = 0;
    bool anchor = false, cbstore = false;
    const char* fail = nullptr; uint32_t fail_h = 0;
    std::vector<uint32_t> wr, made, to;
    void no(const char* w, uint32_t h) { if (!fail) { fail = w; fail_h = h & 0xFFFFFF; } }
    void on_cmd(uint32_t h, const GclArg* a, int n) override {
        if (h == 0x37C884 || h == 0x8B3DF5) { no("load / prefetch", h); return; }
        if (h == 0x6592A7 || h == 0x082BC9) {   // chara / chara-call
            if (n < 1 || (a[0].kind != GA_STR && a[0].kind != GA_INT)) { no("chara with a computed hash", h); return; }
            uint32_t ch = a[0].v & 0xFFFFFF;
            void* f = chara_fn(ch);
            if (!f) return;   // not in the stage: the vanilla command does nothing
            if (f == g_base + 0x516670) cbstore = true;
            if (h == 0x6592A7) {
                if (!self_chara_ok(f)) { no("chara", ch); return; }
                if (f != g_base + 0x06C4F0 && n >= 2 && (a[1].kind == GA_STR || a[1].kind == GA_INT)) made.push_back(a[1].v & 0xFFFFFF);
                return;
            }
            if (!self_ccall_ok(f)) { no("chara-call", ch); return; }
            if (f == g_base + 0x516560) {   // life: -m absent or non-zero
                int k = -1;
                for (int i = 1; i < n; ++i) if (a[i].kind == GA_OPT && a[i].v == static_cast<uint32_t>('m')) { k = i; break; }
                if (k < 0 || k + 1 >= n || a[k + 1].kind != GA_INT || a[k + 1].v != 0) anchor = true;
            }
            return;
        }
        if (h == 0x3822C7) {   // mesg <name> ...
            if (n < 1 || (a[0].kind != GA_STR && a[0].kind != GA_INT)) { no("mesg to a computed name", h); return; }
            to.push_back(a[0].v & 0xFFFFFF);
            return;
        }
        void* f = gcl_cmd_fn(h);
        if (f && f >= g_base + 0x0A8000 && f < g_base + 0x0A8400) return;   // the interpreter's built-ins (if, return, ...)
        no("command", h);
    }
    void on_assign(const GclArg& x) override {
        if (x.kind == GA_LOCAL) return;
        if (x.kind != GA_VAR) { no("assignment to a computed target", 0); return; }
        if ((x.v >> 28) != 1) { no("array variable write", x.v); return; }
        unsigned area = (x.v >> 20) & 0xF, off = x.v & 0xFFFF;
        if (area == 8 && off < 0x200) return;   // the per-player head of the state block (swapped)
        if (!var_type_ok(x.v)) { no("variable type", x.v); return; }
        if (std::find(wr.begin(), wr.end(), x.v) == wr.end()) wr.push_back(x.v);
    }
};
constexpr int kSelfDepth = 4;   // proc levels (trap -> DF0C01; trap -> -p 65E3BC -> -p 04E904)
enum : uint8_t { TC_KEEP = 0, TC_TEAM = 1, TC_TEAM_MOVE = 2 };
// self: 0 no, 1 matches the self-effect rule (candidate), 2 enabled (allow table); cbstore: the closure
// stores a player callback (0x516670; selftrap phase 0 blocks its camera in P2's sandboxed pass)
struct TrapInfo { uint64_t trap, key; int8_t exit; uint8_t cls; uint8_t logged; char area[16]; char why[64];
                  uint8_t self; bool cbstore; const SelfClass* sc; };
std::vector<TrapInfo> g_trap_info;   // per trap entry, cleared at each epoch start (ls_epoch_begin)
constexpr int kTeamDepth = 12;       // proc levels for the classifier (w13a 624638's scene start is 10 deep)
uint64_t trap_key(const unsigned char* t) {
    return (static_cast<uint64_t>(*reinterpret_cast<const uint32_t*>(t) & 0xFFFFFF) << 40) ^ *reinterpret_cast<const uint64_t*>(t + 0x18) ^ (t[0x10] & 2)
         ^ (static_cast<uint64_t>(*reinterpret_cast<const uint32_t*>(t + 4) & 0xFFFFFF) << 8) ^ (static_cast<uint64_t>(*reinterpret_cast<const uint16_t*>(t + 0x10)) << 32);
}
void current_area(char* out);
// Classifies trap t for selftrap (fills e->self / cbstore / sc; logs enabled traps and candidates).
void self_classify(const unsigned char* t, TrapInfo* e) {
    uint32_t hash = *reinterpret_cast<const uint32_t*>(t) & 0xFFFFFF, name = *reinterpret_cast<const uint32_t*>(t + 4) & 0xFFFFFF;
    SelfScan s; s.follow_literals = true; s.descend_expr = true; s.player = name;
    s.trap_script(t, kSelfDepth);
    e->cbstore = s.cbstore;
    if (name == 0x14C9) return;   // an "any actor" trap
    char why[96] = {};
    if (s.unparsed) std::snprintf(why, sizeof why, "unparsed: %s", s.unparsed);
    else if (s.missed) std::snprintf(why, sizeof why, "a proc not walked (depth %d or missing)", kSelfDepth);
    else if (s.fail) std::snprintf(why, sizeof why, "%s %06X", s.fail, s.fail_h);
    else if (!s.anchor) std::snprintf(why, sizeof why, "no life anchor");
    else for (uint32_t m : s.to)
        if (m != name && std::find(s.made.begin(), s.made.end(), m) == s.made.end() && !gcl_cosm_name(m)) { std::snprintf(why, sizeof why, "mesg to %06X", m); break; }
    char area[16]; current_area(area);
    bool listed = false;
    for (auto& al : kSelfAllow)
        if (al.hash == hash) for (const char* ar : al.areas) if (ar && std::strcmp(area, ar) == 0) listed = true;
    if (why[0]) {
        if (listed) logf("selftrap: trap %06X in %s is in the allow table but fails the rule (%s): not enabled", hash, area, why);
        return;
    }
    char ws[160] = {}; size_t wl = 0;
    for (uint32_t c : s.wr) if (wl + 10 < sizeof ws) wl += std::snprintf(ws + wl, sizeof ws - wl, " %08X", c);
    if (!listed) {
        e->self = 1; ++g_self_cands;
        logf("selftrap: trap %06X (name %06X) in %s matches the self-effect rule: candidate only, not in the allow table (writes:%s)", hash, name, area, ws[0] ? ws : " none");
        return;
    }
    uint64_t key = trap_key(t);
    const SelfClass* sc = nullptr;
    for (auto& c : g_self_cls) if (c.trap == reinterpret_cast<uint64_t>(t) && c.key == key) sc = &c;
    if (!sc) {
        if (g_self_cls.size() >= 64) { logf("selftrap: trap %06X: too many self-effect traps this epoch: not enabled", hash); return; }
        SelfClass c{reinterpret_cast<uint64_t>(t), key, hash, name, s.wr, s.made};
        std::sort(c.names.begin(), c.names.end()); c.names.erase(std::unique(c.names.begin(), c.names.end()), c.names.end());
        g_self_cls.push_back(std::move(c));
        sc = &g_self_cls.back();
        char ns[96] = {}; size_t nl = 0;
        for (uint32_t m : sc->names) if (nl + 8 < sizeof ns) nl += std::snprintf(ns + nl, sizeof ns - nl, " %06X", m);
        logf("selftrap: trap %06X in %s runs for each player (write-set:%s; its names:%s)", hash, area, ws[0] ? ws : " none", ns[0] ? ns : " none");
    }
    e->self = 2; e->sc = sc;
}
// nullptr: not a readable trap entry. The pointer is valid until the next trap_info call.
TrapInfo* trap_info(uint64_t trap) {
    auto* t = reinterpret_cast<unsigned char*>(trap);
    if (!t || readable_span(t, 0x20) < 0x20) return nullptr;
    uint64_t key = trap_key(t);
    for (auto& c : g_trap_info) if (c.trap == trap && c.key == key) return &c;
    TrapInfo e{trap, key, 0, TC_KEEP, 0, {}, {}};
    uint32_t hash = *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF;
    {   // the exit gate's test, as before: proc calls 3 deep, blocks in arguments, no expressions
        TrapScan x; x.player = *reinterpret_cast<uint32_t*>(t + 4) & 0xFFFFFF;
        x.trap_script(t, 3);
        e.exit = x.exit ? 1 : 0; std::memcpy(e.area, x.area, 16);
    }
    {   // the team class (R2..R6; R1, the trap's name, is checked per event)
        TrapScan s; s.strict = true; s.follow_literals = true; s.descend_expr = true;
        s.player = *reinterpret_cast<uint32_t*>(t + 4) & 0xFFFFFF;
        s.trap_script(t, kTeamDepth);
        if (s.exit) std::snprintf(e.why, sizeof e.why, "area exit%s%s", s.area[0] ? " to " : "", s.area);
        else if (t[0x10] & 1) std::snprintf(e.why, sizeof e.why, "zone camera (-c)");
        else if (*reinterpret_cast<uint16_t*>(t + 0x12) & 4) std::snprintf(e.why, sizeof e.why, "button condition (-b/-k)");
        else if (s.unparsed) std::snprintf(e.why, sizeof e.why, "unparsed: %s", s.unparsed);
        else if (s.deny) std::snprintf(e.why, sizeof e.why, "%s %06X", s.deny, s.deny_h);
        else if (s.pmesg && !s.mark) std::snprintf(e.why, sizeof e.why, "player mesg without a team marker");
        else if (!s.mark && !s.has_vmark) std::snprintf(e.why, sizeof e.why, "no team marker");
        else {
            e.cls = s.move ? TC_TEAM_MOVE : TC_TEAM;
            if (s.mark) std::snprintf(e.why, sizeof e.why, "%s %06X%s", s.mark, s.mark_h, s.move ? ", moves the player" : "");
            else std::snprintf(e.why, sizeof e.why, "story variable %06X%s", s.vmark, s.move ? ", moves the player" : "");
        }
    }
    self_classify(t, &e);   // selftrap
    if (e.self == 2) { e.cls = TC_KEEP; std::snprintf(e.why, sizeof e.why, "self-effect trap (selftrap)"); }   // never the team's
    if (g_trap_info.size() >= 512) g_trap_info.clear();
    g_trap_info.push_back(e);
    if (e.exit) logf("exitgate: trap %06X is an area exit (to %s)", hash, e.area[0] ? e.area : "?");
    return &g_trap_info.back();
}
// 1 exit, 0 not, cached per trap entry (the key also holds the trap's hash and script reference: the
// trap table is reused by the next area)
int trap_exit(uint64_t trap, char* area_out) {
    TrapInfo* i = trap_info(trap);
    if (!i) return 0;
    if (area_out) std::memcpy(area_out, i->area, 16);
    return i->exit;
}
bool trap_for(uint64_t trap, uint32_t name) { return (*reinterpret_cast<uint32_t*>(trap + 4) & 0xFFFFFF) == (name & 0xFFFFFF); }
uint8_t trap_cls(uint64_t trap) { TrapInfo* i = trap_info(trap); return i ? i->cls : static_cast<uint8_t>(TC_KEEP); }
bool zone_has(unsigned char* zs, uint64_t trap) {
    if (!zs) return false;
    unsigned n = *reinterpret_cast<uint16_t*>(zs + 0x1E);
    auto* a = reinterpret_cast<uint64_t*>(zs + 0x50);
    for (unsigned i = 0; i < n && i < 32; ++i) if (a[i] == trap) return true;
    return false;
}
bool p2_dying();
// camtwin: P2's zone state holds player traps only while P1's name is lent to it
bool exit_gate_live() { return g_exit_gate && g_cam_twin && g_ls_active && g_p2 && !p2_dying(); }
bool gameover_running();
bool team_relay_live() { return g_trap_relay_on && g_cam_twin && g_ls_active && g_p2 && !p2_dying(); }
bool relay_move_wait() { return g_trap_relay_on && g_relay_move == "wait"; }
// An exit, or (relaymove wait) a scripted scene for the player's name: both players must be inside.
int trap_gated(uint64_t trap, char* area, uint32_t p1_name) {
    if (trap_exit(trap, area)) return 1;
    return relay_move_wait() && trap_for(trap, p1_name) && trap_cls(trap) == TC_TEAM_MOVE ? 1 : 0;
}
// ---- the team's presence ledger ----
constexpr uint32_t kEvEnter = 0x670D6B, kEvStay = 0x54A56B, kEvLeave = 0x61D56B;
bool mask_has(uint32_t mask, uint32_t ev) {
    mask &= 0xFFFFFF;
    if (mask == 0x1516) return true;                                   // '*': every event
    if (mask == 0x14C9) return ev == kEvEnter || ev == kEvLeave;       // '?': enter and leave
    return mask == ev;
}
const char* ev_name(uint32_t ev) { return ev == kEvEnter ? "enter" : ev == kEvStay ? "stay" : ev == kEvLeave ? "leave" : "event"; }
uint8_t ev_bit(uint32_t ev) { return ev == kEvEnter ? 1 : ev == kEvStay ? 2 : ev == kEvLeave ? 4 : 0; }
struct TeamEnt { uint64_t trap, key, arg; bool open; };
std::vector<TeamEnt> g_team;
TeamEnt* team_find(uint64_t trap) {
    auto* t = reinterpret_cast<unsigned char*>(trap);
    if (!t || readable_span(t, 0x20) < 0x20) return nullptr;
    uint64_t key = trap_key(t);
    for (auto& e : g_team) if (e.trap == trap && e.key == key) return &e;
    return nullptr;
}
void team_open(uint64_t trap, uint64_t arg) {
    if (TeamEnt* e = team_find(trap)) { e->open = true; e->arg = arg; return; }
    g_team.push_back({trap, trap_key(reinterpret_cast<unsigned char*>(trap)), arg, true});
}
size_t team_open_count() { size_t n = 0; for (auto& e : g_team) n += e.open; return n; }
void team_reset() { g_team.clear(); g_trap_relay.clear(); }
void team_log(uint64_t trap, uint8_t bit, const char* fmt, ...) {
    TrapInfo* i = trap_info(trap);
    if (!i || (i->logged & bit)) return;
    i->logged |= bit;
    char b[256]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    logf("%s", b);
}
void team_queue(uint64_t trap, uint64_t zs, uint32_t ev, uint64_t arg) {
    auto* t = reinterpret_cast<unsigned char*>(trap);
    // zs+0x18 is set per zone by the dispatcher before 0xB19B0 (0xB2318 / 0xB23FD / 0xB251C); it is
    // this trap's zone only now, so it is kept for the relay (the runner passes it as arg1, 0xB1909)
    g_trap_relay.push_back({trap, trap_key(t), static_cast<uint64_t>(ev), arg, *reinterpret_cast<uint32_t*>(zs + 0x18)});
}
// P2's pass ran trap `trap` for P2 (zone state zs = g_p2 + 0x180, P1's lent name at +0x10)
void team_p2_event(uint64_t trap, uint64_t zs, uint32_t ev, uint64_t arg) {
    if (!team_relay_live() || gameover_running() || !g_p1w_cache || !trap_for(trap, *reinterpret_cast<uint32_t*>(zs + 0x10))) return;
    TrapInfo* i = trap_info(trap);
    if (!i) return;
    if (i->self == 2) return;   // a self-effect trap acts on the player who sets it off (selftrap), never as the team
    uint32_t hash = *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF;
    if (i->cls == TC_KEEP) {
        if (!(i->logged & 0x80)) { ++g_team_kept; team_log(trap, 0x80, "trap kept: %06X (P2's %s) [%s]", hash, ev_name(ev), i->why); }
        return;
    }
    if (i->cls == TC_TEAM_MOVE && relay_move_wait()) return;   // the exit gate holds it until both players are inside
    if (zone_has(g_p1w_cache + 0x180, trap)) return;            // P1 is inside: the team is in, P1's own events run
    uint32_t mask = *reinterpret_cast<uint32_t*>(trap + 8);
    TeamEnt* e = team_find(trap);
    if (ev == kEvEnter) {
        if (e && e->open) return;                                // still open from an earlier presence
        team_queue(trap, zs, ev, arg); team_open(trap, arg);
    } else if (ev == kEvLeave) {
        if (!e || !e->open) return;
        team_queue(trap, zs, ev, arg); e->open = false;
    } else if (ev == kEvStay) {
        if (mask_has(mask, kEvEnter) && !(e && e->open)) return;  // its enter was not the team's
        team_queue(trap, zs, ev, arg);
    }
}
// P1's own event for trap `trap` (P1's zone state): true = skip it (the team's presence already holds)
bool team_p1_event(uint64_t trap, uint32_t ev, uint64_t arg, unsigned char* p1w) {
    if (!g_trap_relay_on || !g_ls_active || !trap_for(trap, *reinterpret_cast<uint32_t*>(p1w + 0x190))) return false;
    uint32_t hash = *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF;
    if (ev == kEvEnter) {
        // P2 was removed inside (p2_team_release) and P1 enters before that leave ran (it runs after
        // P1's update): the same presence goes on, so the queued leave and P1's enter are both dropped
        auto* t = reinterpret_cast<unsigned char*>(trap);
        uint64_t key = trap_key(t);
        for (size_t k = 0; k < g_trap_relay.size(); ++k) {
            auto& r = g_trap_relay[k];
            if (r.trap != trap || r.key != key || static_cast<uint32_t>(r.ev & 0xFFFFFF) != kEvLeave) continue;
            g_trap_relay.erase(g_trap_relay.begin() + static_cast<std::ptrdiff_t>(k));
            ++g_team_skips;
            team_log(trap, 0x08, "trap relay: %06X P1's enter takes over player 2's presence (queued leave dropped, tick %u)", hash, g_ls_T);
            return true;
        }
        TeamEnt* e = team_find(trap);
        if (!e || !e->open) return false;
        ++g_team_skips;
        team_log(trap, 0x08, "trap relay: %06X P1's enter skipped (the team is in already, tick %u)", hash, g_ls_T);
        return true;
    }
    if (ev == kEvLeave) {
        if (team_relay_live() && zone_has(g_p2 + 0x180, trap)) {
            TrapInfo* ti = trap_info(trap);
            uint8_t cls = trap_cls(trap);
            if (!(ti && ti->self == 2) && cls != TC_KEEP && !(cls == TC_TEAM_MOVE && relay_move_wait())) {   // self-effect / kept: P1's own
                team_open(trap, arg); ++g_team_skips;
                team_log(trap, 0x10, "trap relay: %06X P1's leave skipped (player 2 is still inside, tick %u)", hash, g_ls_T);
                return true;
            }
        }
        // P1's own leave runs (also while P2 is dying inside): the team's presence ends here, so
        // p2_team_release queues no second leave and P2's next enter is relayed again
        if (TeamEnt* e = team_find(trap)) e->open = false;
    }
    return false;
}
// P2 is removed (area change, scene hold, model switch, death): the leaves of the traps the team
// was in through P2 only are queued (run after P1's next update, not inside the die path).
void p2_team_release() {
    auto* p1w = at<unsigned char*>(kPlayerWorkRva);
    for (auto& e : g_team) {
        if (!e.open) continue;
        auto* t = reinterpret_cast<unsigned char*>(e.trap);
        if (readable_span(t, 0x20) < 0x20 || trap_key(t) != e.key) continue;
        if (!mask_has(*reinterpret_cast<uint32_t*>(t + 8), kEvLeave) || (p1w && zone_has(p1w + 0x180, e.trap))) continue;
        g_trap_relay.push_back({e.trap, e.key, static_cast<uint64_t>(kEvLeave), e.arg});
        e.open = false;
        logf("trap relay: %06X: player 2 removed inside: its leave is queued (tick %u)", *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF, g_ls_T);
    }
}
bool scene_active();
extern int g_p1_free_ticks;
// once per tick after P1's update: entries neither player holds any more are released
void team_release_tick(unsigned char* p1w) {
    bool calm = g_p1_free_ticks >= 20 && !scene_active();
    for (size_t k = 0; k < g_team.size();) {
        auto& e = g_team[k];
        auto* t = reinterpret_cast<unsigned char*>(e.trap);
        bool stale = readable_span(t, 0x20) < 0x20 || trap_key(t) != e.key;
        bool inside = !stale && ((p1w && zone_has(p1w + 0x180, e.trap)) || (g_p2 && zone_has(g_p2 + 0x180, e.trap)));
        if (stale || !e.open || (!inside && calm)) {
            if (!stale && e.open) logf("trap relay: %06X released at tick %u", *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF, g_ls_T);
            g_team.erase(g_team.begin() + static_cast<std::ptrdiff_t>(k));
        } else ++k;
    }
}
// TEAM_MOVE (relaymove place): a scripted scene walks / poses "the player" from where P1 stands; P1
// is first put on P2's spot when farther than 1500 (position work+0x60 and the init's copies
// +0x620 / +0x630, as P2's spawn does), so the walk-to starts inside the trigger P2 entered.
// false: not now (the relay is dropped and P1's own entry into the trap runs it later). P1 is moved
// only when it has been free for 20 ticks (no scripted walk, pad lock, load), is not dying and is not
// waiting at an exit. Zone position: the control routine (0x735F0..0x73664) tests traps at
// work+0x60 + [work+0x150] when +0x150 is set and +0x158 is clear (an offset vector, seen live as
// (0, -1.6, 0) for a standing player); P1 is placed so that its zone position equals P2's.
const float* zone_off(const unsigned char* w) {
    auto* o = *reinterpret_cast<float* const*>(w + 0x150);
    return (o && !*reinterpret_cast<const uint64_t*>(w + 0x158) && readable_span(reinterpret_cast<unsigned char*>(o), 12) >= 12) ? o : nullptr;
}
// Teleport a player (ls.place, TEAM_MOVE relay): position work+0x60 and the init's copies +0x620 /
// +0x630 (as P2's spawn writes them), plus what the spawn's 0x738C0 call (0x52F22B) recomputes from
// the absolute position: the collision map bits control+0xC4 (work+0x124), the area code +0xCC
// (+0x12C) and the map id +0xC0 / +0xC8 (+0x120 / +0x128, via 0x6D650). Without them the floor and
// wall queries (0x72710 / 0xB8C80) search only the old map and its neighbours (0x16883A0): a spot in
// another map has no floor and the player falls forever (w14a, P1: map 0 area 42 -> map 1 area 4).
// The map changes otherwise only through link crossings (0xB3ED0 with the link area +0xF8 =
// work+0x158, cleared here; a teleport crosses none). y: the control update rebuilds it as
// control+0x38 + control+0x3C (0x73244, 0x727D9) while +0x38 is not the -32767 sentinel, so +0x3C
// (work+0x9C) is set to y - control+0x38 (work+0x98), or the placed y is lost. 0x738C0 reads only the
// stage's collision data, the map table 0x1540220 and the position (the same on both copies) and
// writes the control object and [0x17B4944] (the current map; put back: every control update and
// the chara command set it again). A spot in no area box of a loaded map (strict 0xB48B0 = 0) is
// still placed (0xB48A0 falls back to the nearest area) and logged: the player may fall there.
// false: collision not loaded, or no map in its loaded mask [0x168839C] (nothing written: with an
// empty mask 0xB48A0 returns map bits 0 and 0x738C0 would leave the player in no map at all).
bool place_player(unsigned char* w, const float p[3]) {
    if (!w || !at<void*>(0x1688390) || !at<uint32_t>(0x168839C)) return false;
    alignas(16) float v[4]; std::memcpy(v, w + 0x60, 16); v[0] = p[0]; v[1] = p[1]; v[2] = p[2];
    std::memcpy(w + 0x60, v, 16); std::memcpy(w + 0x620, v, 16); std::memcpy(w + 0x630, v, 16);
    float base; std::memcpy(&base, w + 0x98, 4);
    float foot = p[1] - base; std::memcpy(w + 0x9C, &foot, 4);
    std::memset(w + 0x158, 0, 8);
    uint32_t area = 0xFF;
    uint32_t strict = reinterpret_cast<uint32_t (*)(uint32_t, const float*, uint32_t*, int)>(g_base + 0xB48B0)(0, v, &area, 0);
    uint32_t cm = at<uint32_t>(0x17B4944);
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x738C0)(w + 0x60);
    at<uint32_t>(0x17B4944) = cm;
    logf("place: %s at %.0f %.0f %.0f: map bits %08X area %08X map id %08X%s", w == g_p2 ? "P2" : "P1", p[0], p[1], p[2],
         *reinterpret_cast<uint32_t*>(w + 0x124), *reinterpret_cast<uint32_t*>(w + 0x12C), *reinterpret_cast<uint32_t*>(w + 0x120),
         strict ? "" : " (in no area box: nearest area used)");
    return true;
}
bool team_move_place(unsigned char* p1w, uint32_t hash) {
    if (!g_p2 || p2_dying() || !p1w) return true;
    float a[3], b[3]; std::memcpy(a, p1w + 0x60, 12); std::memcpy(b, g_p2 + 0x60, 12);
    const float *oa = zone_off(p1w), *ob = zone_off(g_p2);
    // the offsets are small for a standing player (P1's: (0, -1.6, 0)); P2's +0x150 was seen pointing at
    // something else (an offset of about 4700 in y put P1 in the air), so only small ones are used
    auto small = [](const float* o) { return o && std::fabs(o[0]) < 100.0f && std::fabs(o[1]) < 100.0f && std::fabs(o[2]) < 100.0f; };
    if (!small(ob)) ob = nullptr;
    if (!small(oa)) oa = nullptr;
    for (int k = 0; k < 3; ++k) b[k] += (ob ? ob[k] : 0.0f) - (oa ? oa[k] : 0.0f);   // P2's zone position, in P1's frame
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    if (g_p1_free_ticks < 20 || (at<uint64_t>(0x1552098) & 0x8000) || p1_at_exit()) {
        logf("trap relay: %06X moves the player: P1 is not free (busy, dying or at a door; tick %u): not relayed, P1's own entry runs it", hash, g_ls_T);
        return false;
    }
    if (dx * dx + dy * dy + dz * dz <= 1500.0f * 1500.0f) return true;
    place_player(p1w, b);
    logf("trap relay: %06X moves the player: P1 placed on P2's spot %.0f %.0f %.0f (was %.0f %.0f %.0f, tick %u)", hash, b[0], b[1], b[2], a[0], a[1], a[2], g_ls_T);
    return true;
}
// Runs the queued team events as P1, right after P2's update and after P1's update (leaves queued
// when P2 was removed). Zone state: P2's position pointer (+0), or P1's when P2 is gone, P1's name at
// +0x10 and the triggering zone's hash at +0x18; the runner reads only those three fields (0x0B18F0).
void trap_relay_run(unsigned char* p1w) {
    if (g_trap_relay.empty()) return;
    auto q = std::move(g_trap_relay); g_trap_relay.clear();
    if (!p1w) return;
    // a game over (or P1 dying): nothing runs as P1 (the game-over actor owns the screen; the epoch
    // restart after CONTINUE clears the ledger). Here, outside P2's swap, 0x1552098 is P1's status.
    if (gameover_running() || (at<uint64_t>(0x1552098) & 0x8000)) { g_team_dropped += q.size(); return; }
    for (auto& r : q) {
        auto* t = reinterpret_cast<unsigned char*>(r.trap);
        if (readable_span(t, 0x20) < 0x20 || trap_key(t) != r.key) { ++g_team_dropped; continue; }   // the trap table changed
        uint32_t hash = *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF, ev = static_cast<uint32_t>(r.ev & 0xFFFFFF);
        TrapInfo* i = trap_info(r.trap);
        if (!i) continue;
        uint8_t cls = i->cls;
        team_log(r.trap, ev_bit(ev), "trap relay: %06X %s as P1 [%s] (tick %u)", hash, ev_name(ev), i->why, g_ls_T);
        if (cls == TC_TEAM_MOVE && ev == kEvEnter && g_relay_move != "wait" && !team_move_place(p1w, hash)) {
            if (TeamEnt* e = team_find(r.trap)) e->open = false;
            ++g_team_dropped; continue;
        }
        alignas(16) unsigned char fz[0x60] = {};
        bool p2 = g_p2 && !p2_dying();
        std::memcpy(fz, p2 ? g_p2 + 0x180 : p1w + 0x180, 0x20);
        *reinterpret_cast<uint16_t*>(fz + 0x1E) = 0;
        // +0x18 (arg1): the zone that matched when the event was queued; leaves queued when P2 was
        // removed use the trap's own hash (0xB19B0 matches 24 bits, 32 when the trap's high byte is set)
        *reinterpret_cast<uint32_t*>(fz + 0x18) = r.zone ? r.zone : *reinterpret_cast<uint32_t*>(t);
        *reinterpret_cast<uint32_t*>(fz + 0x10) = *reinterpret_cast<uint32_t*>(p1w + 0x190);
        ++g_team_relays;
        g_trap_relaying = true;
        g_traprun_hook.call<void>(r.trap, reinterpret_cast<uint64_t>(fz), r.ev, r.arg);
        g_trap_relaying = false;
    }
}
// P1's update just ran (the main lockstep path): a waiting exit runs once P2 is in its trap too.
void exit_gate_after_p1(unsigned char* p1w) {
    g_exit_p2_waiting = false;
    if (!p1w) return;
    team_release_tick(p1w);
    trap_relay_run(p1w);
    if (exit_gate_live()) {   // hint: P2 waits in an exit P1 is not in
        auto* zs2 = g_p2 + 0x180; unsigned n = *reinterpret_cast<uint16_t*>(zs2 + 0x1E);
        uint32_t p1_name = *reinterpret_cast<uint32_t*>(p1w + 0x190);
        for (unsigned i = 0; i < n && i < 32; ++i) {
            uint64_t t = reinterpret_cast<uint64_t*>(zs2 + 0x50)[i];
            if (!zone_has(p1w + 0x180, t) && trap_gated(t, nullptr, p1_name)) { g_exit_p2_waiting = true; break; }
        }
    }
    if (!g_exit_pend.on) return;
    auto pend = g_exit_pend;
    if (!zone_has(p1w + 0x180, pend.trap)) { g_exit_pend.on = false; logf("exitgate: P1 left the exit %06X: not taken", pend.hash); return; }
    if (exit_gate_live() && !zone_has(g_p2 + 0x180, pend.trap)) return;
    g_exit_pend.on = false; ++g_exit_runs;
    logf("exitgate: exit %06X to %s runs at tick %u (%s)", pend.hash, pend.area[0] ? pend.area : "?", g_ls_T, exit_gate_live() ? "both players at the door" : "player 2 is gone");
    g_traprun_hook.call<void>(pend.trap, reinterpret_cast<uint64_t>(p1w + 0x180), static_cast<uint64_t>(0x670D6B), pend.arg);
}
const char* exit_notice_text() {
    if (!g_session || !g_ls_active) return nullptr;
    bool host = g_ls_role != 2;
    if (p1_at_exit()) return host ? "WAITING FOR PLAYER 2 AT THE DOOR" : "PLAYER 1 IS WAITING AT THE DOOR";
    if (g_exit_p2_waiting) return host ? "PLAYER 2 IS WAITING AT THE DOOR" : "WAITING FOR PLAYER 1 AT THE DOOR";
    return nullptr;
}
// ---- Door brake (doorbrake 1, default on; host's value) ---------------------------------------------
// While the exit gate holds P1's exit (the held script was the only thing that stopped the player:
// w12a proc 14C221 pad-locks, walks the player through the door with mesg code 0xC and fades), P1
// still has control and could walk on through the open doorway into the area that is not loaded. P2's
// pass runs no commands, so P2 could always walk through an exit P1 is not at. The brake keeps such a
// waiting player inside a small circle around its last position outside the trap: it can back out
// (which drops P1's pending exit, exit_gate_after_p1) or step sideways, but not go deeper.
// Where: the collide mid hook at 0x521593 (the player update's call to its control routine 0x0730D0).
// That routine adds the step (control +0x10 / +0x18 = work+0x70 / +0x78) to the position at 0x73284..
// 0x7329B, then runs the wall check (0xB8C80 at 0x732D9) and the zone test (0x735F0..0x73664), so a
// shortened step still goes through the wall check and the zone lists agree with the clamped position.
// At the hook the zone list (work+0x180: count u16 +0x1E, list +0x50) is still last tick's.
// Who is braked: P1 while its enter is held (g_exit_pend) or its stay exit was held on the last tick
// (g_exit_stay), it is free (g_p1_free_ticks: no walk-to, pad lock or load, so the walk-in and the
// exit's own scripted walk are never braked) and its zone list still holds that trap. P2 while its
// zone list holds a gated trap (trap_gated, with P1's name) and P1 is not in it or P1 is not free
// (the exit ran: P1 is pad-locked and walked out, P2 must not wander into the void during the fade).
// Anchor: last tick's pre-step position, when it was recorded on the last tick of this epoch and the
// zone list then (the test of the position it stood on) did not hold the trap, so the anchor is
// outside it. Radius max(distance + 30, 120). With no point known outside (placed or spawned inside the
// trap) the player is not braked for that trap until it leaves it, so nobody is ever shut in. The
// clamp only shortens the xz step (the nearest point of the circle), so nobody jumps. Inputs are
// positions, steps, zone lists, the exit gate state, the trap scripts, g_p1_free_ticks (once per tick
// in ls_pre_tick), the tick and the epoch: simulation state, the same on both copies at the same point
// of each player's update.
bool g_door_brake = true;
struct DoorHold { uint64_t trap = 0; uint32_t epoch = 0, hash = 0; float c[2] = {}, r = 0; bool skip = false; };
struct DoorLast { bool have = false; float x = 0, z = 0; uint32_t epoch = 0, tick = 0; unsigned n = 0; uint64_t zone[32] = {}; };
DoorHold g_door_hold[2];
DoorLast g_door_last[2];
uint64_t g_door_holds[2] = {}, g_door_clamps[2] = {};
int g_doorbrake_logs = 0;
void door_reset() { for (int k = 0; k < 2; ++k) { g_door_hold[k] = DoorHold{}; g_door_last[k] = DoorLast{}; } }
// the gated trap player w waits at (0: none); w is P1's work or g_p2
uint64_t door_wait_trap(unsigned char* w, unsigned char* p1w) {
    if (!g_door_brake || !exit_gate_live() || !p1w) return 0;
    if (w == p1w) {
        if (g_p1_free_ticks <= 0) return 0;
        if (g_exit_pend.on && zone_has(p1w + 0x180, g_exit_pend.trap)) return g_exit_pend.trap;
        if (g_exit_stay.trap && g_ls_T <= g_exit_stay.tick + 1 && zone_has(p1w + 0x180, g_exit_stay.trap)) return g_exit_stay.trap;
        return 0;
    }
    auto* zs2 = g_p2 + 0x180; unsigned n = *reinterpret_cast<uint16_t*>(zs2 + 0x1E);
    uint32_t p1_name = *reinterpret_cast<uint32_t*>(p1w + 0x190);
    for (unsigned i = 0; i < n && i < 32; ++i) {
        uint64_t t = reinterpret_cast<uint64_t*>(zs2 + 0x50)[i];
        if (trap_gated(t, nullptr, p1_name) && (!zone_has(p1w + 0x180, t) || g_p1_free_ticks <= 0)) return t;
    }
    return 0;
}
void door_brake(unsigned char* w, unsigned char* p1w) {
    int k = w == g_p2 ? 1 : 0;
    auto* zs = w + 0x180;
    auto* p = reinterpret_cast<float*>(w + 0x60);   // position x +0, z +8
    auto* s = reinterpret_cast<float*>(w + 0x70);   // step x +0, z +8 (control +0x10 / +0x18)
    DoorHold& H = g_door_hold[k];
    DoorLast& L = g_door_last[k];
    // a hold lasts while the player is inside its trap (an exit that ran and P1's pad lock keep the anchor)
    if (H.trap && (H.epoch != g_ls_epoch || !zone_has(zs, H.trap))) {
        if (H.epoch == g_ls_epoch && !H.skip && g_doorbrake_logs < 60) { ++g_doorbrake_logs; logf("doorbrake: P%d released: left the exit %06X (tick %u)", k + 1, H.hash, g_ls_T); }
        H = DoorHold{};
    }
    uint64_t t = door_wait_trap(w, p1w);
    if (t && H.trap != t) {
        bool outside = L.have && L.epoch == g_ls_epoch && L.tick + 1 == g_ls_T;
        for (unsigned i = 0; outside && i < L.n; ++i) if (L.zone[i] == t) outside = false;
        uint32_t hash = *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF;
        H = DoorHold{}; H.trap = t; H.epoch = g_ls_epoch; H.hash = hash; H.skip = !outside;
        if (outside) {
            H.c[0] = L.x; H.c[1] = L.z;
            float dx = p[0] - H.c[0], dz = p[2] - H.c[1];
            H.r = std::max(std::sqrt(dx * dx + dz * dz) + 30.0f, 120.0f);
            ++g_door_holds[k];
            if (g_doorbrake_logs < 60) { ++g_doorbrake_logs; logf("doorbrake: P%d held at exit %06X: anchor %.0f %.0f radius %.0f (tick %u)", k + 1, hash, H.c[0], H.c[1], H.r, g_ls_T); }
        } else if (g_doorbrake_logs < 60) { ++g_doorbrake_logs; logf("doorbrake: P%d is inside exit %06X with no point outside it known: not braked there (tick %u)", k + 1, hash, g_ls_T); }
    }
    if (t && H.trap == t && !H.skip) {
        float px = p[0] - H.c[0], pz = p[2] - H.c[1];
        float nx = px + s[0], nz = pz + s[2], d = std::sqrt(nx * nx + nz * nz);
        float rmax = std::max(H.r, std::sqrt(px * px + pz * pz));
        if (d > rmax) { float f = rmax / d; s[0] = nx * f - px; s[2] = nz * f - pz; ++g_door_clamps[k]; }
    }
    // this tick's pre-step position and the zone list of the position it stands on (last tick's test)
    L.have = true; L.x = p[0]; L.z = p[2]; L.epoch = g_ls_epoch; L.tick = g_ls_T;
    L.n = std::min<unsigned>(*reinterpret_cast<uint16_t*>(zs + 0x1E), 32);
    std::memcpy(L.zone, zs + 0x50, L.n * 8);
}
// ---- selftrap: running a self-effect trap for P2 -----------------------------------------------------
bool self_live() { return g_selftrap && g_cam_twin && g_p2 && !p2_dying(); }
// P2's zone check set off trap `trap` (zone state zs, P1's lent name at +0x10): its class, if it runs as a self-effect
const SelfClass* self_for_p2(uint64_t trap, uint64_t zs) {
    if (!self_live() || g_p2_self) return nullptr;
    uint32_t name = *reinterpret_cast<uint32_t*>(trap + 4) & 0xFFFFFF;
    if (name == 0x14C9 || !trap_for(trap, *reinterpret_cast<uint32_t*>(zs + 0x10))) return nullptr;
    TrapInfo* i = trap_info(trap);
    return i && i->self == 2 ? i->sc : nullptr;
}
// Runs fn (a trap, a callback, a self helper's update) as P2's self-effect run: P2's globals are
// already loaded (P2's update or swap_in); the write-set variables hold P2's values meanwhile, the
// variable areas are put back after it (P1's values return, stray writes are dropped); actors it
// makes (timer, effect) run with P2's globals from then on; a callback it stores is P2's to run.
template <class F> void self_run(const SelfClass* sc, F&& fn) {
    if (g_p2_self) { fn(); return; }   // nested: already in a self run
    auto before = all_actors(); std::sort(before.begin(), before.end());
    VarBases live = var_live();
    const size_t from[3] = {0x200, 0, 0};   // the state block's per-player head is swapped with the globals
    std::vector<unsigned char> save[3];
    for (int i = 0; i < 3; ++i) if (live.n[i] > from[i]) save[i].assign(live.p[i] + from[i], live.p[i] + live.n[i]);
    VarBases a0 = var_a0();
    for (uint32_t c : sc->wr) {
        uint32_t v = 0;
        auto it = g_p2_vars.find(c);
        if (it != g_p2_vars.end()) v = it->second;
        else if (!(g_self_a0_have && var_get(a0, c, &v)) && !var_get(live, c, &v)) continue;
        var_set(live, c, v);
    }
    g_p2_self = sc;
    fn();
    g_p2_self = nullptr;
    for (uint32_t c : sc->wr) { uint32_t v; if (var_get(live, c, &v)) g_p2_vars[c] = v; }
    for (int i = 0; i < 3; ++i) if (!save[i].empty()) std::memcpy(live.p[i] + from[i], save[i].data(), save[i].size());
    for (auto* a : all_actors()) {
        if (a == g_p2 || std::binary_search(before.begin(), before.end(), a) || g_p2h_orig.count(a)) continue;
        uint64_t upd; std::memcpy(&upd, a + 8, 8);
        if (!upd || upd == reinterpret_cast<uint64_t>(g_base + 0x06B5F0) || upd == reinterpret_cast<uint64_t>(g_base + 0x0A8800)) continue;   // cameras, actors being removed
        p2_adopt_one(a, 0x4000);
        if (g_p2h_orig.count(a)) {
            g_p2_self_helpers[a] = sc;
            logf("selftrap: %06X: actor %p (update %06X) runs for P2", sc->hash, static_cast<void*>(a), static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)));
        }
    }
    if (auto* cs = at<unsigned char*>(0x17DF8E0)) {   // P2's action-callback slot (P2's globals are loaded)
        uint32_t id = *reinterpret_cast<uint32_t*>(cs + 0x1C);
        if (id) g_p2_self_cb = {id, sc}; else g_p2_self_cb = {};
    }
}
// The game's deferred destroy (0x0A8CB0: the next actor pass unlinks it and runs its die)
void self_helper_remove(unsigned char* a) {
    g_p2_self_helpers.erase(a);
    if (*reinterpret_cast<uint32_t*>(a + 0x10) & 0x200) return;   // being removed already
    if (*reinterpret_cast<uint64_t*>(a + 8) != reinterpret_cast<uint64_t>(&p2h_thunk)) return;
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8CB0)(a);
    logf("selftrap: P2's self-effect actor %p removed", static_cast<void*>(a));
}
bool self_helper_update(unsigned char* actor, void (*fn)(unsigned char*)) {
    auto h = g_p2_self_helpers.find(actor);
    if (h == g_p2_self_helpers.end()) return false;
    const SelfClass* sc = h->second;
    if (!g_p2) { self_helper_remove(actor); return true; }   // never with P1's globals
    ++g_self_helper_runs;
    if (g_p2_updating || g_p2h_active) { self_run(sc, [&] { fn(actor); }); return true; }
    auto pb = prim_snapshot();
    swap_in();
    g_p2h_active = true;
    self_run(sc, [&] { fn(actor); });
    g_p2h_active = false;
    swap_out();
    p2_prims_note(pb);
    return true;
}
void self_helper_died(unsigned char* actor) { g_p2_self_helpers.erase(actor); }
// P2 is removed (hooked_player_die, P2's globals loaded): its copies go, its self helpers are removed
void self_p2_removed() {
    std::vector<unsigned char*> hs;
    for (auto& kv : g_p2_self_helpers) hs.push_back(kv.first);
    auto live = all_actors();
    for (auto* a : hs) if (std::find(live.begin(), live.end(), a) != live.end()) self_helper_remove(a);
    g_p2_self_helpers.clear();
    if (!g_p2_vars.empty() || g_p2_self_cb.sc) logf("selftrap: player 2 removed: its %zu script values%s reset", g_p2_vars.size(), g_p2_self_cb.sc ? " and its callback" : "");
    g_p2_vars.clear(); g_p2_self_cb = {};
}
// Epoch start (ls_epoch_begin, both copies on the same tick): P2's first values are the areas' values now.
void self_epoch_reset() {
    if (!g_p2_self_helpers.empty()) {   // normally gone with the area; never left to run without their class
        std::vector<unsigned char*> hs;
        for (auto& kv : g_p2_self_helpers) hs.push_back(kv.first);
        auto live = all_actors();
        for (auto* a : hs) if (std::find(live.begin(), live.end(), a) != live.end()) self_helper_remove(a);
    }
    g_p2_vars.clear(); g_p2_self_cb = {}; g_p2_self_helpers.clear(); g_self_cls.clear();
    VarBases b = var_live();
    g_self_a0_have = b.n[0] && b.n[2];
    for (int i = 0; i < 3; ++i) g_self_a0[i].assign(b.p[i], b.p[i] + b.n[i]);
}
// P2's action callback: 0x535220 (the player's action code, inside P2's update) clears the slot
// [[0x17DF8E0]+0x1C] when the forced action ends and calls 0x6A670(id, argv) at 0x5353D7 (return
// 0x5353DC); 0x6A670 jumps to the proc runner 0xA7920 unless a load is pending ([0x1540058]). The
// callback a self-effect run stored for P2 (04E904: latch, -20 life on P2's work, camera off) runs
// as a self-effect run too.
SafetyHookInline g_cbrun_hook, g_actcb_hook;
int64_t hooked_cbrun(uint64_t id, void* argv) {
    if (g_p2_updating && g_p2_self_cb.sc && !g_p2_self && __builtin_return_address(0) == g_base + 0x5353DC &&
        static_cast<uint32_t>(id) == g_p2_self_cb.id) {
        const SelfClass* sc = g_p2_self_cb.sc;
        g_p2_self_cb = {};
        ++g_self_cbs;
        if (g_self_logs < 80) { ++g_self_logs; logf("selftrap: P2 callback %06X of trap %06X (tick %u)", static_cast<uint32_t>(id) & 0xFFFFFF, sc->hash, g_ls_T); }
        uint32_t prev = g_cur_trap; g_cur_trap = sc->hash;
        int64_t r = 0;
        self_run(sc, [&] { r = g_cbrun_hook.call<int64_t>(id, argv); });
        g_cur_trap = prev;
        return r;
    }
    return g_cbrun_hook.call<int64_t>(id, argv);
}
// Fallback when 0x6A670 cannot be hooked: 0x535220 itself while P2's slot holds the stored callback
// and no event proc (+0x24) is set (it then calls only the end callback).
void hooked_actcb(void* a, uint64_t b, uint64_t c, uint64_t d) {
    auto* cs = at<unsigned char*>(0x17DF8E0);
    if (g_p2_updating && g_p2_self_cb.sc && !g_p2_self && cs && *reinterpret_cast<uint32_t*>(cs + 0x1C) == g_p2_self_cb.id &&
        *reinterpret_cast<uint32_t*>(cs + 0x24) == 0) {
        const SelfClass* sc = g_p2_self_cb.sc;
        uint32_t prev = g_cur_trap; g_cur_trap = sc->hash;
        self_run(sc, [&] { g_actcb_hook.call<void>(a, b, c, d); });   // re-reads the slot: kept, or cleared once it ran
        g_cur_trap = prev;
        if (!g_p2_self_cb.sc || g_p2_self_cb.id != *reinterpret_cast<uint32_t*>(cs + 0x1C)) {
            ++g_self_cbs;
            if (g_self_logs < 80) { ++g_self_logs; logf("selftrap: P2 callback of trap %06X ran (0x535220 fallback, tick %u)", sc->hash, g_ls_T); }
        }
        return;
    }
    g_actcb_hook.call<void>(a, b, c, d);
}
// The w31a floor's body sparks (actor AF2208, ctor 0x1AFD60, update 0x1AE6C0): drawn on "the player"
// when its position ([0x1552088] +0 / +8, plus the ride offset at +0xF0 when +0xF8 is clear) is inside
// 4000 < x < 9375, -242000 < z < -239500 (0x736570, 0x7385E4, 0x7385F4, 0x7385F0). With P1 outside
// and P2 inside, the update runs with P2's globals (like guardnear: positions only, both copies alike).
SafetyHookInline g_sparks_hook;
bool sparks_inside(const unsigned char* c) {
    if (!c || readable_span(const_cast<unsigned char*>(c), 0x100) < 0x100) return false;
    float x = *reinterpret_cast<const float*>(c), z = *reinterpret_cast<const float*>(c + 8);
    auto* ride = *reinterpret_cast<unsigned char* const*>(c + 0xF0);
    if (ride && !*reinterpret_cast<const uint64_t*>(c + 0xF8)) { x += *reinterpret_cast<float*>(ride); z += *reinterpret_cast<float*>(ride + 8); }
    return at<float>(0x736570) < x && x < at<float>(0x7385E4) && at<float>(0x7385F4) < z && z < at<float>(0x7385F0);
}
void hooked_sparks(unsigned char* a) {
    if (!g_selftrap || !g_p2 || g_p2_updating || g_p2h_active || p2_dying()) { g_sparks_hook.call<void>(a); return; }
    unsigned char* p2c = nullptr;
    if (auto* q = p2_saved_global(0x1552088)) std::memcpy(&p2c, q, 8);
    if (sparks_inside(at<unsigned char*>(0x1552088)) || !sparks_inside(p2c)) { g_sparks_hook.call<void>(a); return; }
    if (g_sparks_p2++ < 4) logf("selftrap: floor sparks (AF2208) on player 2 (tick %u)", g_ls_T);
    swap_in();
    g_p2h_active = true;
    g_sparks_hook.call<void>(a);
    g_p2h_active = false;
    swap_out();
}
void hooked_traprun(uint64_t trap, uint64_t zs, uint64_t ev, uint64_t arg) {
    uint32_t e = static_cast<uint32_t>(ev & 0xFFFFFF);
    bool stay = e == kEvStay;
    if (!stay && g_trap_logs < 200 && !g_trap_relaying) {
        ++g_trap_logs;
        logf("trap: %06X event %06llX in %s pass (frame %llu, name %06X)", *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF,
             static_cast<unsigned long long>(ev & 0xFFFFFF), pass_name(), static_cast<unsigned long long>(g_frames),
             *reinterpret_cast<uint32_t*>(zs + 0x10) & 0xFFFFFF);
    }
    if (!g_p2_updating && !g_trap_relaying && e == kEvEnter && exit_gate_live()) {
        auto* p1w = p1_work();
        char area[16] = {};
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180) && !zone_has(g_p2 + 0x180, trap) && trap_gated(trap, area, *reinterpret_cast<uint32_t*>(p1w + 0x190))) {
            g_exit_pend.trap = trap; g_exit_pend.arg = arg; g_exit_pend.hash = *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF;
            g_exit_pend.since = g_ls_T; std::memcpy(g_exit_pend.area, area, 16); g_exit_pend.on = true; ++g_exit_waits;
            logf("exitgate: P1 at the exit %06X to %s at tick %u: waiting for P2", g_exit_pend.hash, area[0] ? area : "?", g_ls_T);
            return;
        }
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180) && zone_has(g_p2 + 0x180, trap) && trap_gated(trap, area, *reinterpret_cast<uint32_t*>(p1w + 0x190))) {
            ++g_exit_runs;
            logf("exitgate: exit %06X to %s runs at tick %u (player 2 was already at the door)", *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF, area[0] ? area : "?", g_ls_T);
        }
    }
    // a stay event of the trap whose enter waits: it waits too (the scripts expect enter first)
    if (!g_p2_updating && !g_trap_relaying && stay && g_exit_pend.on && g_exit_pend.trap == trap && exit_gate_live()) {
        auto* p1w = p1_work();
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180)) return;
    }
    // An exit that fires on stay (w13a F2C637 / F2C638 have no enter event): P1's stay is not run
    // while P2 is outside it. Stays come every tick while P1 is inside, so the first one after P2 is
    // in too runs as usual; nothing is held over.
    if (!g_p2_updating && !g_trap_relaying && stay && exit_gate_live()) {
        auto* p1w = p1_work();
        char area[16] = {};
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180) && !zone_has(g_p2 + 0x180, trap) && trap_gated(trap, area, *reinterpret_cast<uint32_t*>(p1w + 0x190))) {
            if (g_exit_stay.trap != trap || g_ls_T > g_exit_stay.tick + 1) {
                ++g_exit_waits;
                logf("exitgate: P1 in the stay exit %06X to %s at tick %u: waiting for P2", *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF, area[0] ? area : "?", g_ls_T);
            }
            g_exit_stay.trap = trap; g_exit_stay.tick = g_ls_T;
            return;
        }
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180) && g_exit_stay.trap == trap && g_ls_T <= g_exit_stay.tick + 1) {
            ++g_exit_runs; g_exit_stay.trap = 0;
            logf("exitgate: stay exit %06X to %s runs at tick %u (both players at the door)", *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF, area[0] ? area : "?", g_ls_T);
        }
    }
    // team relay, P1's side: P1's enter while the team is in through P2, P1's leave while P2 is inside
    if (!g_p2_updating && !g_trap_relaying && !g_p2h_active && (e == kEvEnter || e == kEvLeave)) {
        auto* p1w = p1_work();
        if (p1w && zs == reinterpret_cast<uint64_t>(p1w + 0x180) && team_p1_event(trap, e, arg, p1w)) return;
    }
    bool p2_pass = g_p2_updating && g_cam_twin && g_p2 && zs == reinterpret_cast<uint64_t>(g_p2 + 0x180);
    // selftrap: a self-effect trap P2 sets off runs for P2, with P2's globals and script values
    if (p2_pass) if (const SelfClass* sc = self_for_p2(trap, zs)) {
        ++g_self_runs;
        if (g_self_logs < 80) { ++g_self_logs; logf("selftrap: P2 runs %06X (%s, tick %u)", sc->hash, ev_name(e), g_ls_T); }
        uint32_t prev = g_cur_trap; g_cur_trap = sc->hash;
        self_run(sc, [&] { g_traprun_hook.call<void>(trap, zs, ev, arg); });
        g_cur_trap = prev;
        return;   // not the team's (team relay)
    }
    if (!(g_p2_updating && g_cam_twin && g_trap_sandbox)) {
        g_traprun_hook.call<void>(trap, zs, ev, arg);
        if (p2_pass) team_p2_event(trap, zs, e, arg);
        return;
    }
    bool wild = g_p2_doors && (*reinterpret_cast<uint32_t*>(trap + 4) & 0xFFFFFF) == 0x14C9;   // "any actor" trap
    if (wild) ++g_p2_trap_wild;
    unsigned char* sb = at<unsigned char*>(0x949340);
    unsigned char* bases[3] = { sb ? sb + 0x200 : nullptr, g_base + 0x1670320, at<unsigned char*>(0x949330) };
    // sizes from the script-state setup 0x0A6992 (one static buffer at 0x17D51E0: state block
    // 0x1598 bytes, the [0x949330] area 0x1C00) and the next global after 0x1670320 (0x1670520)
    size_t wants[3] = { 0x1598 - 0x200, 0x200, 0x1C00 };
    for (int i = 0; i < 3; ++i) {
        auto& a = g_var_areas[i];
        a.p = bases[i]; a.n = a.p ? readable_span(a.p, wants[i]) : 0;
        a.save.resize(a.n);
        if (a.n) std::memcpy(a.save.data(), a.p, a.n);
    }
    uint32_t prev_trap = g_cur_trap;
    g_cur_trap = *reinterpret_cast<uint32_t*>(trap) & 0xFFFFFF;
    // selftrap phase 0: a trap that stores a player callback switches its camera off in that callback,
    // which P2's pass never runs: its camera command is not run for P2 either (P2's twin stuck on)
    bool prev_block = g_p2_cam_block;
    if (p2_pass) if (TrapInfo* ti = trap_info(trap); ti && ti->cbstore) {
        g_p2_cam_block = true; ++g_cam_blocks;
        if (!(ti->logged & 0x20)) { ti->logged |= 0x20; logf("selftrap: trap %06X stores a player callback: no camera commands for P2 in it", g_cur_trap); }
    }
    g_traprun_hook.call<void>(trap, zs, ev, arg);
    g_p2_cam_block = prev_block;
    g_cur_trap = prev_trap;
    if (wild) --g_p2_trap_wild;
    size_t changed[3] = {};
    for (int i = 0; i < 3; ++i) {
        auto& a = g_var_areas[i];
        if (!a.n) continue;
        if (g_trap_sandbox_logs < 40)
            for (size_t k = 0; k < a.n; ++k) if (a.p[k] != a.save[k]) ++changed[i];
        std::memcpy(a.p, a.save.data(), a.n);
    }
    ++g_trap_sandboxed;
    if (g_trap_sandbox_logs < 40 && (changed[0] || changed[1] || changed[2])) {
        ++g_trap_sandbox_logs;
        auto* t = reinterpret_cast<unsigned char*>(trap);
        logf("P2 trap sandbox: trap %06X event %06llX (frame %llu): put back %zu / %zu / %zu changed bytes (state block / static vars / heap vars)",
             *reinterpret_cast<uint32_t*>(t) & 0xFFFFFF, static_cast<unsigned long long>(ev & 0xFFFFFF), static_cast<unsigned long long>(g_frames),
             changed[0], changed[1], changed[2]);
    }
    if (p2_pass) team_p2_event(trap, zs, e, arg);   // after the variables are put back: the relay runs with the real ones
}

// Diagnostics for scripted player actions (cutscene walk/lean): messages to either player
// (GV_SendMessage 0x0AF910(msg): +0 address, +8 words, +0x3C count; word 0 = action code, e.g.
// 0xC walk-to, 0xA pose/turn) and the global walk-to / pose handlers 0x541D30 / 0x542070
// (return 0 = keep for next frame, 1 = done, -1 = dropped).
SafetyHookInline g_msgsend_hook, g_walkto_hook, g_pose_hook;
int g_msg_logs = 0;
const char* pass_name() { return g_p2h_active ? "P2-helper" : g_p2_updating ? "P2" : "P1/world"; }
bool is_live_door(uint32_t name) {
    for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + 6 * 0x78); p; p = *reinterpret_cast<unsigned char**>(p)) {
        uint64_t upd; std::memcpy(&upd, p + 8, 8);
        if (upd == reinterpret_cast<uint64_t>(g_base + 0x5C4B50) && (*reinterpret_cast<uint32_t*>(p + 0xB8) & 0xFFFFFF) == name) return true;
    }
    return false;
}
int g_door_logs = 0;
int64_t door_msg_filter(unsigned char* m) {   // P2's mesg from an "any actor" trap: returns -2 to forward, else the result
    uint32_t addr = *reinterpret_cast<uint32_t*>(m) & 0xFFFFFF;
    int n = *reinterpret_cast<int*>(m + 0x3C);
    auto* w = *reinterpret_cast<int32_t**>(m + 8);
    char area[16]; current_area(area);
    if (std::strncmp(area, g_p2_door_area, 15) != 0) { g_p2_door_net.clear(); std::memcpy(g_p2_door_area, area, 16); }
    bool ok = w && (n == 1 || n == 2) && (w[0] == 1 || w[0] == 2) && is_live_door(addr);
    if (!ok) { note_blocked(0x3000000 | addr, 0); return 0; }
    if (n == 2 && static_cast<uint32_t>(w[1] & 0xFFFFFF) == (*reinterpret_cast<uint32_t*>(g_p2 + 0x190) & 0xFFFFFF)) w[1] = static_cast<int32_t>(g_p2_own_name);
    int& net = g_p2_door_net[addr];
    if (w[0] == 2) { if (net <= 0) return 0; --net; } else ++net;
    if (g_door_logs++ < 40) logf("p2doors: P2 %s door %06X (P2 inside %d, frame %llu)", w[0] == 1 ? "enters" : "leaves", addr, net, static_cast<unsigned long long>(g_frames));
    return -2;
}
void p2_doors_release() {
    char area[16]; current_area(area);
    if (std::strncmp(area, g_p2_door_area, 15) == 0)
        for (auto& [addr, net] : g_p2_door_net)
            for (; net > 0; --net) {
                if (!is_live_door(addr)) break;
                alignas(16) unsigned char msg[0x40] = {}; int32_t word = 2;
                *reinterpret_cast<uint32_t*>(msg) = addr;
                *reinterpret_cast<int32_t**>(msg + 8) = &word;
                *reinterpret_cast<int*>(msg + 0x3C) = 1;
                g_msgsend_hook.call<int64_t>(msg);
                logf("p2doors: P2 removed inside door %06X: leave sent", addr);
            }
    g_p2_door_net.clear();
}
// ---- P2 uses lockers (p2lockers 1, default on) ----------------------------------------------------
// The lockers (locker2.c, 0x549EE0..0x54F798): one manager actor per stage (ctor 0x54D910, level 8,
// update 0x549EE0, die 0x54B9A0; pointer [0x16E9410], which its die does not clear) holds the locker
// records at [mgr+0x40], count u16 [mgr+0x38], stride 0x5C0: id +0x310, state bits +0x314 (2 = door
// open, 0x80 / 0x20000 closed with someone inside), occupant name +0x330, request slot +0x598..+0x5AC.
// A player gets the open / enter / leave action from a stay trap on the player's name per locker
// (w14a proc DE7054: "ccall #8B976D -n <id>" = 0x54EBF0, which returns the locker's +0x314 or -1, then
// "mesg <player> 5 <id> <state> ..."); message type 5 reaches the action provider 0x54F230 through the
// player's dispatch (list [0x17DF778], 0x52DFF4), which works on the player it runs in and writes the
// request with that player's control name. The close-on-lean check 0x54B770 runs in the manager's
// update and reads only "the player" ([0x17DF780], [0x1552098], [0x1552088]+0x50): P1.
// For P2: (A) in P2's camtwin pass the query is a pure-read chara-call (p2_query_chara) and the mesg
// goes on only when it is a locker trap's message to the lent player name (type 5, a live locker's
// id), readdressed to P2's own control name; anything else is dropped as before. (B) When the check
// says no for P1, it runs once more with P2's globals swapped in (P1 first: the same order on both
// copies), and a P2 "yes" writes P2's control name as the occupant (mid hook at 0x54A111). The module
// statics the player side uses are per player (kPlayerGlobals). All inputs are simulation state at
// fixed points of the tick, so both copies take the same branches.
uint64_t g_lk_msgs = 0, g_lk_msg_drops = 0, g_lk_checks = 0, g_lk_hides = 0, g_lk_occupants = 0;
int g_lk_logs = 0;
unsigned char* g_lk_p2_close = nullptr;   // the locker the P2 check just closed (0x54A0D8..0x54A111 follows)
void l8_thunk(unsigned char* actor);
extern std::map<unsigned char*, uint64_t> g_l8_orig;
// The live locker manager: [0x16E9410] only while that actor is still in the level-8 list.
unsigned char* locker_mgr() {
    auto* mgr = at<unsigned char*>(0x16E9410);
    if (!mgr) return nullptr;
    for (auto* p = *reinterpret_cast<unsigned char**>(g_base + 0x1674DA0 + 8 * 0x78); p; p = *reinterpret_cast<unsigned char**>(p))
        if (p == mgr) {
            // camfollow 4 replaces the first level-8 actor's update with l8_thunk on a copy that
            // uses it (the original kept in g_l8_orig): compare the real update, as the fingerprint does
            uint64_t upd; std::memcpy(&upd, p + 8, 8);
            if (upd == reinterpret_cast<uint64_t>(&l8_thunk)) { auto it = g_l8_orig.find(p); if (it != g_l8_orig.end()) upd = it->second; }
            return upd == reinterpret_cast<uint64_t>(g_base) + 0x549EE0 ? mgr : nullptr;
        }
    return nullptr;
}
unsigned char* locker_by_id(int32_t id) {   // as 0x54EBF0 looks it up
    auto* mgr = locker_mgr();
    auto* arr = mgr ? *reinterpret_cast<unsigned char**>(mgr + 0x40) : nullptr;
    if (!arr) return nullptr;
    uint16_t n = *reinterpret_cast<uint16_t*>(mgr + 0x38);
    for (uint16_t i = 0; i < n; ++i)
        if (*reinterpret_cast<int32_t*>(arr + i * 0x5C0 + 0x310) == id) return arr + i * 0x5C0;
    return nullptr;
}
// P2's camtwin pass, a mesg the dispatch let through for the lockers: returns -2 to forward, else the result.
int64_t locker_msg_filter(unsigned char* m) {
    uint32_t to = *reinterpret_cast<uint32_t*>(m) & 0xFFFFFF;
    auto* w = *reinterpret_cast<int32_t**>(m + 8);
    int n = *reinterpret_cast<int*>(m + 0x3C);
    bool ok = g_p1w_cache && g_p2_ctrl_name && to == (*reinterpret_cast<uint32_t*>(g_p1w_cache + 0x190) & 0xFFFFFF) &&
              w && n >= 2 && w[0] == 5 && locker_by_id(w[1]);
    if (!ok) { ++g_lk_msg_drops; note_blocked(0x3000000 | to, 0); return 0; }
    *reinterpret_cast<uint32_t*>(m) = (*reinterpret_cast<uint32_t*>(m) & 0xFF000000u) | (g_p2_ctrl_name & 0xFFFFFF);
    ++g_lk_msgs;
    if (g_lk_logs < 40) { ++g_lk_logs; logf("p2lockers: locker %X action message -> P2's %06X (state %X, tick %u)", w[1], g_p2_ctrl_name & 0xFFFFFF, n > 2 ? w[2] : -1, g_ls_T); }
    return -2;
}
// P2 uses lockers (B): the close-on-lean check 0x54B770(locker), called only from the manager's
// update at 0x54A0CF, once per locker per tick. It says yes when the door is open (+0x314 & 2), the
// player leans on a wall (status [0x1552098] & 0x40, work+0x11B, work+0xBC & 0x1000000), nobody's
// body is inside (0x54B250), the player's wall box [work+0xF0] matches the locker's back wall
// [+0x350]+0x30..+0x4C and the position is in its volume (0xBB790); the caller then closes the door
// with the player inside (0x54A0D8..0x54A111). After P1's "no" it runs again with P2's globals
// swapped in, when P2's saved values pass the same first tests (cheap: no swap for most lockers).
SafetyHookInline g_lockin_hook;
SafetyHookMid g_lkclose_mid;
int hooked_lockin(unsigned char* lk) {
    g_lk_p2_close = nullptr;
    int r = g_lockin_hook.call<int>(lk);
    if (r || !g_p2_lockers || !g_lkclose_mid || !g_p2 || g_p2_updating || g_p2h_active || g_p2_swapped || p2_dying() ||
        __builtin_return_address(0) != g_base + 0x54A0D4 || !(lk[0x314] & 2)) return r;
    unsigned char* w = nullptr; uint64_t st = 0;
    if (auto* q = p2_saved_global(kPlayerWorkRva)) std::memcpy(&w, q, 8);
    if (auto* q = p2_saved_global(0x1552098)) std::memcpy(&st, q, 8);
    if (w != g_p2 || !(st & 0x40) || !w[0x11B] || !(*reinterpret_cast<uint32_t*>(w + 0xBC) & 0x1000000)) return r;
    ++g_lk_checks;
    swap_in(); g_p2h_active = true;
    r = g_lockin_hook.call<int>(lk);
    g_p2h_active = false; swap_out();
    if (r) {
        g_lk_p2_close = lk;
        ++g_lk_hides;
        if (g_lk_logs < 40) { ++g_lk_logs; logf("p2lockers: P2 hides in locker %X (tick %u)", *reinterpret_cast<int32_t*>(lk + 0x310), g_ls_T); }
    }
    return r;
}
// 0x54A111 mov [rdi+0x330],ecx: the occupant, ecx = [[0x1552088]+0x50] (P1's control name); for the
// locker P2's check closed, P2's control name (what P2's own requests write, provider +0x59C = [work+0xB0]).
void lkclose_mid(SafetyHookContext& ctx) {
    if (!g_lk_p2_close || ctx.rdi != reinterpret_cast<uintptr_t>(g_lk_p2_close)) return;
    g_lk_p2_close = nullptr;
    if (!g_p2) return;
    ctx.rcx = *reinterpret_cast<uint32_t*>(g_p2 + 0xB0);
    ++g_lk_occupants;
}
Value lockers_value() {
    Value v = Value::object();
    v.set("on", g_p2_lockers);
    v.set("msgs", static_cast<double>(g_lk_msgs)); v.set("msgDrops", static_cast<double>(g_lk_msg_drops));
    v.set("p2Checks", static_cast<double>(g_lk_checks)); v.set("p2Hides", static_cast<double>(g_lk_hides)); v.set("p2Occupants", static_cast<double>(g_lk_occupants));
    v.set("hook", static_cast<bool>(g_lockin_hook)); v.set("closeHook", static_cast<bool>(g_lkclose_mid));
    char b[24];
    if (g_p2) { std::snprintf(b, sizeof b, "%06X", *reinterpret_cast<uint32_t*>(g_p2 + 0xB0) & 0xFFFFFF); v.set("p2Name", std::string(b)); }
    if (auto* p1 = at<unsigned char*>(kPlayerWorkRva)) { std::snprintf(b, sizeof b, "%06X", *reinterpret_cast<uint32_t*>(p1 + 0xB0) & 0xFFFFFF); v.set("p1Name", std::string(b)); }
    {   // each player's current locker (0x16E9460) as an id, -1 for none
        auto id_of = [](const unsigned char* q) -> double {
            unsigned char* lk = nullptr; if (q) std::memcpy(&lk, q, 8);
            auto* mgr = locker_mgr(); auto* arr = mgr ? *reinterpret_cast<unsigned char**>(mgr + 0x40) : nullptr;
            if (!lk || !arr || lk < arr || lk >= arr + *reinterpret_cast<uint16_t*>(mgr + 0x38) * 0x5C0) return -1;
            return *reinterpret_cast<int32_t*>(lk + 0x310);
        };
        v.set("p1Locker", id_of(g_base + 0x16E9460));
        v.set("p2Locker", id_of(g_p2 ? p2_saved_global(0x16E9460) : nullptr));
    }
    Value list = Value::array();
    if (auto* mgr = locker_mgr()) if (auto* arr = *reinterpret_cast<unsigned char**>(mgr + 0x40)) {
        uint16_t n = *reinterpret_cast<uint16_t*>(mgr + 0x38);
        for (uint16_t i = 0; i < n && i < 32; ++i) {
            auto* lk = arr + i * 0x5C0;
            Value e = Value::object();
            e.set("id", static_cast<double>(*reinterpret_cast<int32_t*>(lk + 0x310)));
            std::snprintf(b, sizeof b, "%X", *reinterpret_cast<uint32_t*>(lk + 0x314)); e.set("state", std::string(b));
            std::snprintf(b, sizeof b, "%06X", *reinterpret_cast<uint32_t*>(lk + 0x330) & 0xFFFFFF); e.set("occupant", std::string(b));
            list.push(e);
        }
    }
    v.set("list", list);
    return v;
}
bool gcl_wall_name(uint32_t n);
int64_t hooked_msgsend(unsigned char* m) {
    // selftrap: a self-effect trap's mesg in P2's run: to the lent player name -> P2's own control name;
    // to a name its charas made (effect, timer) as is; anything else (the follower light) dropped
    if (g_p2_self && __builtin_return_address(0) == g_base + 0x07EA6D) {
        uint32_t to = *reinterpret_cast<uint32_t*>(m) & 0xFFFFFF;
        if (to == g_p2_self->player && g_p2_ctrl_name) {
            *reinterpret_cast<uint32_t*>(m) = (*reinterpret_cast<uint32_t*>(m) & 0xFF000000u) | (g_p2_ctrl_name & 0xFFFFFF);
            auto* w = *reinterpret_cast<int32_t**>(m + 8);
            int n = *reinterpret_cast<int*>(m + 0x3C);
            if (g_self_logs < 80) { ++g_self_logs; logf("selftrap: %06X: mesg to the player -> P2's %06X (words %X %X, tick %u)", g_p2_self->hash, g_p2_ctrl_name & 0xFFFFFF, w && n > 0 ? w[0] : -1, w && n > 1 ? w[1] : -1, g_ls_T); }
        } else if (!std::binary_search(g_p2_self->names.begin(), g_p2_self->names.end(), to)) {
            ++g_self_dropped;
            note_blocked(0x3000000 | to, 0);
            return 0;
        }
    }
    if (g_p2_trap_wild && g_p2_updating && __builtin_return_address(0) == g_base + 0x07EA6D) {
        int64_t r = door_msg_filter(m);
        if (r != -2) return r;
    } else if (g_p2_lockers && g_cam_twin && g_p2_updating && !g_p2_self && !g_trap_relaying && __builtin_return_address(0) == g_base + 0x07EA6D) {
        int64_t r = locker_msg_filter(m);   // the mesg hooked_gcldisp lets through in P2's pass for the lockers
        if (r != -2) return r;
    }
    if (g_trap_relaying) {   // a trap run as P1 for the team: no doorway walls, no clamp / hang / action messages to the player
        uint32_t to = *reinterpret_cast<uint32_t*>(m) & 0xFFFFFF;
        auto* p1w = at<unsigned char*>(kPlayerWorkRva);
        auto* w = *reinterpret_cast<int32_t**>(m + 8);
        int n = *reinterpret_cast<int*>(m + 0x3C);
        bool to_player = p1w && to == (*reinterpret_cast<uint32_t*>(p1w + 0x190) & 0xFFFFFF);
        bool drop = gcl_wall_name(to) || (to_player && w && n >= 1 && (w[0] == 4 || w[0] == 5 || w[0] == 0x10));
        if (drop) {
            ++g_relay_denied;
            if (g_relay_deny_logs < 40) { ++g_relay_deny_logs; logf("trap relay: dropped mesg to %06X (word0 %X)", to, w && n >= 1 ? w[0] : -1); }
            return 0;
        }
    }
    uint32_t addr = *reinterpret_cast<uint32_t*>(m) & 0xFFFFFF;
    if ((addr == 0x9B1527 || addr == 0x4E6010) && g_msg_logs < 300) {
        ++g_msg_logs;
        auto* w = *reinterpret_cast<int32_t**>(m + 8);
        int n = *reinterpret_cast<int*>(m + 0x3C);
        char b[160] = {}; size_t bl = 0;
        for (int i = 0; i < n && i < 8 && w; ++i) bl += std::snprintf(b + bl, sizeof b - bl, " %X", w[i]);
        logf("msg -> %06X (frame %llu, %s pass, %s):%s", addr, static_cast<unsigned long long>(g_frames), pass_name(),
             g_p2_blocked ? "" : "", b);
    }
    return g_msgsend_hook.call<int64_t>(m);
}
int64_t action_log(const char* what, SafetyHookInline& h, unsigned char* a, unsigned char* b, uint64_t c) {
    int64_t r = h.call<int64_t>(a, b, c);
    if (g_msg_logs < 300) {
        ++g_msg_logs;
        auto* p1 = at<unsigned char*>(kPlayerWorkRva);
        logf("%s handler (frame %llu, %s pass) work %p (P1 %p, P2 %p) -> %lld | [0x1552098] %016llX work+C90 %016llX",
             what, static_cast<unsigned long long>(g_frames), pass_name(), static_cast<void*>(a), static_cast<void*>(p1), static_cast<void*>(g_p2),
             static_cast<long long>(r), static_cast<unsigned long long>(at<uint64_t>(0x1552098)),
             p1 ? static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(p1 + 0xC90)) : 0ULL);
    }
    return r;
}
int64_t hooked_walkto(unsigned char* a, unsigned char* b, uint64_t c) { return action_log("walk-to", g_walkto_hook, a, b, c); }
int64_t hooked_pose(unsigned char* a, unsigned char* b, uint64_t c) { return action_log("pose", g_pose_hook, a, b, c); }

// GM_GetCharaID 0x0767C0(hash) -> the chara's command function. Called from the "chara" command
// (return address 0x07E942) during P2's pass, anything but the camera chara (0x06C4F0) gets a no-op.
SafetyHookInline g_charaid_hook;
int64_t chara_noop(uint32_t, uint32_t) { return 0; }
// Chara-calls with a result (command 0x082BC9, fn 0x07E9A0, lookup returning to 0x07E9B0) in P2's
// pass: camera-zone scripts ask the player's state every frame (stance, motion) and switch cameras on
// the answer; blocked, the call returned 0 and P2's view took the wrong branch (a camera for another
// part of the walkway). Pure player-state queries run (with P2's globals, so they answer for P2):
// 0x5160A0 status mask, 0x5164C0 player value, 0x5166F0 control query, 0x516630 motion test.
bool p2_query_chara(void* fn) {
    return fn == g_base + 0x5160A0 || fn == g_base + 0x5164C0 || fn == g_base + 0x5166F0 || fn == g_base + 0x516630
        // pure reads of world state the zone scripts also ask: status flags (0x06A5A0), a byte of
        // [0x16CB580] (0x1C7110), two pointers 0x1551F80/88 (0x5C4300 -> 0x07DEF0)
        || fn == g_base + 0x06A5A0 || fn == g_base + 0x1C7110 || fn == g_base + 0x5C4300
        // the locker state query 0x54EBF0 (ccall #8B976D: a read of [0x16E9410]'s records): its result
        // is the state word the locker trap's mesg carries (see "P2 uses lockers")
        || (g_p2_lockers && fn == g_base + 0x54EBF0);
}
int64_t chara_query_noop() { return 0; }
void* hooked_charaid(uint32_t h) {
    void* fn = g_charaid_hook.call<void*>(h);
    if (g_p2_self) return fn;   // selftrap: decided at the dispatch (hooked_gcldisp)
    if (g_p2_updating && g_cam_twin && fn && __builtin_return_address(0) == g_base + 0x07E9B0) {
        if (p2_query_chara(fn)) return fn;
        note_blocked(0x2000000 | h, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
        return reinterpret_cast<void*>(&chara_query_noop);
    }
    if (g_p2_updating && g_cam_twin && fn && fn != g_base + 0x06C4F0 &&
        __builtin_return_address(0) == g_base + 0x07E942) {
        note_blocked(0x1000000 | h, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
        return reinterpret_cast<void*>(&chara_noop);
    }
    return fn;
}

// ---- guards see the nearer player (guardnear 1, default on) --------------------------------------
// Guards locate "the player" through per-player globals the player's update writes: the position
// vec4s 0x16E9AE0..0x16E9B10 and the status words [0x1552098] (stance, box, locker 0x80, dying
// 0x8000; read by the vision routine 0x15AF90) and [0x15520A0]. P2's copies are kept in the
// per-player swap buffer. Nine level-6 guard updates (table below) all run the shared enemy chain
// 0x15BE10 / 0x15F980 / 0x15AF90 / 0x1594C0 / 0x15A560 with rcx = W, the guard's enemy work at a
// per-type offset (the lea/add in each update's prologue). Plant areas mix 0x138AF0 and 0x456FC0
// guards (actor lists of w14a / wa_g), so the first version, which hooked 0x138AF0 only, missed
// about half of them. Around each guard update the three ranges hold the values of whichever player
// is nearer that guard (position at actor+0x60; a dying player is left out: P1 by its live status
// bit 0x8000, P2 by p2_dying()). They are exchanged with P2's copy, not saved and restored, so what
// the guard writes to "the player" (status bit 46 when it spots him: 0x13BB67, 0x1460DA, 0x159AFA,
// 0x15F8FB) lands on the player it saw. Deterministic (positions and statuses at the same point of
// the tick on both copies), so lockstep-safe; the fingerprint mixes every guard's position.
// With guardview 1 (default on) the rest of "the player" the enemy code reads is exchanged too
// (kGuardViewFull: control, body, work, gun flag, 0x17DF7CC, nav address), so the "!" reaction
// 0x19AA84 turns toward P2's control and a hold-up judges P2's facing and weapon. Still shared: the
// nav word 0x17DF7EC (vision struct +0x18, 0x457AC8) and 0x17DF7F4, which have no per-player copy.
bool g_guard_near = true;
uint64_t g_guard_calls = 0, g_guard_p2 = 0;
size_t saved_offset(uint32_t rva) {
    size_t o = 0;
    for (auto& gl : kPlayerGlobals) { if (gl.rva == rva) return o; o += gl.size; }
    return SIZE_MAX;
}
// Stinger per player, the boss side: the hit callback's "is this the locked part" test (0x3C6E1E:
// cmp [0x17DF6D0],rdi; jne 0x3C6E54) runs at level 10, outside the swaps, so it saw only P1's lock.
// A part the other player has locked takes the locked path too (0x3C6E27). Pointer values only: the
// other player's target is never dereferenced.
SafetyHookMid g_stglock_mid;
uint64_t g_stglock_hits = 0;
void stglock_mid(SafetyHookContext& c) {
    if (!g_p2 || !c.rdi || at<uint64_t>(0x17DF6D0) == c.rdi) return;
    size_t o = saved_offset(0x17DF6D0);
    if (o == SIZE_MAX) return;
    uint64_t other; std::memcpy(&other, (g_p2_swapped ? g_p1_saved : g_p2_saved).globals + o, 8);
    if (other != c.rdi) return;
    ++g_stglock_hits;
    c.rip = reinterpret_cast<uintptr_t>(g_base + 0x3C6E27);
}
struct GuardType { uint32_t rva, woff; unsigned char b[16]; size_t n; };
constexpr GuardType kGuardTypes[] = {
    // update    W offset  prologue (checked before hooking)                                     ctor
    {0x138AF0, 0x2B70, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9}, 13},   // 0x138B60 (VR)
    {0x1751A0, 0x27C0, {0x48, 0x89, 0x74, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x20}, 11},                 // 0x1768E0
    {0x177450, 0x1BA0, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20}, 15},   // 0x178EF0
    {0x456FC0, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20}, 10},                       // 0x4573B0 (Plant)
    {0x45A700, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20}, 10},                       // 0x45AF90
    {0x45F730, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20}, 15},   // 0x45FB00
    {0x460740, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57}, 16},   // 0x460C80
    {0x4659C0, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18}, 15},   // 0x465E80
    {0x46A540, 0x3560, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20}, 15},   // 0x46AA00
};
constexpr int kGuardTypeCount = sizeof kGuardTypes / sizeof kGuardTypes[0];
SafetyHookInline g_guard_hooks[kGuardTypeCount];
uint64_t g_guard_t_calls[kGuardTypeCount], g_guard_t_p2[kGuardTypeCount], g_guard_t_squad[kGuardTypeCount];
bool g_guard_t_logged[kGuardTypeCount];
int guard_type(uint32_t upd) { for (int i = 0; i < kGuardTypeCount; ++i) if (kGuardTypes[i].rva == upd) return i; return -1; }
// The ranges a guard reads as "the player" (see above), exchanged between live and P2's copy.
constexpr Global kGuardView[] = {{0x16E9AE0, 0x30}, {0x1552098, 8}, {0x15520A0, 0x10}};
// guardview 1: the rest of "the player" the enemy code reads. Before, a guard aimed at P2 judged P2's
// position and status with P1's facing, weapon and body. Every range has a P2 copy in kPlayerGlobals.
// Enemy code (0x130000..0x1B0000, 0x450000..0x470000) never stores to these globals, only reads them
// or writes through the pointers, so those writes land on the chosen player. Not swap_in: that would
// also load the matrix scratch 0x1675380 / 0x1676380, which guard code writes.
constexpr Global kGuardViewFull[] = {
    {0x1552088, 8}, {0x17B3D00, 8},  // control (+ alias): facing +0x22 (0x15F81D, 0x19D913, 0x16C690), height +0xB0, map +0xC4
    {0x1552090, 8},                  // body: sight bones 0x16C778 / 0x16C7C2 / 0x16CAA0, the guards' aim bones 0x1AF39D..
    {0x17DF780, 8},                  // work: weapon / item getters 0x576260 / 0x576240 (0x19D7B0, 0x19D8F0)
    {0x16E8454, 8},                  // gun type + aim flag 0x16E8458 (getter 0x4B1AD0, read at 0x16C64F)
    {0x17DF7CC, 1},                  // the byte 0x19D8F0 tests at 0x19D96A (mask 0xC80FC)
    {0x17DF7F0, 4}};                 // nav address (vision struct +8, 0x457ADE; squad record)
bool g_guard_view = true;
void xchg_bytes(unsigned char* a, unsigned char* b, size_t n) { for (size_t i = 0; i < n; ++i) std::swap(a[i], b[i]); }
void guard_view_xchg(bool full) {
    for (auto& gl : kGuardView) if (auto* s = p2_saved_global(gl.rva)) xchg_bytes(g_base + gl.rva, s, gl.size);
    if (full) for (auto& gl : kGuardViewFull) if (auto* s = p2_saved_global(gl.rva)) xchg_bytes(g_base + gl.rva, s, gl.size);
}

// Guards notice P2's Nikita missile (guardmissile 1, default on; acts with guardnear). The guards
// that react to a missile (only the types 0x456FC0 / 0x45A700 reach 0x4777D0, from 0x458123 /
// 0x45B5FE) test [0x17DF7E4] == 1 (0x4752F5, in 0x4752E0) and its position copy [0x16E9990] within
// 1500.0 (0x475312), then watch it: W+0x3F4 = 7, W+0x3F8 = 0x56 (0x477A62..0x477B30, with the record
// [W+0x498] +0x3F = 2; the [0x17DF7CC] == 7 branch 0x477A84 sets the same with +0x3F = 1). Both
// globals are per player (kPlayerGlobals), so only P1's missile was seen. Now a guard update runs with
// P2's two exchanged in (kMissileView; disjoint from kGuardView / Full, undone around a nested swap
// like those, g_missile_x) when only P2's missile flies, or both and P2's is nearer the guard. Once a
// guard watches P2's missile (state 7 / 0x56 entered with record +0x3F == 2), it keeps P2's view while
// it watches: sub-state 0x56 copies [0x16E9990] into its look target (0x47886F) and reads it with no
// state test (0x4788B6), so the owner must win over the "is it flying" test (g_missile_owner, like
// g_hold_owner: per actor, cleared on the same events, mixed into the fingerprint).
constexpr Global kMissileView[] = {{0x17DF7E4, 4}, {0x16E9990, 0x10}};
bool g_guard_missile = true;                         // sim setting "guardmissile"
std::map<unsigned char*, uint8_t> g_missile_owner;   // guard actor -> 1 / 2 while it watches that player's missile
uint64_t g_missile_xchgs = 0, g_missile_watch[3];
void missile_view_xchg() { for (auto& gl : kMissileView) if (auto* s = p2_saved_global(gl.rva)) xchg_bytes(g_base + gl.rva, s, gl.size); }
bool guard_sees_missiles(int i) { return kGuardTypes[i].rva == 0x456FC0 || kGuardTypes[i].rva == 0x45A700; }
bool missile_watching(unsigned char* w) { return *reinterpret_cast<int32_t*>(w + 0x3F4) == 7 && *reinterpret_cast<int32_t*>(w + 0x3F8) == 0x56; }
// 1: the update keeps P1's missile view, 2: P2's (sim state only: missile states and positions, the
// guard's position, the owner record)
int missile_pick(unsigned char* actor, unsigned char* w) {
    auto* sp = p2_saved_global(0x17DF7E4); auto* pp = p2_saved_global(0x16E9990);
    if (!sp || !pp) return 1;
    if (auto it = g_missile_owner.find(actor); it != g_missile_owner.end()) {
        if (missile_watching(w)) return it->second;
        g_missile_owner.erase(it);
    }
    uint32_t s2; std::memcpy(&s2, sp, 4);
    bool f1 = at<uint32_t>(0x17DF7E4) == 1, f2 = s2 == 1;   // == 1 as 0x4752F5
    if (!f2) return 1;
    if (!f1) return 2;
    float g[3], a[3], b[3];
    std::memcpy(g, actor + 0x60, 12); std::memcpy(a, g_base + 0x16E9990, 12); std::memcpy(b, pp, 12);
    auto d2 = [&](const float* q) { float x = q[0] - g[0], y = q[1] - g[1], z = q[2] - g[2]; return x * x + y * y + z * z; };
    return d2(b) < d2(a) ? 2 : 1;
}

// Cameras notice P2's Nikita missile too (cammissile 1, default on; its own hooks, agreed like the
// guards'). The two surveillance camera updates (0x3A8720, 0x3AADF0) test P1's missile the same way
// (0x3A87B8..0x3A8803 cone = rsi, 0x3AAE86..0x3AAED9 cone = r14): [0x17DF7E4] == 1, the cone test
// 0x3A6F40(cone, &[0x16E9990]) == 1 and the ray 0xBB720([[0x1552088]+0xC4], [cone], pos, 0xF, 0x10000,
// 0x10000) == 0 set cone +0x4C |= 0x80000000. Right after (0x3A880A / 0x3AAEE1, where all paths meet)
// the same test runs on P2's missile with P2's control's map, when the bit is still clear. The ray
// writes its scratch in the live slot, as the game's own does. The player the sensor sees: see
// "Sensors see the chosen player" below. Inside a P2-chosen sensor update (guard view exchanged, full)
// the live control is P2's and the saved copy holds P1's, so P2's map is the live one there; the
// game's own P1-missile test then uses P2's map (differs only when the two are in different rooms).
bool g_cam_missile = true;                           // sim setting "cammissile"
SafetyHookMid g_cammsl_mid[2];
uint64_t g_cam_missile_hits = 0;
void cam_missile(unsigned char* cone) {
    if (!g_cam_missile || !g_p2 || !cone || g_p2_swapped || g_p2_updating || g_p2h_active) return;
    auto* sp = p2_saved_global(0x17DF7E4); auto* pp = p2_saved_global(0x16E9990); auto* cp = p2_saved_global(0x1552088);
    if (!sp || !pp || !cp) return;
    uint32_t s2; unsigned char* ctl;
    std::memcpy(&s2, sp, 4); std::memcpy(&ctl, cp, 8);
    if (g_guard_x_full) ctl = at<unsigned char*>(0x1552088);   // a P2-chosen sensor update (sensornear): P2's control is live
    if (s2 != 1 || !ctl || (*reinterpret_cast<uint32_t*>(cone + 0x4C) & 0x80000000u)) return;
    alignas(16) float pos[4]; std::memcpy(pos, pp, 16);
    if (reinterpret_cast<int (*)(unsigned char*, float*)>(g_base + 0x3A6F40)(cone, pos) != 1) return;
    if (reinterpret_cast<int (*)(uint32_t, void*, float*, int, int, int)>(g_base + 0xBB720)(
            *reinterpret_cast<uint32_t*>(ctl + 0xC4), *reinterpret_cast<void**>(cone), pos, 0xF, 0x10000, 0x10000) != 0) return;
    *reinterpret_cast<uint32_t*>(cone + 0x4C) |= 0x80000000u;
    ++g_cam_missile_hits;
}
void cammsl_rsi_mid(SafetyHookContext& c) { cam_missile(reinterpret_cast<unsigned char*>(c.rsi)); }   // 0x3A880A
void cammsl_r14_mid(SafetyHookContext& c) { cam_missile(reinterpret_cast<unsigned char*>(c.r14)); }   // 0x3AAEE1

// ---- sensors see the chosen player (sensornear 1, default on; acts with guardnear and guardview) ---
// The camera update 0x3A8720 (ctors 0x3A77F0 #577FB3, 0x3A78A0 #522DB5, 0x3A7950 #F63B18; cone at
// actor+0x450) and the #9B3FD5 update 0x3AADF0 (INFERRED the Cypher, ctor 0x3AD110; cone at
// actor+0x1160) see "the player" through 0x3A6910 (called at 0x3A879E / 0x3AAE71). Everything it reads
// is in kGuardView / kGuardViewFull: status [0x1552098] (bits 2, 0x44000, 1, 0x10000000000000, 0x420),
// the item / weapon getters 0x576240 / 0x576260 (the work), the cone test 0x3A6F40(cone, &0x16E9B00),
// the ray 0xBB720([cone+0x48], [cone], &0x16E9B00, 0xF, 0x10000, 0x10000), [[0x1552088]+0xC4] with the
// nav address [0x17DF7F0], and the byte 0x17DF7CC. So only P1 was ever seen. The cone: +0 eye pointer,
// +8 target pointer (&0x16E9B00, set at 0x3A7364 / 0x3A8036 / 0x3ABF42), +0x10 / +0x12 pitch / yaw,
// +0x18 / +0x1A half-angles, +0x20 range, +0x48 map, +0x4C seen bits (cleared each tick at 0x3A6937:
// 1 player seen, 2 with weapon 6, 4 main-view facing, 0x20 status 0x420, 0x40, 0x80 the 0x211660 actor,
// 0x80000000 missile). A sensor that spots writes the alert origin 0x135A60(&0x16E9B00, nav([0x17DF7EC]))
// (0x3A88EE / 0x3AAF20: squad block +0x480 / +0x490), so with P2's view exchanged that lands on P2.
// Around each sensor update, sensor_pick chooses the player (stateless, sim values only, the game's
// own pure helpers as hold_score): a player the sight could see (in the cone and not hidden: item not 8
// (stealth) as 0x3A699B, status bit 2 clear as 0x3A69B8, and not in the box (status & 0x80000044000 ==
// 0x4000) unless [0x16C9594] & 1 or [[0x949340]+0x11A] == 1 as 0x3A69C0..0x3A69ED) beats one it could
// not, so a hidden player never hides the other; when both are in the cone, the one in clear sight
// (the ray) beats one behind a wall; otherwise the nearer to the eye. P2 chosen: the full guard view is exchanged as
// in guard_update_inner (g_guard_x / g_guard_x_full, so swap_in / swap_out undo and redo it and
// p1_work() gives P1's work). The picks' rays write their scratch in the live slot, as cam_missile; they
// run on both copies at the same point of the tick. No record: nothing to clear. The fingerprint mixes
// each sensor's seen bits (bit 4 left out: 0x3A6AF5 computes it from the main view 0x1552340..58, which
// may differ per copy; no reader of it was found) and the camera's state byte +0x9F5.
struct SensorType { uint32_t rva, cone; unsigned char b[16]; size_t n; const char* name; };
constexpr SensorType kSensorTypes[] = {
    // update    cone     prologue (checked before hooking): push rdi; sub rsp,x                     ctors
    {0x3A8720, 0x450, {0x40, 0x57, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00}, 9, "camera"},   // 0x3A77F0 / 0x3A78A0 / 0x3A7950
    {0x3AADF0, 0x1160, {0x40, 0x57, 0x48, 0x83, 0xEC, 0x60}, 6, "cypher"},                    // 0x3AD110
};
constexpr int kSensorTypeCount = sizeof kSensorTypes / sizeof kSensorTypes[0];
bool g_sensor_near = true;                           // sim setting "sensornear"
SafetyHookInline g_sensor_hooks[kSensorTypeCount];
uint64_t g_sensor_calls[kSensorTypeCount], g_sensor_p2[kSensorTypeCount], g_sensor_seen[kSensorTypeCount][3];
bool g_sensor_logged[kSensorTypeCount];
std::map<unsigned char*, uint8_t> g_sensor_last;     // log only (never read by the simulation): actor -> who | seen << 2
int g_sensor_logs = 0;
int sensor_type(uint32_t upd) { for (int i = 0; i < kSensorTypeCount; ++i) if (kSensorTypes[i].rva == upd) return i; return -1; }
bool sensor_hooked() { for (auto& h : g_sensor_hooks) if (!h) return false; return true; }
// 1: the update keeps P1's view, 2: P2's
int sensor_pick(unsigned char* cone) {
    auto* eye = *reinterpret_cast<float**>(cone);
    if (reinterpret_cast<uintptr_t>(eye) < 0x10000) return 1;
    bool p1_out = (at<uint32_t>(0x1552098) & 0x8000) != 0, p2_out = p2_dying();
    if (p2_out) return 1;
    if (p1_out) return 2;
    auto* pb = p2_saved_global(0x16E9B00); auto* ps = p2_saved_global(0x1552098);
    if (!pb || !ps) return 1;
    alignas(16) float a[4], b[4];
    std::memcpy(a, g_base + 0x16E9B00, 16); std::memcpy(b, pb, 16);
    uint64_t s1 = at<uint64_t>(0x1552098), s2; std::memcpy(&s2, ps, 8);
    // each player's work (item read straight from it, as 0x576240: nothing exchanged); the box gate's
    // [0x16C9594] (0x133FC0) and the state block are shared. The game reads [0x949340] unchecked.
    unsigned char* w1 = at<unsigned char*>(0x17DF780); unsigned char* w2 = nullptr;
    if (auto* pw = p2_saved_global(0x17DF780)) std::memcpy(&w2, pw, 8);
    auto* g = at<unsigned char*>(0x949340);
    bool box_ok = (at<uint32_t>(0x16C9594) & 1) || (g && *reinterpret_cast<uint16_t*>(g + 0x11A) == 1);
    auto hidden = [&](uint64_t s, unsigned char* w) {
        if (w && *reinterpret_cast<uint32_t*>(w + 0xBB4) == 8) return true;   // 0x3A699B: item 8 (stealth)
        if (s & 2) return true;                                               // 0x3A69B8
        return (s & 0x80000044000ULL) == 0x4000 && !box_ok;                   // 0x3A69C0..0x3A69ED: box
    };
    auto in_cone = reinterpret_cast<int (*)(unsigned char*, float*)>(g_base + 0x3A6F40);
    bool i1 = !hidden(s1, w1) && in_cone(cone, a) != 0, i2 = !hidden(s2, w2) && in_cone(cone, b) != 0;
    if (i1 && i2) {   // both in the cone: line of sight decides (0x3A6A2C)
        auto ray = reinterpret_cast<int (*)(uint32_t, void*, float*, int, int, int)>(g_base + 0xBB720);
        uint32_t map = *reinterpret_cast<uint32_t*>(cone + 0x48);
        bool v1 = ray(map, eye, a, 0xF, 0x10000, 0x10000) == 0, v2 = ray(map, eye, b, 0xF, 0x10000, 0x10000) == 0;
        if (v1 != v2) { i1 = v1; i2 = v2; }
    }
    if (i1 != i2) return i2 ? 2 : 1;
    float e[3]; std::memcpy(e, eye, 12);
    auto d2 = [&](const float* q) { float x = q[0] - e[0], y = q[1] - e[1], z = q[2] - e[2]; return x * x + y * y + z * z; };
    return d2(b) < d2(a) ? 2 : 1;
}
// sim values only (tick, sensor position, chosen player, seen bit), so host and guest logs diff clean
void sensor_log(int i, unsigned char* actor, unsigned char* cone, int who, bool seen) {
    uint8_t now = static_cast<uint8_t>(who | (seen ? 4 : 0));
    auto it = g_sensor_last.find(actor);
    if (it != g_sensor_last.end() && it->second == now) return;
    g_sensor_last[actor] = now;
    if (g_sensor_logs >= 300) return;
    ++g_sensor_logs;
    float e[3] = {0, 0, 0};
    if (auto* eye = *reinterpret_cast<float**>(cone); reinterpret_cast<uintptr_t>(eye) >= 0x10000) std::memcpy(e, eye, 12);
    logf("guards: sensor %s (%06X) at (%d %d %d): P%d chosen, %s, tick %u", kSensorTypes[i].name, kSensorTypes[i].rva, static_cast<int>(e[0]),
         static_cast<int>(e[1]), static_cast<int>(e[2]), who, seen ? "sees the player" : "sees no player", g_ls_T);
}
void sensor_update(int i, unsigned char* actor) {
    auto& h = g_sensor_hooks[i];
    if (!g_sensor_near || !g_guard_near || !g_guard_view || !g_p2 || g_p2_updating || g_p2h_active || g_p2_swapped || g_guard_x || g_missile_x) {
        h.call<void>(actor);
        return;
    }
    ++g_sensor_calls[i];
    unsigned char* cone = actor + kSensorTypes[i].cone;
    if (!g_sensor_logged[i]) {   // once per type: the eye, the target the ctor set, the map
        g_sensor_logged[i] = true;
        auto* eye = *reinterpret_cast<float**>(cone);
        float e[3] = {0, 0, 0}; if (reinterpret_cast<uintptr_t>(eye) >= 0x10000) std::memcpy(e, eye, 12);
        logf("guards: sensor %s (%06X) first update: eye actor%+lld (%.0f %.0f %.0f), target %s, map %X, tick %u", kSensorTypes[i].name, kSensorTypes[i].rva,
             eye ? static_cast<long long>(reinterpret_cast<unsigned char*>(eye) - actor) : 0LL, e[0], e[1], e[2],
             *reinterpret_cast<unsigned char**>(cone + 8) == g_base + 0x16E9B00 ? "0x16E9B00" : "other", *reinterpret_cast<uint32_t*>(cone + 0x48), g_ls_T);
    }
    int who = sensor_pick(cone);
    if (who == 2) {
        ++g_sensor_p2[i];
        g_guard_p1w = at<unsigned char*>(kPlayerWorkRva);
        guard_view_xchg(true); g_guard_x = true; g_guard_x_full = true;
    }
    h.call<void>(actor);
    if (who == 2) { g_guard_x = false; guard_view_xchg(true); g_guard_x_full = false; }
    // INFERRED: an actor is not freed inside its own update (as the guards' records)
    bool seen = (*reinterpret_cast<uint32_t*>(cone + 0x4C) & 1) != 0;
    if (seen) ++g_sensor_seen[i][who];
    sensor_log(i, actor, cone, who, seen);
}
template <int I> void hooked_sensor(unsigned char* actor) { sensor_update(I, actor); }
template <int... I> constexpr std::array<void (*)(unsigned char*), sizeof...(I)> sensor_fns(std::integer_sequence<int, I...>) { return {&hooked_sensor<I>...}; }
constexpr auto kSensorFns = sensor_fns(std::make_integer_sequence<int, kSensorTypeCount>{});

// ---- claymores: the other player's contact handled like the live player's (claymorep2 1, default on)
// The claymore (#78D685, update 0x4B7420) contact callback 0x4B7E00 (registered at 0x4B866D by
// 0x4B8520) tests the collider's id [rdx+0xE8] against the live control's [[0x1552088]+0x50]; for that
// player it ignores the contact (0x4B7E76: clears the hit masks) when [[0x949340]+0x102] != 0 or status
// [0x1552098] & 0x2000 (INFERRED crawling), else (and for anything else) it takes 0x4B7EB5: a ray toward
// the collider, then the trigger. P2's control never matched, so P2 always took the "anything else" path.
// A mid hook at 0x4B7E4D (rax = the live control, rdx = the collider) sends the other player's control
// down the same branch the live player's takes, with the other player's status. "The other": P2's saved
// copy outside the swaps, P1's (g_p1_saved) inside P2's update, and the saved copy inside a guard or
// sensor exchange (it holds P1's then; with guardview 0 only the status is exchanged, so P2's is live).
// Pointer and id values of sim state only; the two branch targets do not read rax.
bool g_clay_p2 = true;                               // sim setting "claymorep2"
SafetyHookMid g_clay_mid;
uint64_t g_clay_hits = 0, g_clay_skips = 0;
int g_clay_logs = 0;
void clay_mid(SafetyHookContext& c) {
    if (!g_clay_p2 || !g_p2 || !c.rax || !c.rdx) return;
    uint32_t id = *reinterpret_cast<uint32_t*>(c.rdx + 0xE8);
    if (id == *reinterpret_cast<uint32_t*>(c.rax + 0x50)) return;   // the live player: the game's own path
    size_t oc = saved_offset(0x1552088), os = saved_offset(0x1552098);
    if (oc == SIZE_MAX || os == SIZE_MAX) return;
    const Saved& o = g_p2_swapped ? g_p1_saved : g_p2_saved;
    unsigned char* ctl; uint64_t st;
    std::memcpy(&ctl, o.globals + oc, 8); std::memcpy(&st, o.globals + os, 8);
    if (g_guard_x && !g_guard_x_full) st = at<uint64_t>(0x1552098);   // guardview 0 exchange: the control stays, the status is P2's live
    if (reinterpret_cast<uintptr_t>(ctl) < 0x10000 || id != *reinterpret_cast<uint32_t*>(ctl + 0x50)) return;
    auto* sb = at<unsigned char*>(0x949340);
    bool skip = (sb && *reinterpret_cast<int16_t*>(sb + 0x102) != 0) || (st & 0x2000);
    ++g_clay_hits; if (skip) ++g_clay_skips;
    if (g_clay_logs < 100) {
        ++g_clay_logs;
        float p[3]; std::memcpy(p, reinterpret_cast<unsigned char*>(c.rdx) + 0x60, 12);
        logf("claymore: other player's contact at (%d %d %d), status %llX: %s, tick %u", static_cast<int>(p[0]), static_cast<int>(p[1]), static_cast<int>(p[2]),
             static_cast<unsigned long long>(st), skip ? "ignored (0x4B7E76)" : "ray and trigger (0x4B7EB5)", g_ls_T);
    }
    c.rip = reinterpret_cast<uintptr_t>(g_base + (skip ? 0x4B7E76 : 0x4B7EB5));
}
Value claymore_value() {
    Value v = Value::object();
    v.set("p2", g_clay_p2); v.set("hooked", static_cast<bool>(g_clay_mid));
    v.set("hits", static_cast<double>(g_clay_hits)); v.set("ignored", static_cast<double>(g_clay_skips));
    v.set("triggered", static_cast<double>(g_clay_hits - g_clay_skips));
    return v;
}

// Hold-ups (guardhold 1, default on; acts with guardnear). Raising a gun makes a type-3 noise at the
// player (0x6B500 from 0x51ECE3 / 0x51BD2D / 0x51D52C; shared globals 0x17B4998 -> 0x17B4994 -> squad
// block +0x8C = 0x16C95BC, so P2's aim reaches the guards too). A guard is held up when that noise
// meets 0x15F800 ("aimed at me": W+0x214 <= 0x9C4, status [0x1552098] & 0x800, and
// |W+0x218 - [[0x1552088]+0x22]| >= 0x600 by 0xAEEE0) and line of sight (0x135050 case 3 at
// 0x13509A, 0x15BA10). W+0x214 / W+0x218 are the vision's distance and heading to its target
// [W+0x1F0] = &0x16E9B00 (0x15AF90: v = [[W+0x1F0]] - [[W+8]] at 0x15B003..0x15B04C, then 0x158B90(v)
// and 0x158AB0(v); target set by the ctor at 0x457AE5), run before the sense 0x16C370 in the same
// update. The sense sets W+0x330 |= 0x200 and the dispatcher enters action 5: 0x19EC10 sets the
// action mask W+0x334 = 0x200 ("held"; the next action's init replaces it, e.g. 0x100 at 0x19B162).
// While held (0x19DC50, sub-state W+0x3F8): 0x15F800 keeps it; seeing "the player" unaimed
// (W+0x21A == 3) sets W+0x410 & 0x20 and runs the timer (sub-states 3 -> 4 -> 0x12) or the instant
// break of 0x19D7B0 on partial sight, both ending in "!" (mode 8, 0x19B110); 0x19D8F0 (facings by
// 0xAEF00, weapon 0x576260 in {5,6,7}, byte 0x17DF7CC) leads to the front hold-up / shakedown
// (sub-states 0xE / 0x10 / 0x16). With the nearer-player rule alone, P2 walking in front of a guard
// P1 held became "the player" (seen, not aiming: timer, "!"), and P2's aim was tested with P1's
// facing. Now:
// - a held guard keeps the player whose view held it (g_hold_owner) and hands over only to the
//   other player aiming at it better (hold_score: in front > aiming > not); a dying holder's record
//   is dropped (the old rule then);
// - on a type-3 noise tick, when exactly one player aims at an unheld guard, that player's view is
//   used, so the one aiming starts the hold-up even when the other one is nearer.
// hold_score repeats the vision's sums with the game's own pure helpers (same binary and CRT on
// both copies) on sim values; it only steers which view the guard gets, the game still decides.
// The record changes only in guard updates (in actor order), is cleared at P2's spawn, at each
// epoch start and when P2 goes, and is never iterated; the fingerprint mixes each held guard's
// owner next to its position (the keys are per-copy addresses, never compared). A guard whose
// vision target is not 0x16E9B00 keeps the nearer-player rule.
bool g_guard_hold = true;
std::map<unsigned char*, uint8_t> g_hold_owner;   // guard actor -> 1 / 2: the player whose view holds it
uint64_t g_hold_starts = 0, g_hold_ends = 0, g_hold_handovers = 0, g_hold_kept = 0, g_hold_aimpicks = 0;
int g_hold_logs = 0;
int angdiff(int a, int b) { int d = (b - a) & 0xFFF; return d > 0x800 ? 0x1000 - d : d; }   // 0xAEEE0
// 0: not aiming at the guard; 1: 0x15F800 would pass with this player's view; 2: and the two face
// each other (|facing difference| > 0x538, the looser front test of 0x19D8F0 at 0x19D95D)
int hold_score(unsigned char* w, const unsigned char* pos /* the player's 0x16E9B00 */, uint64_t st, unsigned char* ctl) {
    auto* gc = *reinterpret_cast<unsigned char**>(w + 8);
    if (!(st & 0x800) || !pos || reinterpret_cast<uintptr_t>(ctl) < 0x10000 || reinterpret_cast<uintptr_t>(gc) < 0x10000) return 0;
    float p[4], g[4];
    std::memcpy(p, pos, 16); std::memcpy(g, gc, 16);
    alignas(16) float v[4] = {p[0] - g[0], p[1] - g[1], p[2] - g[2], p[3] - g[3]};   // 0x15B003..0x15B04C
    if (reinterpret_cast<int (*)(float*)>(g_base + 0x158B90)(v) > 0x9C4) return 0;
    int a = reinterpret_cast<int (*)(float*)>(g_base + 0x158AB0)(v);
    int pf = *reinterpret_cast<int16_t*>(ctl + 0x22), gf = *reinterpret_cast<int16_t*>(gc + 0x22);
    if (angdiff(a, pf) < 0x600) return 0;
    return angdiff(gf, pf) > 0x538 ? 2 : 1;
}
// sim values only (tick, guard position, sub-state, aim scores), so host and guest logs diff clean
void hold_log(int i, unsigned char* actor, unsigned char* w, const char* what, int who, int s1, int s2) {
    if (g_hold_logs >= 300) return;
    ++g_hold_logs;
    float p[3]; std::memcpy(p, actor + 0x60, 12);
    logf("guards: hold %s type %06X at (%d %d %d) P%d sub %d aim %d/%d tick %u", what, kGuardTypes[i].rva, static_cast<int>(p[0]), static_cast<int>(p[1]),
         static_cast<int>(p[2]), who, *reinterpret_cast<int32_t*>(w + 0x3F8), s1, s2, g_ls_T);
}

// Alert squad record (guardsquad 1, default on). The level-6 command actor (update 0x1338E0, ctor
// 0x137FB0, prio 16, before the guards at 48) keeps the squad's block in .data at 0x16C9530 (its
// [actor+0x38], set at 0x137611; every guard holds the same block as [W+0x490], set at 0x135A55).
// Each tick, after 0x136680, it copies "the player" into the block (0x13394E..0x133ABF): the nav
// address [0x17DF7F0] -> +0x4B0, the map [[0x1552088]+0xC4] -> +0x4F0 and the position vec4
// 0x16E9AE0 -> +0x4C0 when both low bytes of the nav address are equal, not 0xFF, and status bit
// 0x2000 is clear; +0x4A4 = 1 when neither byte is 0xFF; and when status & 0x3000 == 0x1000 the
// position snapped to a nav node instead (0xB4660(map, position + f[0x7262DC] up, -1), then the
// node table [[0x1688390]+8]). Alert and chase states take their move target from these fields
// (0x195C91: 0x161420 with +0x4C0 / +0x4F0; also 0x161400, 0x196705, 0x197636, 0x197FFD, 0x19F91A),
// with no sight gate: with guardnear alone a guard near P2 looked at P2 but ran to P1. The mod keeps
// P2's copy of the four fields: after each command update it applies the same rules to P2's saved
// globals (the snap call runs inside swap_in/swap_out, so whatever the nav lookup leaves in
// per-player scratch lands in P2's copy). Around a guard update whose target is P2 the fields are
// exchanged with P2's copy (what the guard writes to them stays with P2's). The copy starts as P1's
// fields at the first command update with P2 present, and is dropped when P2 goes, at P2's spawn and
// at each epoch start: the same events at the same tick on both copies. Left P1-based: the alert
// origin +0x480 (0x136D88, inside 0x136680) and the Plant squad director 0x4534B0.
constexpr uint32_t kSquadBlockRva = 0x16C9530;
struct SquadField { uint32_t off, size; };
constexpr SquadField kSquadFields[] = {{0x4A4, 4}, {0x4B0, 4}, {0x4C0, 0x10}, {0x4F0, 4}};   // valid, nav address, position, map
struct SquadRec { bool on; unsigned char f[0x1C]; };   // the fields in kSquadFields order
SquadRec g_squad{};
bool g_guard_squad = true;
uint64_t g_squad_updates = 0, g_squad_snaps = 0, g_squad_swaps = 0, g_squad_seeds = 0;
SafetyHookInline g_squad_hook;
void squad_reset() { g_squad.on = false; g_hold_owner.clear(); g_missile_owner.clear(); }   // also the hold-up and missile-watch owners (same events)
unsigned char* squad_field(uint32_t off) {
    size_t o = 0;
    for (auto& f : kSquadFields) { if (f.off == off) return g_squad.f + o; o += f.size; }
    return nullptr;
}
void squad_xchg(unsigned char* cmd) {
    size_t o = 0;
    for (auto& f : kSquadFields) { xchg_bytes(cmd + f.off, g_squad.f + o, f.size); o += f.size; }
}
// The nav-node snap of 0x1339EC..0x133ABF for P2: the lookup runs with P2's globals live.
void squad_snap() {
    swap_in(); g_p2h_active = true;
    auto* c = at<unsigned char*>(0x1552088);
    uint32_t map = c ? *reinterpret_cast<uint32_t*>(c + 0xC4) : 0;
    uint32_t r = 0;
    if (c) {
        alignas(16) float q[4];
        std::memcpy(q, g_base + 0x16E9AE0, 16);
        q[1] += at<float>(0x7262DC);
        r = reinterpret_cast<uint32_t (*)(uint32_t, float*, int)>(g_base + 0xB4660)(map, q, -1);
    }
    g_p2h_active = false; swap_out();
    if (!c) return;
    // map bit -> area index (the loop at 0x133A50: shift until bit 30 is set, at most 31)
    int idx = 0;
    for (uint32_t m = map; !(m & 0x40000000);) { m += m; if (++idx >= 0x1F) { idx = 0x1F; break; } }
    auto* tab = at<unsigned char*>(0x1688390);
    auto* areas = tab ? *reinterpret_cast<unsigned char**>(tab + 8) : nullptr;
    auto* nodes = areas ? *reinterpret_cast<unsigned char**>(areas + idx * 0x90 + 0x10) : nullptr;
    if (!nodes) return;
    auto* node = nodes + (r & 0xFF) * 0x40;
    unsigned char* pos = squad_field(0x4C0);
    std::memcpy(pos + 0, node + 0, 4); std::memcpy(pos + 4, node + 8, 4); std::memcpy(pos + 8, node + 4, 4);   // node +0 / +8 / +4 -> +0x4C0 / +0x4C4 / +0x4C8 (0x133A8E..0x133AA5); +0x4CC is kept
    std::memcpy(squad_field(0x4B0), &r, 4);
    std::memcpy(squad_field(0x4F0), &map, 4);
    ++g_squad_snaps;
}
void hooked_squad(unsigned char* actor) {
    g_squad_hook.call<void>(actor);
    if (!g_guard_squad || !g_guard_near || !g_p2) { g_squad.on = false; return; }
    if (g_p2_updating || g_p2h_active || g_p2_swapped) return;
    if (at<uint8_t>(0x17B49C4) & 0x20) return;   // the update's early-out (0x1338F8): no record refresh this tick
    auto* cmd = *reinterpret_cast<unsigned char**>(actor + 0x38);
    if (cmd != g_base + kSquadBlockRva) return;
    if (!g_squad.on) {   // P2's copy starts as P1's
        size_t o = 0;
        for (auto& f : kSquadFields) { std::memcpy(g_squad.f + o, cmd + f.off, f.size); o += f.size; }
        g_squad.on = true; ++g_squad_seeds;
    }
    auto* pe = p2_saved_global(0x17DF7F0); auto* ps = p2_saved_global(0x1552098); auto* pc = p2_saved_global(0x1552088); auto* pp = p2_saved_global(0x16E9AE0);
    if (!pe || !ps || !pc || !pp) return;
    uint32_t e; uint64_t st; unsigned char* c;
    std::memcpy(&e, pe, 4); std::memcpy(&st, ps, 8); std::memcpy(&c, pc, 8);
    uint32_t lo = e & 0xFF, hi = (e >> 8) & 0xFF;
    if (lo == hi && lo != 0xFF && !(st & 0x2000) && c) {
        std::memcpy(squad_field(0x4B0), &e, 4);
        std::memcpy(squad_field(0x4F0), c + 0xC4, 4);
        std::memcpy(squad_field(0x4C0), pp, 16);
    }
    uint32_t valid = (lo != 0xFF && hi != 0xFF) ? 1 : 0;
    std::memcpy(squad_field(0x4A4), &valid, 4);
    if ((st & 0x3000) == 0x1000) squad_snap();
    ++g_squad_updates;
}

void guard_update_inner(int i, unsigned char* actor) {
    auto& h = g_guard_hooks[i];
    if (!g_p2) g_hold_owner.clear();
    if (!g_guard_near || !g_p2 || g_p2_updating || g_p2h_active || g_p2_swapped) { h.call<void>(actor); return; }
    ++g_guard_calls; ++g_guard_t_calls[i];
    unsigned char* w = actor + kGuardTypes[i].woff;
    if (!g_guard_t_logged[i]) {   // once per type: is actor+0x60 the position the enemy chain uses ([[W+8]])?
        g_guard_t_logged[i] = true;
        auto* ctl = *reinterpret_cast<unsigned char**>(w + 8);
        float pa[3]; std::memcpy(pa, actor + 0x60, 12);
        float pc[3] = {0, 0, 0}; if (reinterpret_cast<uintptr_t>(ctl) > 0x10000) std::memcpy(pc, ctl, 12);
        logf("guards: type %06X first update: actor+0x60 (%.0f %.0f %.0f), [W+8] = actor%+lld, [[W+8]] (%.0f %.0f %.0f), squad block %s",
             kGuardTypes[i].rva, pa[0], pa[1], pa[2], ctl ? static_cast<long long>(ctl - actor) : 0LL, pc[0], pc[1], pc[2],
             *reinterpret_cast<unsigned char**>(w + 0x490) == g_base + kSquadBlockRva ? "0x16C9530" : "other");
    }
    float g[3], a[3], b[3];
    auto* p2pos = p2_saved_global(0x16E9AE0);
    if (!p2pos) { h.call<void>(actor); return; }
    std::memcpy(g, actor + 0x60, 12);
    std::memcpy(a, g_base + 0x16E9AE0, 12);
    std::memcpy(b, p2pos, 12);
    auto d2 = [&](const float* q) { float x = q[0] - g[0], y = q[1] - g[1], z = q[2] - g[2]; return x * x + y * y + z * z; };
    bool p1_out = (at<uint32_t>(0x1552098) & 0x8000) != 0, p2_out = p2_dying();
    bool near2 = !p2_out && (p1_out || d2(b) < d2(a));
    int who = near2 ? 2 : 1;
    // hold-ups (see "Hold-ups"): the holder's view while held, the aiming player's on a type-3 noise tick
    bool held = (*reinterpret_cast<uint32_t*>(w + 0x334) & 0x200) != 0;
    int s1 = 0, s2 = 0;
    if (g_guard_hold && *reinterpret_cast<unsigned char**>(w + 0x1F0) == g_base + 0x16E9B00) {
        if (held || at<int16_t>(kSquadBlockRva + 0x8C) == 3) {   // 0x16C95BC, as 0x135050 reads it
            uint64_t st2 = 0; unsigned char* c2 = nullptr;
            if (auto* q = p2_saved_global(0x1552098)) std::memcpy(&st2, q, 8);
            if (auto* q = p2_saved_global(0x1552088)) std::memcpy(&c2, q, 8);
            if (!g_guard_view) c2 = at<unsigned char*>(0x1552088);   // guardview 0: the update keeps P1's control (facing for 0x15F800 / 0x19D8F0), so score P2 with it
            if (!p1_out) s1 = hold_score(w, g_base + 0x16E9B00, at<uint64_t>(0x1552098), at<unsigned char*>(0x1552088));
            if (!p2_out) s2 = hold_score(w, p2_saved_global(0x16E9B00), st2, c2);
        }
        if (held) {
            auto it = g_hold_owner.find(actor);
            int o = it == g_hold_owner.end() ? 0 : it->second;
            if ((o == 1 && p1_out) || (o == 2 && p2_out)) o = 0;   // the holder is down: the old rule
            if (o && (o == 1 ? s1 : s2) == 0 && o != (near2 ? 2 : 1)) o = 0;   // the holder neither aims nor is nearer: the old rule
            if (!o) { if (s1 != s2) who = s1 > s2 ? 1 : 2; }       // no record (epoch start, P2 just came): the better aim, else the nearer
            else {
                int so = o == 1 ? s1 : s2, sx = o == 1 ? s2 : s1;
                who = sx > so ? 3 - o : o;                          // hand over only to a better aim (front > aiming > none)
                if (who != o) ++g_hold_handovers;
                else if (who != (near2 ? 2 : 1)) ++g_hold_kept;
            }
        } else if ((s1 > 0) != (s2 > 0)) {   // the noise tick: exactly one player aims at this guard
            int aim = s1 > 0 ? 1 : 2;
            if (aim != who) ++g_hold_aimpicks;
            who = aim;
        }
    }
    bool x = who == 2, full = x && g_guard_view;
    bool sq = x && g_guard_squad && g_squad.on && *reinterpret_cast<unsigned char**>(w + 0x490) == g_base + kSquadBlockRva;
    if (x) {
        ++g_guard_p2; ++g_guard_t_p2[i];
        g_guard_p1w = at<unsigned char*>(kPlayerWorkRva);
        guard_view_xchg(full); g_guard_x = true; g_guard_x_full = full;
        if (sq) { squad_xchg(g_base + kSquadBlockRva); ++g_squad_swaps; ++g_guard_t_squad[i]; }
    }
    h.call<void>(actor);
    if (x) {
        if (sq) squad_xchg(g_base + kSquadBlockRva);
        g_guard_x = false; guard_view_xchg(full); g_guard_x_full = false;
    }
    if (g_guard_hold) {   // INFERRED: an actor is not freed inside its own update (they die through the manager)
        bool now = (*reinterpret_cast<uint32_t*>(w + 0x334) & 0x200) != 0;
        auto it = g_hold_owner.find(actor);
        if (now) {
            if (it == g_hold_owner.end()) { hold_log(i, actor, w, "start", who, s1, s2); ++g_hold_starts; g_hold_owner[actor] = static_cast<uint8_t>(who); }
            else if (it->second != who) { hold_log(i, actor, w, "handover", who, s1, s2); it->second = static_cast<uint8_t>(who); }
        } else if (it != g_hold_owner.end()) { hold_log(i, actor, w, "end", it->second, s1, s2); ++g_hold_ends; g_hold_owner.erase(it); }
    }
}
// The missile view (see "Guards notice P2's missile") around the update above: P2's missile view
// exchanged in when missile_pick says so, then the owner record kept while the guard watches.
void guard_update(int i, unsigned char* actor) {
    unsigned char* w = actor + kGuardTypes[i].woff;
    bool on = g_guard_missile && g_guard_near && g_p2 && !g_p2_updating && !g_p2h_active && !g_p2_swapped && guard_sees_missiles(i);
    int mo = on ? missile_pick(actor, w) : 1;
    if (mo == 2) { missile_view_xchg(); g_missile_x = true; ++g_missile_xchgs; }
    guard_update_inner(i, actor);
    if (mo == 2) { g_missile_x = false; missile_view_xchg(); }
    if (!g_p2) { g_missile_owner.clear(); return; }
    if (!on) return;
    auto it = g_missile_owner.find(actor);   // INFERRED: an actor is not freed inside its own update (as the hold-up record)
    if (missile_watching(w)) {
        auto* rec = *reinterpret_cast<unsigned char**>(w + 0x498);
        if (it == g_missile_owner.end() && rec && rec[0x3F] == 2) { g_missile_owner[actor] = static_cast<uint8_t>(mo); ++g_missile_watch[mo]; }
    } else if (it != g_missile_owner.end()) g_missile_owner.erase(it);
}
template <int I> void hooked_guard(unsigned char* actor) { guard_update(I, actor); }
template <int... I> constexpr std::array<void (*)(unsigned char*), sizeof...(I)> guard_fns(std::integer_sequence<int, I...>) { return {&hooked_guard<I>...}; }
constexpr auto kGuardFns = guard_fns(std::make_integer_sequence<int, kGuardTypeCount>{});
Value guards_value() {
    Value v = Value::object();
    v.set("near", g_guard_near); v.set("squad", g_guard_squad); v.set("view", g_guard_view); v.set("hold", g_guard_hold);
    v.set("holdStarts", static_cast<double>(g_hold_starts)); v.set("holdEnds", static_cast<double>(g_hold_ends));
    v.set("holdHandovers", static_cast<double>(g_hold_handovers)); v.set("holdKept", static_cast<double>(g_hold_kept));
    v.set("holdAimPicks", static_cast<double>(g_hold_aimpicks)); v.set("holdOwners", static_cast<double>(g_hold_owner.size()));
    v.set("nested", static_cast<double>(g_guard_nested));
    v.set("missile", g_guard_missile); v.set("missileXchgs", static_cast<double>(g_missile_xchgs)); v.set("missileOwners", static_cast<double>(g_missile_owner.size()));
    v.set("missileWatchP1", static_cast<double>(g_missile_watch[1])); v.set("missileWatchP2", static_cast<double>(g_missile_watch[2]));
    v.set("camMissile", g_cam_missile); v.set("camMissileHits", static_cast<double>(g_cam_missile_hits)); v.set("camMissileHooked", g_cammsl_mid[0] && g_cammsl_mid[1]);
    v.set("calls", static_cast<double>(g_guard_calls)); v.set("p2", static_cast<double>(g_guard_p2));
    v.set("squadOn", g_squad.on); v.set("squadSeeds", static_cast<double>(g_squad_seeds)); v.set("squadUpdates", static_cast<double>(g_squad_updates));
    v.set("squadSnaps", static_cast<double>(g_squad_snaps)); v.set("squadSwaps", static_cast<double>(g_squad_swaps));
    {   // the status words the guards write (bit 46 = spotted) and the alert phase (state block +0x11A)
        char b[24];
        std::snprintf(b, sizeof b, "%016llX", static_cast<unsigned long long>(at<uint64_t>(0x1552098))); v.set("p1Status", std::string(b));
        uint64_t s2 = 0; if (auto* q = p2_saved_global(0x1552098)) std::memcpy(&s2, q, 8);
        std::snprintf(b, sizeof b, "%016llX", static_cast<unsigned long long>(s2)); v.set("p2Status", std::string(b));
        if (auto* blk = state_block()) v.set("alertPhase", static_cast<double>(*reinterpret_cast<uint16_t*>(blk + 0x11A)));
    }
    if (g_squad.on) {
        float p[4]; std::memcpy(p, squad_field(0x4C0), 16);
        Value q = Value::array(); for (int k = 0; k < 3; ++k) q.push(Value(static_cast<double>(p[k])));
        v.set("squadP2Pos", q);
        if (g_base) { float c[4]; std::memcpy(c, g_base + kSquadBlockRva + 0x4C0, 16); Value r = Value::array(); for (int k = 0; k < 3; ++k) r.push(Value(static_cast<double>(c[k]))); v.set("squadP1Pos", r); }
    }
    Value t = Value::array();
    for (int i = 0; i < kGuardTypeCount; ++i) {
        Value e = Value::object();
        char b[16]; std::snprintf(b, sizeof b, "%06X", kGuardTypes[i].rva); e.set("update", std::string(b));
        e.set("hooked", static_cast<bool>(g_guard_hooks[i]));
        e.set("calls", static_cast<double>(g_guard_t_calls[i])); e.set("p2", static_cast<double>(g_guard_t_p2[i])); e.set("squad", static_cast<double>(g_guard_t_squad[i]));
        t.push(e);
    }
    v.set("types", t);
    // sensornear: per sensor update type, calls (with P2 present), P2 chosen, updates ending with the
    // player seen (cone +0x4C bit 1) while P1 / P2 was chosen
    v.set("sensorNear", g_sensor_near); v.set("sensorHooked", sensor_hooked());
    uint64_t sc = 0, sp = 0;
    Value st = Value::array();
    for (int i = 0; i < kSensorTypeCount; ++i) {
        Value e = Value::object();
        char b[16]; std::snprintf(b, sizeof b, "%06X", kSensorTypes[i].rva); e.set("update", std::string(b)); e.set("name", std::string(kSensorTypes[i].name));
        e.set("hooked", static_cast<bool>(g_sensor_hooks[i]));
        e.set("calls", static_cast<double>(g_sensor_calls[i])); e.set("p2", static_cast<double>(g_sensor_p2[i]));
        e.set("p1Seen", static_cast<double>(g_sensor_seen[i][1])); e.set("p2Seen", static_cast<double>(g_sensor_seen[i][2]));
        sc += g_sensor_calls[i]; sp += g_sensor_p2[i];
        st.push(e);
    }
    v.set("sensorCalls", static_cast<double>(sc)); v.set("sensorP2", static_cast<double>(sp));
    v.set("sensors", st);
    return v;
}

// The first-person entry/exit read and write the camera director's slot-0 state directly
// ([0x1540C40] + 0xA60/0xA62: the view angles the player turns to on entry; + 0xC08: slot 0's view
// function, set on exit). While P2's update runs these three accesses are moved to slot 1's block
// (+0xBD0), so P2 faces P2's camera and P2's exit does not change P1's view.
SafetyHookMid g_fp_mid[3];
void fp_slot_mid(SafetyHookContext& ctx) {
    if (g_p2_updating && g_cam_twin && ctx.rax == reinterpret_cast<uintptr_t>(at<unsigned char*>(0x1540C40))) ctx.rax += 0xBD0;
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
bool g_scene_hold = true;
extern bool g_r2_probe;
extern bool g_save_dry;   // config "scenehold 0|1": P2 sits out scripted scenes (scene_tick)
extern bool g_save_keep;   // config "savekeep 0|1": keep the body of this copy's own saves for a resync or rejoin (hooked_sv8)
int g_p2_rooms = 1;   // config "p2rooms 0|1|2": the guest draws P2's rooms (2: all loaded rooms, diagnostic)
uint32_t g_p2_rooms_last = 0;
bool g_view_fold = true;   // guest: draw the main screen as view 1 (P2's per-view hides), see hooked_render
SafetyHookInline g_slotview_hook;
// Slot 1's view setup inside the director (both copies) ends by making slot 1's camera the game's
// current camera (0x014090) and writes other shared view state; afterwards the game would see P2's
// camera as "the" camera for the rest of the tick (P1's first-person exit then stalled). Shared state
// it changes is put back; only slot 1's own data stays. The ranges are learned by diffing all of .data
// around the call for the first frames (config "slot1learn N", default 30), then saved/restored.
int g_s1_learn = 30;
std::vector<uint32_t> g_s1_full;
std::vector<std::pair<uint32_t, uint32_t>> g_s1_ranges;
std::vector<unsigned char> g_s1_saved;
bool s1_own(uint32_t rva) {   // slot 1's own data: its view block, its per-slot words
    if (rva >= 0x15522A0 + 0x530 && rva < 0x15522A0 + 2 * 0x530) return true;
    for (uint32_t base : {0x1540C48u, 0x1540C58u, 0x1540DE8u, 0x1540DF0u, 0x17B3CF0u, 0x17B4960u})
        if (rva == base + 4) return true;
    return false;
}
void s1_add(uint32_t off) {
    off &= ~15u;
    for (auto& r : g_s1_ranges) if (off >= r.first && off < r.first + r.second) return;
    for (auto& r : g_s1_ranges) if (off == r.first + r.second) { r.second += 16; return; }
    g_s1_ranges.emplace_back(off, 16);
}
uint64_t hooked_slotview(int slot, unsigned char* interp, unsigned char* chosen, unsigned char* st, uint64_t x) {
    if (slot != 1 || !g_cam_twin) return g_slotview_hook.call<uint64_t>(slot, interp, chosen, st, x);
    auto* data = g_base + kDataRva;
    if (g_s1_learn > 0) {
        g_s1_full.resize(kDataSize / 4);
        std::memcpy(g_s1_full.data(), data, g_s1_full.size() * 4);
        uint64_t r = g_slotview_hook.call<uint64_t>(slot, interp, chosen, st, x);
        auto* live = reinterpret_cast<const uint32_t*>(data);
        for (size_t i = 0; i < g_s1_full.size(); ++i)
            if (live[i] != g_s1_full[i] && !s1_own(kDataRva + static_cast<uint32_t>(i * 4))) s1_add(static_cast<uint32_t>(i * 4));
        for (auto& rg : g_s1_ranges)
            for (uint32_t o = rg.first; o < rg.first + rg.second; o += 4)
                if (!s1_own(kDataRva + o)) std::memcpy(data + o, reinterpret_cast<unsigned char*>(g_s1_full.data()) + o, 4);
        if (--g_s1_learn == 0) {
            std::string l; char b[32]; size_t tot = 0;
            for (auto& rg : g_s1_ranges) { std::snprintf(b, sizeof b, " %06X+%X", kDataRva + rg.first, rg.second); l += b; tot += rg.second; }
            logf("camtwin: slot 1 view setup writes %zu shared ranges, %zu bytes:%s", g_s1_ranges.size(), tot, l.c_str());
            g_s1_full.clear(); g_s1_full.shrink_to_fit();
        }
        return r;
    }
    size_t n = 0; for (auto& rg : g_s1_ranges) n += rg.second;
    g_s1_saved.resize(n); n = 0;
    for (auto& rg : g_s1_ranges) { std::memcpy(g_s1_saved.data() + n, data + rg.first, rg.second); n += rg.second; }
    uint64_t r = g_slotview_hook.call<uint64_t>(slot, interp, chosen, st, x);
    n = 0;
    for (auto& rg : g_s1_ranges) {
        for (uint32_t o = 0; o < rg.second; o += 4)
            if (!s1_own(kDataRva + rg.first + o)) std::memcpy(data + rg.first + o, g_s1_saved.data() + n + o, 4);
        n += rg.second;
    }
    return r;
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
// What the view setup writes depends on the area's camera: learned on the Plant roof 15521C0+40
// 1552280+340 17D75C0+80; in w01a also AA9F40+40 17D72C0+40; on the Tanker deck also 1540DC0+40
// 17D5680+80 (left in place, the deck's game camera moved on the guest and the camera-relative rain
// spawned other particles: the copies split). So every frame a small set of candidate regions
// around all of those is compared before / after the setup and the changed 64-byte granules are
// put back after the draw; every 64th frame the whole .data is compared too, and a changed granule
// outside the candidates becomes a candidate (logged).
void rv_default_ranges() {
    if (!g_rv_ranges.empty()) return;
    g_rv_ranges = {{0xAA9E00 - kDataRva, 0x400}, {0x1540C00 - kDataRva, 0x400}, {0x1552100 - kDataRva, 0x600},
                   {0x17D5600 - kDataRva, 0x200}, {0x17D7200 - kDataRva, 0x500}};
}
uint64_t g_rv_frames = 0;
void rv_add_range(uint32_t off) {
    off &= ~63u;
    for (auto& r : g_rv_ranges) if (off >= r.first && off < r.first + r.second) return;
    for (auto& r : g_rv_ranges) if (off == r.first + r.second) { r.second += 64; return; }
    g_rv_ranges.emplace_back(off, 64);
}
// Safety net before each draw step: a drawable whose callback is not executable code in a loaded
// module has been freed (its memory reused); drop it from its array instead of calling into it.
// Code in other loaded modules counts: the Tanker's group 0x17B4CE8 holds the game's near-focus
// depth-of-field drawables (actor init 0x586C30, one each, queued once), whose +0x28 / +0x30
// MGSHDFix rewrites to a callback in MGSHDFix.asi. Dropping those only lost that effect on the guest
// (their owner's dequeue of a missing entry does nothing); they did not cause the guest crash of
// 2026-12-11, which came from P1's leaked group-1 drawables (one per P1 life ending, see "P1's
// leftover drawables"). The draw call 0x095410 calls [+0x30]([+0x28]) when +0x30 is set, else
// [+0x20]([+0x18]) when +0x20 is set (0x0954F5..0x0954FE) and then runs the packet list [+0x38]
// (0x940C0, when set): the check follows what will be called or read.
bool module_code(uint64_t a) {
    static std::vector<std::pair<uint64_t, uint64_t>> ok;   // code ranges already seen
    for (auto& r : ok) if (a >= r.first && a < r.second) return true;
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(a), &m) || !m) return false;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    if (!(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return false;
    ok.emplace_back(reinterpret_cast<uint64_t>(mi.BaseAddress), reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize);
    return true;
}
uint64_t g_bad_prims = 0;
void prims_sanitize() {
    auto* sentinel = g_base + 0x16511B0;
    auto* e = *reinterpret_cast<unsigned char**>(g_base + 0x1651188);
    auto lo = reinterpret_cast<uint64_t>(g_base) + 0x1000, hi = reinterpret_cast<uint64_t>(g_base) + 0x722000;
    unsigned char *ok_lo = nullptr, *ok_hi = nullptr;
    for (int k = 0; e && e != sentinel && k < 4096; ++k, e = *reinterpret_cast<unsigned char**>(e + 8)) {
        // only groups drawn by 0x095410, which calls each drawable's +0x30 or +0x20
        if (*reinterpret_cast<unsigned char**>(e + 0x28) != g_base + 0x095410) continue;
        auto* grp = *reinterpret_cast<unsigned char**>(e + 0x20);
        if (!grp) continue;
        int n = *reinterpret_cast<int*>(grp + 4);
        auto** arr = *reinterpret_cast<unsigned char***>(grp + 8);
        if (!arr || n <= 0 || n > 100000) continue;
        if (readable_span(reinterpret_cast<unsigned char*>(arr), static_cast<size_t>(n) * 8) < static_cast<size_t>(n) * 8) continue;
        auto code = [&](uint64_t a) { return (a >= lo && a < hi) || module_code(a); };
        int w = 0;
        for (int i = 0; i < n; ++i) {
            auto* d = arr[i];
            uint64_t c30 = 0, c20 = 0, p38 = 0;
            const char* why = nullptr;
            // readable_span per drawable (+0..+0x40), skipped inside the last region found readable (this pass only)
            bool rd = d >= ok_lo && d + 0x40 <= ok_hi;
            if (!rd && readable_span(d, 0x40) == 0x40) {
                MEMORY_BASIC_INFORMATION mi{};
                if (VirtualQuery(d, &mi, sizeof mi)) { ok_lo = static_cast<unsigned char*>(mi.BaseAddress); ok_hi = ok_lo + mi.RegionSize; }
                rd = true;
            }
            if (!rd) why = "not readable";
            else {
                std::memcpy(&c30, d + 0x30, 8); std::memcpy(&c20, d + 0x20, 8); std::memcpy(&p38, d + 0x38, 8);
                if (c30) { if (!code(c30)) why = "+0x30"; }
                else if (c20 && !code(c20)) why = "+0x20 (+0x30 is 0)";   // 0x0954F5 skips a null +0x20
                else if (p38 && mem_readable(p38) < 8) why = "+0x38 (+0x30 is 0)";
            }
            if (why) {
                if (++g_bad_prims <= 20) logf("draw safety: dropped drawable %p from group %p: %s failed (+0x30 %llX, +0x20 %llX, +0x38 %llX)", static_cast<void*>(d), static_cast<void*>(grp), why,
                                              static_cast<unsigned long long>(c30), static_cast<unsigned long long>(c20), static_cast<unsigned long long>(p38));
                continue;
            }
            arr[w++] = d;
        }
        *reinterpret_cast<int*>(grp + 4) = w;
    }
}

void lobby_draw();
uint64_t g_render_rng2_changed = 0;   // frames whose draw changed the effect RNG (diagnostic)

// ---- camera viewfinder per screen ----------------------------------------------------------------
// The viewfinder (HUD actor 0x4A3E20) builds its frame as a UI layout for view 0 (0x4A4E56:
// 0x11F5F0(id, view 0)); the UI manager [0x16C9370] (update 0x126E00) writes each element's commands
// into the chain of its view word +0x34, and chain n is drawn only in view n's pass (0x095410 skips a
// prim with 0x10 << view). The guest draws P2's screen as view 1, so P2's frame was in chain 0: drawn
// on the host, never on the guest. While the UI manager runs, P2's viewfinder elements are given
// view 1 (and block 1's viewport the size of block 0's: block 1 is the picture-in-picture box), then
// put back. The film slots and counter text are view-4 prims drawn on every screen: around each
// copy's draw, the other player's are hidden (flags | 0x1F0).
// The other item HUDs build their layouts the same way (0x11F5F0(id, view 0)) and keep the layout
// slot in the actor: the PSG-1 scope HUD (update 0x4E6F10, 'psg' layout made at 0x4E71AB, slot +0x70),
// the Stinger lock-on HUD (0x49FE70, 'stg' at 0x4A18BA, +0x7D0), the thermal goggle HUD (0x71A590,
// 'tgl' at 0x71ABCD, +0x58) and the NVG HUD (0x71B330, 'ngl' at 0x71B67C, +0x58). P2's are relabelled
// with the viewfinder's.
// The Nikita missile-view HUD too (update 0x4F8DF0, made by 0x4F97C0 in the launcher's init at
// 0x4B95D6 as the launcher's child, so P2's is adopted with P2's weapon tree): the green frame,
// reticle and numbers, layout 0x1C5D4 made at 0x4F983C (slot +0x58), shown while its player's
// [0x17B4974] bit 2 is clear (0x4F8E30; the launcher clears it when it fires). P2's was drawn on
// the host's screen while P2's missile flew and never on the guest's.
// Config "itemscreens 0": the old per-screen drawing of the item HUDs (no prim hiding, no thermal bit
// override, no layout relabel except the camera viewfinder's). Drawing only, so each copy its own. The
// camera-slot, Stinger and goggles hooks stay: they act inside P2's simulation.
bool g_item_screens = true;
struct HudLayout { uint32_t upd, slot_off; };
constexpr HudLayout kHudLayouts[] = {{0x4A3E20, 0x58}, {0x4E6F10, 0x70}, {0x49FE70, 0x7D0}, {0x71A590, 0x58}, {0x71B330, 0x58}, {0x4F8DF0, 0x58}};
SafetyHookInline g_uimgr_hook;
std::vector<std::pair<unsigned char*, uint32_t>> p2_layout_huds() {   // (actor, offset of its layout slot)
    std::vector<std::pair<unsigned char*, uint32_t>> v;
    for (auto& [a, upd] : g_p2h_orig)
        for (auto& h : kHudLayouts) {
            if (!g_item_screens && h.upd != 0x4A3E20) continue;
            if (upd == reinterpret_cast<uint64_t>(g_base + h.upd)) v.emplace_back(a, h.slot_off);
        }
    return v;
}
void hooked_uimgr(unsigned char* mgr) {
    bool relabel = g_p2 && g_ls_role && (g_ls_role == 1 || (g_cam_view_p2 && g_view_fold));
    std::vector<std::pair<uint16_t*, uint16_t>> saved;
    uint32_t vp[2] = {};
    if (relabel) {
        auto* lm = at<unsigned char*>(0x1699328);
        for (auto& [a, slot_off] : p2_layout_huds()) {
            int slot = *reinterpret_cast<int32_t*>(a + slot_off);
            if (!lm || slot < 0 || slot >= 32) continue;
            auto* lay = *reinterpret_cast<unsigned char**>(lm + 0x58 + slot * 8);
            if (!lay) continue;
            int n = *reinterpret_cast<int32_t*>(lay + 0x50);
            auto* nodes = *reinterpret_cast<unsigned char**>(lay + 0x58);
            for (int i = 0; nodes && i < n && i < 512; ++i) {
                auto* e = *reinterpret_cast<unsigned char**>(nodes + i * 0x68 + 8);
                if (!e) continue;
                auto* w = reinterpret_cast<uint16_t*>(e + 0x34);
                saved.emplace_back(w, *w); *w = 1;
            }
        }
        if (!saved.empty()) {
            vp[0] = at<uint32_t>(0x1552AF8); vp[1] = at<uint32_t>(0x1552AFC);
            at<uint32_t>(0x1552AF8) = at<uint32_t>(0x15525C8); at<uint32_t>(0x1552AFC) = at<uint32_t>(0x15525CC);
        }
    }
    g_uimgr_hook.call<void>(mgr);
    for (auto& [w, old] : saved) *w = old;
    if (!saved.empty()) { at<uint32_t>(0x1552AF8) = vp[0]; at<uint32_t>(0x1552AFC) = vp[1]; }
}
// The other player's viewfinder text and film-slot prims, hidden around this copy's draw.
std::vector<std::pair<uint32_t*, uint32_t>> vf_hide_other() {
    std::vector<std::pair<uint32_t*, uint32_t>> out;
    if (!g_p2 || !g_ls_role) return out;
    auto hide = [&](unsigned char* prim) { if (!prim) return; auto* f = reinterpret_cast<uint32_t*>(prim); out.emplace_back(f, *f); *f |= 0x1F0; };
    auto text_prim = [](unsigned char* hud) -> unsigned char* { auto* t = *reinterpret_cast<unsigned char**>(hud + 0x140); return t ? *reinterpret_cast<unsigned char**>(t + 0x60) : nullptr; };
    if (g_ls_role == 1) {   // host: P2's
        for (auto& [a, upd] : g_p2h_orig) {
            if (upd == reinterpret_cast<uint64_t>(g_base + 0x4A3E20)) hide(text_prim(a));
            else if (upd == reinterpret_cast<uint64_t>(g_base + 0x1D3A20)) hide(*reinterpret_cast<unsigned char**>(a + 0x58));
        }
    } else {                // guest: P1's
        if (auto* b = at<unsigned char*>(0x16ECB08)) hide(*reinterpret_cast<unsigned char**>(b + 0x58));
        for (auto* a : all_actors())
            if (*reinterpret_cast<uint64_t*>(a + 8) == reinterpret_cast<uint64_t>(g_base + 0x4A3E20)) hide(text_prim(a));
    }
    return out;
}
// ---- item screen effects per screen -----------------------------------------------------------
// Prims (0x095410 draws a prim in view v when flags & (v == 4 ? 2 : 1) and not flags & (0x10 << v))
// that belong to one player's item and are drawn for view 0 only (flags 0xE1) or for view 4 (every
// screen):
// - PSG-1 scope overlay (actor [0x16ED100], per player): prim +0xB0, 0x94650(0xE1, 4) at 0x70E69A;
//   0x70ED20 hides / shows it with 0x10.
// - Goggle screen filter (actor at the goggles' +0xB0, made in the goggles' update 0x717A7E thermal /
//   0x717A8A NVG; init 0x71D1A0): prim +0x60 (0x945D0(0xE1, 4), draw callback 0x71D100) and its child
//   (0x71E320, at +0x58) prim +0x58 (0xE1, callback 0x71D7F0 with the palette). The thermal HUD's
//   own filter (+0x120, message path 0x71A60A) is left alone: its kill (0x71A658) leaves +0x120 set,
//   and the goggles' HUD is made with message id 0 (0x717C26), so INFERENCE: it never has one.
// - Line buffers of the goggle HUDs (0x77850(0x200, 0xE1, 4): thermal +0x138, NVG +0x128) and of the
//   Stinger lock-on HUD (+0x7E0, 0x4A1AFD: flags 2, view 4, outside the 0x78000000 game states): prim +0x60.
//   The Nikita missile HUD's (0x77850(0x500, 0xE1, 4) at 0x4F9887, +0xB0; its running state 0x4F98D0
//   draws the reticle and the two numbers into it): prim +0x60.
// So P2's filter, scope circle and goggle lines showed on the host (view 0) and never on the guest
// (view 1), and the Stinger's lines on both. Around each copy's draw: the other player's are hidden
// (flags | 0x1F0); this screen's player's view-0 prims that the game shows (no 0x10) are also shown
// in the view being drawn (the guest's main draw is view 1). Put back after the draw.
// Thermal heat rendering: the filter's init sets [0x15521CC] bit 0 (0x71D286, thermal only) and its
// die clears it (0x71D184); it is read only by the renderer (0x85406 in the draw entry 0x85400, model
// draw 0x99087, 0x992D3, 0x9BFDB, 0x9C42D, 0x9DFD8; zeroed by the renderer init 0x85744), so either
// player's goggles turned every screen's models into heat silhouettes. Around the draw the bit is set
// only when this screen's player has a thermal filter.
// The draw only builds commands (0x268A0): the port runs them a frame later in the level-0 actor
// 0x84C30 (0x84C79 -> 0x86090 -> 0x89570 / 0x89E60 -> 0xFA80 -> the command loop 0xDB30), outside
// 0x85400. MGSHDFix's thermal heat shading reads the bit there, at each indexed draw (with the
// object group's IR flag [objs+0x58] & 0x100 and the packet's +0x1B8), so with the game's own bit
// back in place the other screen still drew every IR-reacting model as a white heat silhouette.
// The bit this screen's draw was built with (g_ir_bit_built) is also put in place around 0x86090
// (hooked_cmdexec; render state only, put back after it).
int g_ir_bit_built = -1;   // -1: the game's own value (no per-screen choice made)
uint64_t real_update(unsigned char* a) {
    auto it = g_p2h_orig.find(a);
    return it != g_p2h_orig.end() ? it->second : *reinterpret_cast<uint64_t*>(a + 8);
}
bool is_upd(unsigned char* a, uint32_t rva) { return a && real_update(a) == reinterpret_cast<uint64_t>(g_base + rva); }
template <class F> void for_children(unsigned char* a, F f) {   // first child +0x38, next sibling +0x48 (0xA9470)
    int n = 0;
    for (auto* c = *reinterpret_cast<unsigned char**>(a + 0x38); c && n < 64; c = *reinterpret_cast<unsigned char**>(c + 0x48), ++n) f(c);
}
template <class T> T* field(unsigned char* a, uint32_t off) { return a ? *reinterpret_cast<T**>(a + off) : nullptr; }
// One player's item prims (see above); thermal = a thermal filter exists.
void item_prims(int who, std::vector<unsigned char*>& prims, bool& thermal) {
    thermal = false;
    unsigned char* work = who == 1 ? at<unsigned char*>(kPlayerWorkRva) : g_p2;
    auto add_filter = [&](unsigned char* f, bool therm) {
        if (!f) return;
        prims.push_back(field<unsigned char>(f, 0x60));
        if (auto* c = field<unsigned char>(f, 0x58)) prims.push_back(field<unsigned char>(c, 0x58));
        if (therm && *reinterpret_cast<int32_t*>(f + 0x68) == 0) thermal = true;
    };
    if (work) {
        if (auto* it = field<unsigned char>(work, 0xBC0); is_upd(it, 0x717A60)) {
            bool therm = *reinterpret_cast<int32_t*>(it + 0xB8) == 13;
            add_filter(field<unsigned char>(it, 0xB0), therm);
            for_children(it, [&](unsigned char* c) {
                if (is_upd(c, 0x71A590)) { if (auto* lb = field<unsigned char>(c, 0x138)) prims.push_back(field<unsigned char>(lb, 0x60)); }
                else if (is_upd(c, 0x71B330)) { if (auto* lb = field<unsigned char>(c, 0x128)) prims.push_back(field<unsigned char>(lb, 0x60)); }
            });
        }
        if (auto* wp = field<unsigned char>(work, 0xB98)) {
            bool stinger = is_upd(wp, 0x7151F0);
            for_children(wp, [&](unsigned char* c) {
                if (stinger && is_upd(c, 0x49FE70)) { if (auto* lb = field<unsigned char>(c, 0x7E0)) prims.push_back(field<unsigned char>(lb, 0x60)); }
                else if (is_upd(c, 0x4F8DF0)) { if (auto* lb = field<unsigned char>(c, 0xB0)) prims.push_back(field<unsigned char>(lb, 0x60)); }   // the Nikita launcher's HUD
            });
        }
    }
    unsigned char* ov = nullptr;
    if (who == 1) ov = at<unsigned char*>(0x16ED100);
    else if (auto* q = p2_saved_global(0x16ED100)) std::memcpy(&ov, q, 8);
    if (ov) prims.push_back(field<unsigned char>(ov, 0xB0));
}
// local: the player whose camera this draw shows (1 = slot 0 / P1, 2 = P2's slot-1 camera). A guest
// drawing P1's camera (camview 0, camtwin 0, or the camview fallback) is treated as the host is.
std::vector<std::pair<uint32_t*, uint32_t>> item_screen_fix(int draw_view, int local) {
    std::vector<std::pair<uint32_t*, uint32_t>> out;
    static bool p2_seen = false;
    if (g_p2) p2_seen = true;
    g_ir_bit_built = -1;
    if (!g_item_screens) return out;
    if (!g_p2) {   // P2 gone: its filter's die (0x71D184) may have cleared the shared bit while P1's filter lives
        if (!p2_seen) return out;   // never had a P2: the game's own drawing
        std::vector<unsigned char*> pr; bool th = false;
        item_prims(1, pr, th);   // not item_prims(2): p2_saved_global(0x16ED100) may be stale
        auto* tf = reinterpret_cast<uint32_t*>(g_base + 0x15521CC);
        uint32_t want = th ? (*tf | 1u) : (*tf & ~1u);
        if (want != *tf) { out.emplace_back(tf, *tf); *tf = want; }
        g_ir_bit_built = static_cast<int>(want & 1u);
        return out;
    }
    if (!g_ls_role) return out;
    bool therm_local = false;
    for (int who = 1; who <= 2; ++who) {
        std::vector<unsigned char*> prims; bool therm = false;
        item_prims(who, prims, therm);
        if (who == local) therm_local = therm;
        for (auto* p : prims) {
            if (!p) continue;
            auto* f = reinterpret_cast<uint32_t*>(p);
            uint32_t old = *f, nw = old;
            if (who != local) nw |= 0x1F0;
            else if (draw_view > 0 && draw_view < 4 && (old & 1) && !(old & 0x10)) nw &= ~(0x10u << draw_view);
            if (nw != old) { out.emplace_back(f, old); *f = nw; }
        }
    }
    auto* tf = reinterpret_cast<uint32_t*>(g_base + 0x15521CC);
    uint32_t want = therm_local ? (*tf | 1u) : (*tf & ~1u);
    if (want != *tf) { out.emplace_back(tf, *tf); *tf = want; }
    g_ir_bit_built = static_cast<int>(want & 1u);
    return out;
}
SafetyHookInline g_cmdexec_hook;
uint64_t hooked_cmdexec(uint64_t a, uint64_t b) {
    if (g_ir_bit_built < 0) return g_cmdexec_hook.call<uint64_t>(a, b);
    auto* tf = reinterpret_cast<uint32_t*>(g_base + 0x15521CC);
    uint32_t keep = *tf & 1u;
    *tf = (*tf & ~1u) | static_cast<uint32_t>(g_ir_bit_built);
    uint64_t r = g_cmdexec_hook.call<uint64_t>(a, b);
    *tf = (*tf & ~1u) | keep;
    return r;
}

// ---- radar per screen ----------------------------------------------------------------------------
// The radar (singleton [0x1699320], update 0x11BE30, init 0x11C360) takes what it shows from
// 0x11C1B0, called by the update (0x11BFDD) and the init (0x11C653), result kept in radar+0x79C.
// It reads shared words (menu status [0x1540050] | [0x1540054] & 0x704, [0x17DBC7C], radar+0x7B8,
// the options word [[0x949340]+6]: 4 radar off, 0x20 radar type 2), the player status [0x1552098]
// (bit 27 menu open; & 0x82 locker / first person with radar type 2 gives no map bits 0x1000E) and
// the equipped item [[0x17DF780]+0xBB4] (0x576240: 9 -> |0x14, 10 -> |0x20004; |0x40004 when map
// bit 2 is set). In the world tick those are P1's, so P1 in a locker (or in first person, or with a
// menu open) hid the map on the guest's screen too. 0x11C1B0 only reads: on the guest drawing P2's
// view it runs a second time with P2's status and work in place (put back right after).
// What the flags then change on the guest only, and why the tick stays the same as the host's:
// - [0x1540050] |= 0x800 (0x11C05A) when the result is not 0: P2's result is used only when it is
//   0 exactly when P1's is (otherwise P1's, as before), so the bit and the 0x11C050 / 0x11CE90 path
//   are the same on both copies. (MGSHDFix's "radar off" patch at 0x11C204, mov cl,1, keeps bit 0
//   set, so with it the zero test depends on the shared checks only.)
// - radar+0x79C.., the radar's fade/alert fields (0x11CE90), its UI elements and those of its two
//   child actors (message 0x10 with the flags, 0xA8910 at 0x11C08F / 0x11C149): display only. The
//   singleton is referenced only by radar code (0x11C2F4..0x12C0FA).
// - the radar's sound 0x6F8D0(0xE) when the map comes back (0x11CFE6 / 0x11CDB9): its start is not
//   mirrored into the sound status shadow on either copy (hooked_sndset); the next tick's sample
//   still comes from the host's real block.
// - child 0x12B100 (radar markers, list [0x16C9378]+0x68, added by 0x11ED70 -> 0x12B380): with
//   flags 0x40000 (marker +0x560 set) or 0x20000 it draws each marker through 0x12B7F0, which steps
//   the game RNG [0x85278C] (0x12BA05 / 0x12BA67; in the lockstep fingerprint). Its update's RNG
//   steps are put back after it, on both copies, so the RNG no longer depends on what a radar shows.
// - the current-matrix scratch 0x1552210..0x155228F (0x88E20 / 0x87270; per player in
//   kPlayerGlobals, read as leftover state by player code): written depending on the flags by the
//   dot placer 0x11E170, by 0x11DDC0 when the map is rotated (0x11C0F0) and by both children (child
//   0x12BE90 with flag 0x10000). Put back after the radar update and after each child, both copies.
// Config "radarscreens 0|1" (default 1): a shared sim setting, since the sound mirror, the RNG and
// the matrix handling must be the same on both copies.
//
// ---- radar follows this screen's player ----
// The map centre is [0x1551970] (getter 0x785A0; set from 0x16E9B00 by the player update at
// 0x522F04; per player, so P1's outside P2's update). The objects drawn are the list [0x1551960]
// (getter 0x78590; node +0 next, +8 flags (1 shown, 2 sight cone), +0xA facing, +0xE type (0 =
// player colour 0x94B104), +0x28 vec4* position, +0x30 2D dot element). A player's node is
// work+0x350, registered by the player init (0x52FC4D) with position &0x16E9B00 (per player). P2's
// was pushed onto the list while P2's constructor ran, and that head is kept as P2's own, so P2 was
// on no radar and the guest's map was centred on P1.
// Around the radar update, its two children and the radar's draw (0x12D780, called in the render
// pass): P2's node is linked in front of the live list with its position pointer moved to a copy of
// P2's saved 0x16E9B00, and on the guest drawing P2's view the centre is P2's saved 0x1551970; all
// put back right after. The update places the 2D dots (0x11E170) and hides them with the map
// (0x11C15C), P2's included while it is linked. The other player's dot gets its own colour (cyan,
// 0x12A4F0 after the update placed it). P2's saved list head is not used: its tail is frozen at the
// spawn and may hold nodes of actors that died since.
// Config "radarfollow 0|1" (default 1): display only, each copy its own; works with radarscreens.
bool g_radar_screens = true;
bool g_radar_follow = true;
SafetyHookInline g_radarflags_hook, g_radarupd_hook, g_radarmark_hook, g_radarchild_hook;
struct RadarStats {
    uint64_t p2_calls = 0, differ = 0, kept = 0, links = 0, draw_links = 0, snd_skipped = 0, rng_kept = 0, hidden = 0;
    uint32_t p1_flags = 0, p2_flags = 0;
} g_radar;
alignas(16) float g_radar_p2_pos[4];
constexpr uint32_t kMatScratch = 0x1552210, kMatScratchLen = 0x80;
bool radar_free() { return !g_p2_swapped && !g_p2_updating && !g_p2h_active; }   // P1's globals are live
bool radar_guest_p2() { return g_ls_role == 2 && g_cam_twin && g_cam_view_p2 && g_p2 && radar_free(); }
uint32_t hooked_radarflags(unsigned char* radar) {
    uint32_t r1 = g_radarflags_hook.call<uint32_t>(radar);
    if (!g_radar_screens || !radar_guest_p2()) return r1;
    auto* st = p2_saved_global(0x1552098);
    if (!st) return r1;
    uint64_t s1 = at<uint64_t>(0x1552098);
    unsigned char* w1 = at<unsigned char*>(kPlayerWorkRva);
    std::memcpy(g_base + 0x1552098, st, 8);
    at<unsigned char*>(kPlayerWorkRva) = g_p2;
    uint32_t r2 = g_radarflags_hook.call<uint32_t>(radar);
    at<uint64_t>(0x1552098) = s1;
    at<unsigned char*>(kPlayerWorkRva) = w1;
    ++g_radar.p2_calls;
    bool was = g_radar.p1_flags != g_radar.p2_flags;
    g_radar.p1_flags = r1; g_radar.p2_flags = r2;
    if (r1 != r2) {
        ++g_radar.differ;
        if (!was && g_radar.differ <= 20) logf("radar: P2's map flags %08X, P1's %08X%s", r2, r1, (r1 == 0) != (r2 == 0) ? " (P1's kept: one is 0)" : "");
    }
    if ((r1 == 0) != (r2 == 0)) { ++g_radar.kept; return r1; }
    return r2;
}
struct RadarHold { bool tried = false, linked = false, centred = false; unsigned char* node = nullptr; uint64_t next = 0, pos = 0; unsigned char c[16]; };
unsigned char* radar_p2_node() {   // P2's node, if it can be listed: registered with &0x16E9B00 and a dot element
    if (!g_p2 || p2_dying()) return nullptr;
    auto* n = g_p2 + 0x350;
    if (*reinterpret_cast<unsigned char**>(n + 0x28) != g_base + 0x16E9B00 || !*reinterpret_cast<void**>(n + 0x30)) return nullptr;
    return n;
}
RadarHold radar_enter(bool link, bool centre) {
    RadarHold h;
    if (!g_radar_follow || !g_radar_screens || !g_radarupd_hook || !g_p2 || !radar_free() || !at<unsigned char*>(0x1699320)) return h;
    h.tried = true;
    auto*& head = at<unsigned char*>(0x1551960);
    auto* pos = p2_saved_global(0x16E9B00);
    if (auto* n = link && pos ? radar_p2_node() : nullptr) {
        bool listed = false; int k = 0;
        for (auto* e = head; e && k < 4096; e = *reinterpret_cast<unsigned char**>(e), ++k) if (e == n) listed = true;
        if (!listed) {
            std::memcpy(g_radar_p2_pos, pos, 16);
            h.node = n; std::memcpy(&h.next, n, 8); std::memcpy(&h.pos, n + 0x28, 8);
            *reinterpret_cast<unsigned char**>(n) = head; head = n;
            *reinterpret_cast<float**>(n + 0x28) = g_radar_p2_pos;
            h.linked = true;
        }
    }
    if (centre) if (auto* c = p2_saved_global(0x1551970)) { std::memcpy(h.c, g_base + 0x1551970, 16); std::memcpy(g_base + 0x1551970, c, 16); h.centred = true; }
    return h;
}
void radar_leave(const RadarHold& h) {
    if (h.centred) std::memcpy(g_base + 0x1551970, h.c, 16);
    if (!h.linked) return;
    auto*& head = at<unsigned char*>(0x1551960);
    auto* after = *reinterpret_cast<unsigned char**>(h.node);
    if (head == h.node) head = after;
    else { int k = 0; for (auto* e = head; e && k < 4096; e = *reinterpret_cast<unsigned char**>(e), ++k) if (*reinterpret_cast<unsigned char**>(e) == h.node) { *reinterpret_cast<unsigned char**>(e) = after; break; } }
    std::memcpy(h.node, &h.next, 8); std::memcpy(h.node + 0x28, &h.pos, 8);
}
void hooked_radarupd(unsigned char* r) {
    if (!g_radar_screens) { g_radarupd_hook.call<void>(r); return; }
    unsigned char mat[kMatScratchLen]; std::memcpy(mat, g_base + kMatScratch, kMatScratchLen);
    RadarHold h = radar_enter(true, radar_guest_p2());
    g_radarupd_hook.call<void>(r);
    if (h.linked) {   // the other player's dot: P1's on the guest's P2 view, P2's otherwise
        ++g_radar.links;
        unsigned char* other = h.centred ? at<unsigned char*>(kPlayerWorkRva) : g_p2;
        if (auto* e = other ? *reinterpret_cast<unsigned char**>(other + 0x350 + 0x30) : nullptr)
            reinterpret_cast<int (*)(unsigned char*, int, int, int, int)>(g_base + 0x12A4F0)(e, 0x30, 0xD0, 0xD0, 0x80);
    } else if (h.tried && g_p2 && !radar_p2_node()) {   // P2 not listable (dying): its dot keeps its last place, hide it
        if (auto* e = *reinterpret_cast<unsigned char**>(g_p2 + 0x350 + 0x30)) { *reinterpret_cast<uint32_t*>(e + 0x30) |= 0x8000; ++g_radar.hidden; }
    }
    radar_leave(h);
    std::memcpy(g_base + kMatScratch, mat, kMatScratchLen);
}
void radar_child(SafetyHookInline& hk, unsigned char* a) {   // both children: centre for this screen; RNG and matrix put back
    if (!g_radar_screens) { hk.call<void>(a); return; }
    uint32_t rng = at<uint32_t>(0x85278C);
    unsigned char mat[kMatScratchLen]; std::memcpy(mat, g_base + kMatScratch, kMatScratchLen);
    RadarHold h = radar_enter(false, radar_guest_p2());
    hk.call<void>(a);
    radar_leave(h);
    std::memcpy(g_base + kMatScratch, mat, kMatScratchLen);
    if (at<uint32_t>(0x85278C) != rng) { at<uint32_t>(0x85278C) = rng; ++g_radar.rng_kept; }
}
void hooked_radarmark(unsigned char* a) { radar_child(g_radarmark_hook, a); }   // 0x12B100
void hooked_radarchild(unsigned char* a) { radar_child(g_radarchild_hook, a); }  // 0x12BE90
Value radar_value() {
    Value v = Value::object();
    v.set("screens", g_radar_screens); v.set("follow", g_radar_follow); v.set("hooked", static_cast<bool>(g_radarupd_hook));
    auto* r = at<unsigned char*>(0x1699320);
    char b[16];
    std::snprintf(b, sizeof b, "%08X", r ? *reinterpret_cast<uint32_t*>(r + 0x79C) : 0u); v.set("flags", std::string(b));
    std::snprintf(b, sizeof b, "%08X", g_radar.p1_flags); v.set("p1Flags", std::string(b));
    std::snprintf(b, sizeof b, "%08X", g_radar.p2_flags); v.set("p2Flags", std::string(b));
    auto dot = [&](unsigned char* w, const char* name) {   // the 2D dot element: hidden (+0x30 & 0x8000), colour +0x70
        auto* e = w ? *reinterpret_cast<unsigned char**>(w + 0x350 + 0x30) : nullptr;
        if (!e) return;
        Value d = Value::object();
        d.set("hidden", (*reinterpret_cast<uint32_t*>(e + 0x30) & 0x8000) != 0);
        char c[16]; std::snprintf(c, sizeof c, "%08X", *reinterpret_cast<uint32_t*>(e + 0x70)); d.set("rgba", std::string(c));
        v.set(name, d);
    };
    dot(at<unsigned char*>(kPlayerWorkRva), "p1Dot"); dot(g_p2, "p2Dot");
    v.set("p2Calls", static_cast<double>(g_radar.p2_calls)); v.set("differ", static_cast<double>(g_radar.differ)); v.set("kept", static_cast<double>(g_radar.kept));
    v.set("links", static_cast<double>(g_radar.links)); v.set("drawLinks", static_cast<double>(g_radar.draw_links)); v.set("hidden", static_cast<double>(g_radar.hidden));
    v.set("sndSkipped", static_cast<double>(g_radar.snd_skipped)); v.set("rngKept", static_cast<double>(g_radar.rng_kept));
    return v;
}

uint64_t render_inner(void* a);
uint64_t hooked_render(void* a) {
    uint32_t r2 = at<uint32_t>(0x98AE08);
    uint64_t r = render_inner(a);
    if (at<uint32_t>(0x98AE08) != r2) ++g_render_rng2_changed;
    return r;
}
uint64_t render_inner(void* a) {
    lobby_draw();
    static bool p2_ever = false;
    if (g_p2) p2_ever = true;
    if (p2_ever) prims_sanitize();
    auto* dir = at<unsigned char*>(0x1540C40);
    unsigned char* b1 = dir ? dir + 0x40 + 0xBD0 : nullptr;
    unsigned char* c1 = b1 ? *reinterpret_cast<unsigned char**>(b1 + 0xBB0) : nullptr;
    if (!(g_cam_twin && g_cam_view_p2 && g_p2 && c1 && cam_registered(c1) && *reinterpret_cast<int*>(c1 + 0xA4) == 1)) {
        uint32_t* hf = nullptr; uint32_t hold = 0;   // P2's held camera stays visible in P1's view
        if (auto* m = p2_held_item_model()) { hf = reinterpret_cast<uint32_t*>(m + 0x58); hold = *hf; *hf &= ~0x1000u; }
        auto vfh = vf_hide_other();
        auto ish = item_screen_fix(0, 1);   // this screen shows slot 0, P1's camera, on either copy
        RadarHold rh = radar_enter(true, false);   // the radar's draw (0x12D780) shows P2 too, centred on P1
        if (rh.linked) ++g_radar.draw_links;
        uint64_t rr = g_render_hook.call<uint64_t>(a);
        radar_leave(rh);
        for (auto it = ish.rbegin(); it != ish.rend(); ++it) *it->first = it->second;
        for (auto& [f, old] : vfh) *f = old;
        if (hf) *hf = hold;
        return rr;
    }
    unsigned char dsave[0x40 + 2 * 0xBD0]; std::memcpy(dsave, dir, sizeof dsave);
    unsigned char csave[0x150]; std::memcpy(csave, c1 - 0x40, sizeof csave);
    auto* data = g_base + kDataRva;
    rv_default_ranges();
    bool full = g_rv_learn > 0 || (g_rv_frames % 64) == 0;
    size_t nsave = 0; for (auto& r : g_rv_ranges) nsave += r.second;
    g_rv_saved.resize(nsave); nsave = 0;
    for (auto& r : g_rv_ranges) { std::memcpy(g_rv_saved.data() + nsave, data + r.first, r.second); nsave += r.second; }
    if (full) { g_rv_full.resize(kDataSize / 4); std::memcpy(g_rv_full.data(), data, g_rv_full.size() * 4); }
    // The slot view setup with slot 0 (0x0759C0; test r15d,r15d at 0x75D51) also writes the view's
    // camera into the state block: +0x4A4..+0x4B8 (eye and target, ints from the floats at 0x75D62..
    // 0x75DC8) and +0x4BC / +0x4C0 (two words of the camera at 0x75DD5 / 0x75DE9). The state block is
    // simulation memory (0x59D0D0 copies these into an actor before stepping the main RNG), and only
    // the copy that shows P2's view runs this: the 0x20 bytes are put back after the draw, so the block
    // is as on a copy that never drew P2's view.
    unsigned char* sblk = state_block();
    unsigned char camblk[0x20];
    if (sblk) std::memcpy(camblk, sblk + 0x4A4, sizeof camblk);
    g_slotview_hook.call<uint64_t>(0, b1 + 0x990, c1, b1 + 0xAA0, *reinterpret_cast<uint64_t*>(b1 + 0xBC8));
    // changed granules: (offset in .data, saved bytes)
    std::vector<std::pair<uint32_t, const unsigned char*>> changed;
    nsave = 0;
    for (auto& r : g_rv_ranges) {
        for (uint32_t o = 0; o < r.second; o += 64)
            if (std::memcmp(data + r.first + o, g_rv_saved.data() + nsave + o, 64) != 0) changed.emplace_back(r.first + o, g_rv_saved.data() + nsave + o);
        nsave += r.second;
    }
    if (full) {
        auto* live = reinterpret_cast<const uint32_t*>(data);
        for (size_t i = 0; i < g_rv_full.size(); ++i) {
            if (live[i] == g_rv_full[i]) continue;
            uint32_t off = static_cast<uint32_t>(i * 4) & ~63u;
            bool known = false;
            for (auto& r : g_rv_ranges) if (off >= r.first && off < r.first + r.second) known = true;
            if (known) continue;
            logf("camview: the view setup also writes %06X (frame %llu): now restored too", kDataRva + off, static_cast<unsigned long long>(g_rv_frames));
            changed.emplace_back(off, reinterpret_cast<const unsigned char*>(g_rv_full.data()) + off);
            rv_add_range(off);
            i = (off + 64) / 4 - 1;
        }
    }
    // First person hides a player's body per view: 0x1000 << pad index on the body and its bones
    // (0x52A3F2, 0x576620); Raiden's hair copies those bits >> 4 (0x100 << view) from its owner's
    // body (0x0C2D00). P2's pad index is 1, so P2's first person hid P2 only in view 1, and the guest
    // draws its main screen as view 0 ([0x15527C4], read only by the renderer to build hide masks):
    // P2's hair (and body) stayed visible to P2, and P1 in first person vanished from P2's screen.
    // The guest's main draw now runs as view 1; P2's view-0-only hides (0x520FBD, 0x521A60,
    // 0x557576 hard-code 0x1000) are folded into view 1 for the draw. All put back afterwards.
    int32_t& view_idx = at<int32_t>(0x15527C4);
    int32_t view_old = view_idx;
    std::vector<std::pair<uint32_t*, uint32_t>> folded;
    if (g_view_fold) {
        view_idx = 1;
        auto fold = [&](unsigned char* p, uint32_t have, uint32_t add) {
            auto* f = reinterpret_cast<uint32_t*>(p);
            if ((*f & have) && !(*f & add)) { *f |= add; folded.emplace_back(f, add); }
        };
        if (auto* body = *reinterpret_cast<unsigned char**>(g_p2 + 0x290)) {
            fold(body + 0x58, 0x1000, 0x2000);
            int nb = *reinterpret_cast<int16_t*>(body + 0x64);
            for (int i = 0; i < nb && i < 64; ++i) fold(body + 0x1D0 + i * 0x180, 0x1000, 0x2000);
        }
        // P2's twins: the hair's draw object (+0x68) carries the hair bits 0x100 << view; an attach
        // twin's +0x68 is a model like the body (update 0x276530, the accessories) and is folded as the body.
        for (auto* t : g_p2_twins) {
            auto* dg = *reinterpret_cast<unsigned char**>(t + 0x68);
            if (!dg) continue;
            auto o = g_p2h_orig.find(t);
            if (o == g_p2h_orig.end() || o->second != reinterpret_cast<uint64_t>(g_base + 0x276530)) { fold(dg + 0x58, 0x100, 0x200); continue; }
            fold(dg + 0x58, 0x1000, 0x2000);
            int no = *reinterpret_cast<int16_t*>(dg + 0x64);
            for (int i = 0; i < no && i < 64; ++i) fold(dg + 0x1D0 + i * 0x180, 0x1000, 0x2000);
        }
        if (auto* m = p2_held_item_model()) fold(m + 0x58, 0x1000, 0x2000);   // P2's held camera in P2's first person
    }
    // Rooms: the draw skips map geometry whose draw group (obj+0x5C) is not in view block 0's mask
    // +0x308 (0x15525A8), which 0x06D4B0 builds from P1's room (P1 updates last). When P2 is outside
    // P1's visible rooms, the guest's draw uses the rooms reachable from P2's room (work+0x120)
    // through open connectors (0x071C70, read-only), and the mask is put back after the draw.
    uint32_t& vmask = at<uint32_t>(0x15525A8);
    const uint32_t vmask_old = vmask; uint32_t rmask = 0;
    if (g_p2_rooms && g_p2) {
        uint32_t rooms = *reinterpret_cast<uint32_t*>(g_p2 + 0x120), vis0 = at<uint32_t>(0x17B4930);
        // While P2 steers a Nikita missile (its camera on: cam +0x2C, as 0x4EAD98 tests), its rooms
        // (+0x100, what the missile gives view i's room at 0x4EADAB) instead of P2's.
        if (auto* m = p2_missile(); m && is_upd(m, 0x4EA050)) {
            auto* cam = *reinterpret_cast<unsigned char**>(m + 0x5C8);
            uint32_t mr = *reinterpret_cast<uint32_t*>(m + 0x100);
            if (cam && *reinterpret_cast<int32_t*>(cam + 0x2C) && mr) rooms = mr;
        }
        if (g_p2_rooms == 2) rmask = 0xFFFFFFFFu;
        else if (rooms && !(rooms & vis0)) {
            uint32_t vis = reinterpret_cast<uint32_t (*)(uint32_t)>(g_base + 0x071C70)(rooms);
            int cnt = at<int32_t>(0x1540210); if (cnt > 31) cnt = 31;
            for (int n = 0; n < cnt; ++n) if (vis & (0x40000000u >> n)) rmask |= at<uint32_t>(0x1540220 + n * 0x18 + 8);
        }
        if (rmask) vmask = rmask;
        if (rmask != g_p2_rooms_last) { g_p2_rooms_last = rmask; logf("camview: P2's rooms %08X (P1's view %08X): draw mask %08X", rooms, vis0, rmask ? rmask : vmask_old); }
    }
    auto vfh = vf_hide_other();
    auto ish = item_screen_fix(g_view_fold ? 1 : 0, 2);   // the guest's screen shows P2's slot-1 camera
    RadarHold rh = radar_enter(true, true);   // the radar's draw centred on P2, P1 and P2 listed
    if (rh.linked) ++g_radar.draw_links;
    uint64_t r = g_render_hook.call<uint64_t>(a);
    radar_leave(rh);
    for (auto it = ish.rbegin(); it != ish.rend(); ++it) *it->first = it->second;
    for (auto& [f, old] : vfh) *f = old;
    if (rmask) {   // as the host's draw leaves it: +0x308 of the last enabled view block (0x089CD0's order)
        vmask = vmask_old;
        if (!at<uint64_t>(0x1553EF0)) {
            uint32_t last = at<uint32_t>(0x17D4DA0); bool any = false;
            for (int k = 0; k < 5; ++k) {
                int b = (at<int32_t>(0x1552290) && k < 2) ? (k ^ 1) : k;
                uint32_t blk = 0x15522A0 + b * 0x530;
                if (at<int32_t>(blk + 0x304)) { last = at<uint32_t>(blk + 0x308); any = true; }
            }
            if (any) at<uint32_t>(0x17D4DA0) = last;
        }
    }
    for (auto& [f, add] : folded) *f &= ~add;
    view_idx = view_old;
    // put back what the view setup changed (the draw's own writes elsewhere stay)
    for (auto& [off, saved] : changed) std::memcpy(data + off, saved, 64);
    if (g_rv_learn > 0) --g_rv_learn;
    std::memcpy(dir, dsave, sizeof dsave);
    std::memcpy(c1 - 0x40, csave, sizeof csave);
    if (sblk && sblk == state_block()) std::memcpy(sblk + 0x4A4, camblk, sizeof camblk);
    ++g_rv_frames;
    return r;
}

// Camera director L7:0x074F60. camtwin: slot 1 is switched on only while the director runs, so
// it picks P2's camera every tick but the renderer never sees the slot (no picture-in-picture box).
// Slot camera follow 0x075750(slot block): while a camera change is blending (flag 0x100 in
// +0xBC4) it calls the blend routine at +0xBB8 (the routine clears 0x100 when the blend ends).
// The pick routine 0x075170 takes that routine from the new camera (+0x38), or keeps the previous
// one (+0x9D0). Slot 1 has no previous one, so a camera without a blend routine (the twin of a
// cinematic camera) left a null call there. With no routine, cut instead of blending.
SafetyHookInline g_slotfollow_hook;
int g_slotfollow_cuts = 0;
void hooked_slotfollow(unsigned char* slot) {
    auto& fl = *reinterpret_cast<uint32_t*>(slot + 0xBC4);
    if ((fl & 0x100) && !*reinterpret_cast<uint64_t*>(slot + 0xBB8)) {
        fl &= ~0x100u;
        if (g_slotfollow_cuts++ < 20)
            logf("camera: slot %p camera %p has no blend routine; cutting instead (frame %llu)", static_cast<void*>(slot),
                 *reinterpret_cast<void**>(slot + 0xBB0), static_cast<unsigned long long>(g_frames));
    }
    auto* dir = at<unsigned char*>(0x1540C40);
    if (dir && slot == dir + 0x40 + 0xBD0 && g_frames % 60 == 0) {
        auto* cam = *reinterpret_cast<unsigned char**>(slot + 0xBB0);
        unsigned char* src = nullptr;
        for (auto& [t, sr] : g_twin_pairs) if (t == cam) src = sr;
        if (cam) {
            float a[9], b[9] = {}; std::memcpy(a, cam, 36); if (src) std::memcpy(b, src, 36);
            float sa[3]; std::memcpy(sa, slot + 0x990, 12);
            logf("camdiag: slot1 cam %p id %06X layer %d %s src %p | cam %.0f %.0f %.0f / %.0f %.0f %.0f %.2f | src %.0f %.0f %.0f / %.0f %.0f %.0f %.2f | slot %.0f %.0f %.0f fl %X",
                 static_cast<void*>(cam), *reinterpret_cast<uint32_t*>(cam + 0x9C), *reinterpret_cast<int*>(cam + 0xA8), src ? "twin" : "own",
                 static_cast<void*>(src), a[0], a[1], a[2], a[4], a[5], a[6], a[8], b[0], b[1], b[2], b[4], b[5], b[6], b[8], sa[0], sa[1], sa[2], fl);
        }
    }
    g_slotfollow_hook.call<void>(slot);
}

SafetyHookInline g_director_hook;
// Event cameras (layers 0..3: cutscene / scripted cameras, driven every tick by the script or the
// cutscene, not by a zone) show P2 what P1 sees: the twin takes the source's whole view state each
// tick (the twin was copied once at creation, often before the cutscene filled it in: P2's screen
// went white, eye and target at the origin). Not copied: +0x2C (on flag, mirrored separately),
// +0x30 (list link), +0xA4 (slot), +0xD0..+0xE0 (blend buffer owned by the source).
void cam_twin_follow_events() {
    for (auto& [t, src] : g_twin_pairs) {
        int layer = *reinterpret_cast<int*>(src + 0xA8);
        if (layer < 0 || layer > 3) continue;
        std::memcpy(t, src, 0x2C);
        std::memcpy(t + 0x38, src + 0x38, 0xA4 - 0x38);
        std::memcpy(t + 0xA8, src + 0xA8, 0xD0 - 0xA8);
        std::memcpy(t + 0xE0, src + 0xE0, 0x110 - 0xE0);
    }
}

void hooked_director(unsigned char* actor) {
    if (!g_cam_twin || !g_p2) { g_director_hook.call<void>(actor); return; }
    cam_twin_follow_events();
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
        // read from the bridge thread while the game thread relinks these lists: check every link
        if (chosen && readable(reinterpret_cast<uint64_t>(chosen), 0xA0)) { std::snprintf(b, sizeof b, "%06X", *reinterpret_cast<uint32_t*>(chosen + 0x9C)); sv.set("chosen", std::string(b)); }
        Value layers = Value::array();
        for (int layer = 0; layer < 10; ++layer) {
            std::string line;
            int hops = 0;
            for (auto* c = *reinterpret_cast<unsigned char**>(st + slot * 0xBD0 + layer * 0x110 + 0x40 + 0x30); c && hops < 64 && readable(reinterpret_cast<uint64_t>(c), 0xA0); c = *reinterpret_cast<unsigned char**>(c + 0x30), ++hops) {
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

struct NetSim { int loss_pct = 0, delay_ms = 0, jitter_ms = 0; ULONGLONG outage_until = 0; int lstail = 0; };
extern NetSim g_netsim;
// Lobby session (set when the lobby connects, cleared when it ends): the session rules (heartbeat,
// timeouts, BYE in game, clean end) apply only then, never to config-mode lockstep tests.
extern bool g_session;
extern bool g_hold_on;   // config "hold 0": the old blocking waits
extern int g_holdspin_ms;
extern uint64_t g_peer_last_rx, g_refused_since, g_refused_count;
extern int g_last_net_err;
extern std::atomic<uint64_t> g_sim_sent, g_sim_dropped, g_sim_delayed, g_net_errors;
void sim_init();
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
    s.Register("ls.holdtest", [](const Value& p) {   // {pct, max}: hold random ticks for 1..max frames
        extern int g_holdtest_pct, g_holdtest_max;
        g_holdtest_pct = std::clamp(static_cast<int>(p.get("pct").asNumber(0)), 0, 100);
        g_holdtest_max = std::clamp(static_cast<int>(p.get("max").asNumber(10)), 1, 120);   // <= 2 s: well under the peer's limits
        Value v = Value::object(); v.set("pct", static_cast<double>(g_holdtest_pct)); v.set("max", static_cast<double>(g_holdtest_max)); return v;
    });
    s.Register("net.sim", [](const Value& p) {   // {loss %, delay ms, jitter ms, outage ms from now}: this copy's sends
        sim_init();
        if (!p.get("loss").isNull()) g_netsim.loss_pct = std::clamp(static_cast<int>(p.get("loss").asNumber(0)), 0, 100);
        if (!p.get("delay").isNull()) g_netsim.delay_ms = std::max(0, static_cast<int>(p.get("delay").asNumber(0)));
        if (!p.get("jitter").isNull()) g_netsim.jitter_ms = std::max(0, static_cast<int>(p.get("jitter").asNumber(0)));
        if (!p.get("lstail").isNull()) g_netsim.lstail = std::clamp(static_cast<int>(p.get("lstail").asNumber(0)), 0, 64);
        if (!p.get("outage").isNull()) { int ms = static_cast<int>(p.get("outage").asNumber(0)); g_netsim.outage_until = ms > 0 ? GetTickCount64() + ms : 0; }
        Value v = Value::object();
        v.set("loss", static_cast<double>(g_netsim.loss_pct)); v.set("lstail", static_cast<double>(g_netsim.lstail)); v.set("delay", static_cast<double>(g_netsim.delay_ms)); v.set("jitter", static_cast<double>(g_netsim.jitter_ms));
        ULONGLONG now = GetTickCount64();
        v.set("outageLeft", static_cast<double>(g_netsim.outage_until > now ? g_netsim.outage_until - now : 0));
        v.set("delayedSent", static_cast<double>(g_sim_sent.load())); v.set("dropped", static_cast<double>(g_sim_dropped.load()));
        v.set("delayed", static_cast<double>(g_sim_delayed.load())); v.set("errors", static_cast<double>(g_net_errors.load()));
        return v;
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
        {   // P2's twins (hair / wig / accessories) by their real update
            Value tw = Value::array();
            for (auto* t : g_p2_twins) {
                auto o = g_p2h_orig.find(t);
                char u[16]; std::snprintf(u, sizeof u, "%06llX", o != g_p2h_orig.end() ? static_cast<unsigned long long>(o->second - reinterpret_cast<uint64_t>(g_base)) : 0ull);
                tw.push(Value(std::string(u)));
            }
            v.set("twins", tw);
        }
        if (auto* blk = state_block()) {   // health: state block +0xFA (P2's lives in its swapped copy)
            int16_t h1, h2; std::memcpy(&h1, blk + 0xFA, 2); std::memcpy(&h2, g_p2_saved.block + 0xFA, 2);
            v.set("p1Health", static_cast<double>(h1)); v.set("p2Health", static_cast<double>(h2));
        }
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
    // p2.poke / p2.view / p2.swapextra / mem.w32 change the simulation on the copy they are sent to
    // only, so they are refused while lockstep runs (p2.view 0 is allowed: it only turns the view off)
    s.Register("p2.poke", [](const Value& p) {   // test aid: write a u32 into P2's work at an offset
        if (g_ls_active) throw coopbridge::Error(-32000, "refused while lockstep runs (one copy only: desync)");
        if (!g_p2) throw coopbridge::Error(-32000, "no P2");
        uint32_t off = static_cast<uint32_t>(std::stoul(p.get("off").asString("0"), nullptr, 16));
        if (off + 4 > 0x14D0) throw coopbridge::Error(-32602, "offset outside the player work");
        uint32_t val = static_cast<uint32_t>(std::stoul(p.get("u32").asString("0"), nullptr, 16));
        uint32_t old; std::memcpy(&old, g_p2 + off, 4); std::memcpy(g_p2 + off, &val, 4);
        Value v = Value::object(); char b[16]; std::snprintf(b, sizeof b, "%08X", old); v.set("old", b); return v;
    });
    s.Register("p2.view", [](const Value& p) {   // 0 off, 1 P2 every frame, 2 also block position, 3 P2 on odd frames
        if (g_ls_active && p.get("mode").asNumber(0) != 0) throw coopbridge::Error(-32000, "refused while lockstep runs (one copy only: desync)");
        g_view = static_cast<int>(p.get("mode").asNumber(0));
        Value v = Value::object(); v.set("mode", static_cast<double>(g_view)); return v;
    });
    s.Register("p2.swapextra", [](const Value& p) {   // {"list": [["rva hex", size], ...]} -> extra per-player globals
        if (g_ls_active) throw coopbridge::Error(-32000, "refused while lockstep runs (one copy only: desync)");
        const Value& l = p.get("list");
        g_xglobals.clear();
        size_t total = 0;
        if (l.isArray())
            for (const Value& e : l.items()) {
                if (!e.isArray() || e.items().size() < 2) continue;
                uint32_t r = static_cast<uint32_t>(std::stoul(e.items()[0].asString("0"), nullptr, 16));
                uint32_t n = static_cast<uint32_t>(e.items()[1].asNumber(4));
                if (r < kDataRva || r + n > kDataRva + kDataSize) continue;
                g_xglobals.emplace_back(r, n); total += n;
            }
        g_x_p1.assign(total, 0); g_x_p2.assign(total, 0);
        x_save(g_x_p2);   // P2 starts from the current (P1's) values
        Value v = Value::object(); v.set("ranges", static_cast<double>(g_xglobals.size())); v.set("bytes", static_cast<double>(total)); return v;
    });
    s.Register("diag.p2writes", [](const Value&) {   // after diag.shared: unswapped dwords P2's update wrote
        Value v = Value::array();
        for (auto& [rva, ba] : g_sh_p2) if (!sh_swapped(rva)) { char b[24]; std::snprintf(b, sizeof b, "%08X", rva); v.push(Value(std::string(b))); }
        return v;
    });
    s.Register("mem.w32", [](const Value& p) {   // debug: write a u32 at an rva (runs on the game thread, in Pump)
        if (g_ls_active) throw coopbridge::Error(-32000, "refused while lockstep runs (one copy only: desync)");
        uint32_t rva = static_cast<uint32_t>(std::stoul(p.get("rva").asString("0"), nullptr, 16));
        uint32_t val = static_cast<uint32_t>(std::stoul(p.get("u32").asString("0"), nullptr, 16));
        if (rva < kDataRva || rva + 4 > kDataRva + kDataSize) throw coopbridge::Error(-32602, "rva outside .data");
        uint32_t old = at<uint32_t>(rva); at<uint32_t>(rva) = val;
        Value v = Value::object(); char b[16]; std::snprintf(b, sizeof b, "%08X", old); v.set("old", b); return v;
    });
    s.Register("diag.shared", [](const Value& p) {
        g_sh_p1.clear(); g_sh_p2.clear();
        g_sh_ticks = static_cast<int>(p.get("ticks").asNumber(8));
        // logged: armed on one copy only it must be visible in that copy's log (it only observes now)
        logf("diag.shared: armed for %d P2 updates (lockstep %d, tick %u)", g_sh_ticks, g_ls_active ? 1 : 0, g_ls_T);
        Value v = Value::object(); v.set("ok", true); return v;
    });
    s.Register("diag.p1update", [](const Value& p) {
        g_p1_diag_updates = static_cast<int>(p.get("count").asNumber(1));
        logf("diag.p1update: armed for %d P1 updates (lockstep %d, tick %u)", g_p1_diag_updates, g_ls_active ? 1 : 0, g_ls_T);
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
bool g_follow_host = true;       // outside lockstep (cinematics, area loads) the guest's pad follows the host's
int g_ls_role = 0;               // lockstep: 0 off, 1 host (P1 local), 2 guest (P2 local); see "lockstep" below
int g_ls_delay = 3, g_ls_spawn_tick = 60;
// Input delays per player: g_ls_delay is the session delay (lobby auto delay, "delay N"), used for
// the GUEST's input (>= 1); g_ls_delay_host (shared setting / config "hostdelay N", 0..30) for the
// HOST's. The two must together cover a round trip, and the guest's alone does: the guest already
// waits for the host's sound sample of tick T (taken in the host's tick-T pass), so it trails the
// host by a one-way trip at any host delay, and with host delay 0 the host's tick-T input rides in
// the same packet as that sample. The host still needs the guest's input g_ls_delay ticks ahead (the
// guest's delay >= 1 keeps that free of a deadlock). "hostdelay 3" with "delay 3" is the old even
// split. Every copy's packets carry its own delay (LsPacket::delay1); the guest adopts the host's
// before its tick 0 (config-mode lockstep exchanges no settings).
int g_ls_delay_host = 0;
int guest_delay() { return std::max(1, g_ls_delay); }
int host_delay() { return std::clamp(g_ls_delay_host, 0, 30); }
int my_delay() { return g_ls_role == 1 ? host_delay() : guest_delay(); }     // this copy's own input
int peer_delay() { return g_ls_role == 1 ? guest_delay() : host_delay(); }   // the peer's input
// The guest delay can change inside an epoch (see "adaptive guest delay"); the guest's first slot of
// the epoch stays the delay the epoch started with (g_ls_gd0, set in ls_epoch_begin, the host's
// adopted by the guest before its tick 0). "The input exists from tick D on" uses these.
int g_ls_gd0 = 3;
int my_first() { return g_ls_role == 1 ? host_delay() : std::max(1, g_ls_gd0); }
int peer_first() { return g_ls_role == 1 ? std::max(1, g_ls_gd0) : host_delay(); }
// adaptive guest delay (host): config "adaptdelay 0|1", "adaptmin N", "adaptmax N", "adaptlo MS"
bool g_dl_adapt_cfg = true; int g_dl_min = 1, g_dl_max = 15, g_dl_lo_ms = 25;
bool g_fixed_time_cfg = false;   // the config's fixedtime (lobby sessions force it on; restored when one ends)
bool g_delay_explicit = false;   // config "delay N": no automatic choice in lobby sessions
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

bool chat_config_line(const char* line);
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
        else if (std::sscanf(line, "fixedtime %d", &v) == 1) { g_fixed_time = v != 0; g_fixed_time_cfg = g_fixed_time; }
        else if (std::sscanf(line, "autostart %d", &v) == 1) g_autostart = v;
        else if (std::sscanf(line, "lockstep %63s", a) == 1) g_ls_role = std::strcmp(a, "host") == 0 ? 1 : std::strcmp(a, "guest") == 0 ? 2 : 0;
        else if (std::sscanf(line, "delay %d", &v) == 1) { g_ls_delay = std::max(1, v); g_delay_explicit = true; }   // >= 1: a held tick 0 cannot wait for an input made inside its own pass
        else if (std::sscanf(line, "hostdelay %d", &v) == 1) g_ls_delay_host = std::clamp(v, 0, 30);   // the host's own input delay (shared setting; 0 default, 3 = the old even split)
        else if (std::sscanf(line, "adaptdelay %d", &v) == 1) g_dl_adapt_cfg = v != 0;   // host: adapt the guest delay to the measured slack (off with an explicit "delay N")
        else if (std::sscanf(line, "adaptmin %d", &v) == 1) g_dl_min = std::clamp(v, 1, 15);
        else if (std::sscanf(line, "adaptmax %d", &v) == 1) g_dl_max = std::clamp(v, 1, 15);
        else if (std::sscanf(line, "adaptlo %d", &v) == 1) g_dl_lo_ms = std::clamp(v, 0, 200);
        else if (std::sscanf(line, "spawntick %d", &v) == 1) g_ls_spawn_tick = v;
        else if (std::sscanf(line, "camtwin %d", &v) == 1) g_cam_twin = v != 0;
        else if (std::sscanf(line, "followhost %d", &v) == 1) g_follow_host = v != 0;
        else if (std::sscanf(line, "trapsandbox %d", &v) == 1) g_trap_sandbox = v != 0;
        else if (std::sscanf(line, "exitgate %d", &v) == 1) g_exit_gate = v != 0;
        else if (std::sscanf(line, "doorbrake %d", &v) == 1) g_door_brake = v != 0;   // shared (sim setting)
        else if (std::sscanf(line, "spawnwait %d", &v) == 1) g_spawn_wait = v != 0;
        else if (std::sscanf(line, "traprelay %d", &v) == 1) g_trap_relay_on = v != 0;
        else if (std::sscanf(line, "selftrap %d", &v) == 1) g_selftrap = v != 0;
        else if (std::sscanf(line, "relaymove %63s", a) == 1) { if (!std::strcmp(a, "place") || !std::strcmp(a, "wait")) g_relay_move = a; else logf("config: relaymove %s: expected place or wait", a); }
        else if (std::sscanf(line, "viewfold %d", &v) == 1) g_view_fold = v != 0;
        else if (std::sscanf(line, "menulend %d", &v) == 1) g_menu_lend = v != 0;
        else if (std::sscanf(line, "menuscreens %d", &v) == 1) g_menu_screens = v != 0;
        else if (std::sscanf(line, "itemscreens %d", &v) == 1) g_item_screens = v != 0;   // render only: each copy its own
        else if (std::sscanf(line, "radarscreens %d", &v) == 1) g_radar_screens = v != 0;   // shared (sim setting)
        else if (std::sscanf(line, "radarfollow %d", &v) == 1) g_radar_follow = v != 0;     // display only: each copy its own
        else if (std::sscanf(line, "invswap %d", &v) == 1) g_inv_per_player = v != 0;
        else if (std::sscanf(line, "modelguard %d", &v) == 1) g_model_guard = v != 0;
        else if (std::sscanf(line, "p2doors %d", &v) == 1) g_p2_doors = v != 0;
        else if (std::sscanf(line, "p2lockers %d", &v) == 1) g_p2_lockers = v != 0;   // shared (sim setting)
        else if (std::sscanf(line, "collide %d", &v) == 1) g_collide = v != 0;
        else if (std::sscanf(line, "friendlyfire %d", &v) == 1) g_friendly_fire = v != 0;
        else if (std::sscanf(line, "ffpunch %d", &v) == 1) g_ff_punch = v;
        else if (std::sscanf(line, "collider %d", &v) == 1) g_collide_r = static_cast<float>(v);
        else if (std::sscanf(line, "p2persist %d", &v) == 1) g_p2_persist_on = v != 0;
        else if (std::sscanf(line, "blockswap %63s", a) == 1) g_block_swap_full = std::strcmp(a, "full") == 0;
        else if (std::sscanf(line, "hitwrap %d", &v) == 1) g_hit_wrap = v != 0;
        else if (std::sscanf(line, "camview %d", &v) == 1) g_cam_view_p2 = v != 0;
        else if (std::sscanf(line, "scenehold %d", &v) == 1) g_scene_hold = v != 0;
        else if (std::sscanf(line, "rng2probe %d", &v) == 1) g_r2_probe = v != 0;
        else if (std::sscanf(line, "rng2reseed %d", &v) == 1) { extern bool g_r2_reseed; g_r2_reseed = v != 0; }
        else if (std::sscanf(line, "lookbudget %d", &v) == 1) g_look_budget = std::max(v, 0);   // shared (sim setting): bytes of heap 2 the mod's loads may hold per area
        else if (std::sscanf(line, "cachereserve %d", &v) == 1) g_cache_reserve = std::max(v, 0);   // shared (sim setting): empty resource-cache slots the mod's loads leave
        else if (std::sscanf(line, "savedry %d", &v) == 1) g_save_dry = v != 0;
        else if (std::sscanf(line, "savekeep %d", &v) == 1) g_save_keep = v != 0;
        else if (std::sscanf(line, "p2rooms %d", &v) == 1) g_p2_rooms = v;
        else if (std::sscanf(line, "viewlearn %d", &v) == 1) g_rv_learn = v;
        else if (std::sscanf(line, "slot1learn %d", &v) == 1) g_s1_learn = v;
        else if (std::sscanf(line, "fpsound %d", &v) == 1) g_fp_sound = v != 0;
        else if (std::sscanf(line, "guardnear %d", &v) == 1) g_guard_near = v != 0;
        else if (std::sscanf(line, "guardsquad %d", &v) == 1) g_guard_squad = v != 0;
        else if (std::sscanf(line, "guardview %d", &v) == 1) g_guard_view = v != 0;
        else if (std::sscanf(line, "guardhold %d", &v) == 1) g_guard_hold = v != 0;
        else if (std::sscanf(line, "guardmissile %d", &v) == 1) g_guard_missile = v != 0;   // shared (sim setting): guards notice P2's Nikita missile
        else if (std::sscanf(line, "cammissile %d", &v) == 1) g_cam_missile = v != 0;       // shared (sim setting): cameras notice P2's Nikita missile
        else if (std::sscanf(line, "sensornear %d", &v) == 1) g_sensor_near = v != 0;       // shared (sim setting): cameras and the Cypher see the chosen player
        else if (std::sscanf(line, "claymorep2 %d", &v) == 1) g_clay_p2 = v != 0;           // shared (sim setting): P2's claymore contact handled like P1's
        else if (std::sscanf(line, "nikmouse %d", &v) == 1) g_nik_mouse_on = v != 0;        // shared (sim setting): the Nikita mouse throttle goes through lockstep
        else if (std::sscanf(line, "p2helpers %d", &v) == 1) g_p2_helpers = v != 0;
        else if (std::sscanf(line, "p1drawables %d", &v) == 1) g_p1_prims_mode = v != 0;   // each copy its own (drawing only)
        else if (std::sscanf(line, "p2bit37 %d", &v) == 1) g_p2_bit37 = v != 0;
        else if (std::sscanf(line, "p2hair %d", &v) == 1) g_p2_hair = v != 0;
        else if (std::sscanf(line, "p2shadow %d", &v) == 1) g_p2_shadow = v != 0;
        else if (std::sscanf(line, "p2model %63s", a) == 1) {
            if (look_find(a) > 0) g_p2_model_label = a; else g_p2_model = a;
        }
        else if (std::sscanf(line, "modelswitch %d", &v) == 1) g_model_switch = std::clamp(v, 0, 2);
        else if (int lx, ly, lr; std::sscanf(line, "lookmenu %d %d %d", &lx, &ly, &lr) == 3) { g_look_x = std::clamp(lx, 0, 600); g_look_y = std::clamp(ly, 0, 440); g_look_rows = std::clamp(lr, 3, 20); }
        else if (std::sscanf(line, "p1probe %d", &v) == 1) g_p1_probe = v != 0;
        else if (std::sscanf(line, "p1model %63s", a) == 1) {   // P1's look (experimental): an LF_P1 label, "area" for the area's own
            if (!std::strcmp(a, "area")) { g_p1_model_label.clear(); g_p1_model_cfg = true; }
            else if (look_flag(a, LF_P1)) { g_p1_model_label = a; g_p1_model_cfg = true; }
            else logf("config: p1model %s is not a P1 look (lobby.looks: p1); ignored", a);
            g_p1_own_label = g_p1_model_label;
        }
        else if (std::sscanf(line, "p2hairshadow %d", &v) == 1) g_p2_hair_shadow = v != 0;
        else if (char pth[200] = {}; std::sscanf(line, "p2cv2 %x %199s", &g_p2cv2_hash, pth) == 2) g_p2cv2_path = pth;
        else if (std::sscanf(line, "p2cv2tick %d", &v) == 1) g_p2cv2_tick = v;
        else if (std::sscanf(line, "soundsync %d", &v) == 1) g_snd_sync = v != 0;
        else if (std::sscanf(line, "hold %d", &v) == 1) g_hold_on = v != 0;
        else if (std::sscanf(line, "holdspin %d", &v) == 1) g_holdspin_ms = std::clamp(v, 0, 15);
        else if (std::sscanf(line, "holdbanner %d", &v) == 1) { extern bool g_banner_on; g_banner_on = v != 0; }   // notice v2 (lobby sessions; default on)
        else if (std::sscanf(line, "udpconnect %d", &v) == 1) { extern bool g_udp_connect; g_udp_connect = v != 0; }
        else if (std::sscanf(line, "rejoin %d", &v) == 1) { extern bool g_rejoin_on; g_rejoin_on = v != 0; }   // the guest's rejoin after a drop (lobby sessions; default on)
        else if (std::sscanf(line, "simloss %d", &v) == 1) { g_netsim.loss_pct = std::clamp(v, 0, 100); sim_init(); }
        else if (std::sscanf(line, "simdelay %d", &v) == 1) { g_netsim.delay_ms = std::max(0, v); sim_init(); }
        else if (std::sscanf(line, "simjitter %d", &v) == 1) { g_netsim.jitter_ms = std::max(0, v); sim_init(); }
        else if (std::sscanf(line, "camfollow %d", &v) == 1) { g_cam_follow_p2 = v != 0; g_cam_follow_mode = v; }
        else if (chat_config_line(line)) {}   // chatkey / chatmod / chatpreset (see "chat")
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

// ---- network: one send path, a loss / latency simulator for local tests, socket error logging ----
// Every packet goes out through net_tx. With no simulation set it is a plain sendto. The simulator
// (config simloss / simdelay / simjitter, bridge net.sim) drops a share of the packets this copy
// sends, delays them (sent later from a worker thread, so jitter can reorder them) or drops all of
// them during an outage; set it on both copies to affect both directions. Its random numbers are its
// own (sim_rand) and never touch game state.
NetSim g_netsim;
std::atomic<uint64_t> g_sim_sent{0}, g_sim_dropped{0}, g_sim_delayed{0}, g_net_errors{0};
struct DelayedPkt { ULONGLONG due; std::string data; sockaddr_in to; };
std::vector<DelayedPkt> g_sim_q;
CRITICAL_SECTION g_sim_cs;
std::atomic<bool> g_sim_ready{false};
uint32_t g_sim_rng = 0x2545F491u;
uint32_t sim_rand() { g_sim_rng ^= g_sim_rng << 13; g_sim_rng ^= g_sim_rng >> 17; g_sim_rng ^= g_sim_rng << 5; return g_sim_rng; }
DWORD WINAPI sim_thread(LPVOID) {
    std::vector<DelayedPkt> due;
    for (;;) {
        Sleep(1);
        ULONGLONG now = GetTickCount64();
        EnterCriticalSection(&g_sim_cs);
        for (size_t i = 0; i < g_sim_q.size();) {
            if (g_sim_q[i].due <= now) { due.push_back(std::move(g_sim_q[i])); g_sim_q[i] = std::move(g_sim_q.back()); g_sim_q.pop_back(); }
            else ++i;
        }
        LeaveCriticalSection(&g_sim_cs);
        for (auto& d : due) {
            if (sendto(g_sock, d.data.data(), static_cast<int>(d.data.size()), 0, reinterpret_cast<const sockaddr*>(&d.to), sizeof d.to) < 0) ++g_net_errors;
            else ++g_sim_sent;
        }
        due.clear();
    }
}
void sim_init() {
    if (g_sim_ready.exchange(true)) return;
    InitializeCriticalSection(&g_sim_cs);
    CreateThread(nullptr, 0, sim_thread, nullptr, 0, nullptr);
}
bool g_session = false;
uint64_t g_peer_last_rx = 0, g_refused_since = 0, g_refused_count = 0;
int g_last_net_err = 0;
// Session liveness (see "lobby sessions" after the holds): the host draws a nonce for each session
// (sent in WELCOME.proc); STATUS and BYE carry it, so packets of an earlier session are ignored.
// Progress is the peer's frame counter (g_frames: every frame that is not held, also between
// epochs, in cutscenes, loads, menus and codec calls), from its STATUS, and its lockstep tick.
uint32_t g_session_nonce = 0;
uint64_t g_peer_progress_ms = 0, g_self_progress_ms = 0;
struct PeerStatus { uint32_t epoch = 0, tick = 0, frames = 0; uint16_t flags = 0, reason = 0, lobby = 0; char area[16] = {}; uint64_t ms = 0; bool have = false; };
PeerStatus g_peer_status;
uint32_t g_peer_ls_epoch = 0, g_peer_ls_T = 0;   // the newest (epoch, tick) seen in the peer's live lockstep packets
uint64_t g_status_tx = 0, g_status_rx = 0, g_bye_tx = 0, g_bye_rx = 0, g_session_stale_rx = 0;
bool g_udp_connect = true;       // config "udpconnect 0": keep the socket unconnected in sessions
bool g_sock_connected = false;
// How a session ends (session_end); the names go to the log, ls.state endReason and the panel.
enum : int { SE_NONE = 0, SE_LEFT, SE_NOSIGNAL, SE_NOPROGRESS, SE_CLOSED, SE_TITLE, SE_QUIT, SE_LOCAL, SE_CRASH, SE_REJOIN };
const char* const kEndName[] = {"", "PEER LEFT", "NO SIGNAL", "NO PROGRESS", "CLOSED", "BACK ON THE TITLE", "GAME CLOSING", "LEFT (TEST)", "CRASH (TEST)", "REJOIN FAILED"};
int g_to_silence = 20000, g_to_stuck = 120000, g_to_refused = 3000, g_to_lobby = 10000, g_notice_ms = 750;   // bridge session.timeouts (tests)
int g_end_pending = SE_NONE; bool g_end_pending_bye = false;   // asked by a packet or the bridge; done at the next frame start
bool g_session_played = false;   // an epoch ran in this session: back on the idle title means this player left
bool g_nosave = false;           // the guest after its session ended plays on in the host's world: saving is off
int g_bye_left = 0;              // BYEs still to send (one every 100 ms after the first)
// Any valid packet from the peer: it is alive, and a "connection refused" seen before was stale.
void peer_alive() { g_peer_last_rx = GetTickCount64(); g_refused_since = 0; }
// A packet from the peer's live lockstep: (epoch, tick) only grows, so reordered packets and the
// answers from a kept previous epoch (flag kFlInEpoch clear) never count as progress.
void peer_ls_progress(uint32_t epoch, uint32_t tick) {
    if (epoch > g_peer_ls_epoch || (epoch == g_peer_ls_epoch && tick > g_peer_ls_T)) { g_peer_ls_epoch = epoch; g_peer_ls_T = tick; g_peer_progress_ms = GetTickCount64(); }
}
// Socket errors other than "nothing to read": counted, and logged once per error code. "Connection
// reset / refused" (ICMP port unreachable: the peer's game is gone) is timed for the session rules.
int net_note_err(const char* where) {
    int e = WSAGetLastError();
    if (e == 0 || e == WSAEWOULDBLOCK) return 0;
    ++g_net_errors; g_last_net_err = e;
    if (e == WSAECONNRESET || e == WSAECONNREFUSED) { ++g_refused_count; if (!g_refused_since) g_refused_since = GetTickCount64(); }
    static std::map<int, int> seen;
    if (seen[e]++ == 0) logf("net: %s error %d (logged once per code)", where, e);
    return e;
}
int net_tx(const void* data, int len) {
    const NetSim& S = g_netsim;
    if (S.loss_pct || S.delay_ms || S.jitter_ms || S.outage_until) {
        ULONGLONG now = GetTickCount64();
        if ((S.outage_until && now < S.outage_until) || (S.loss_pct && static_cast<int>(sim_rand() % 100) < S.loss_pct)) { ++g_sim_dropped; return len; }
        if ((S.delay_ms || S.jitter_ms) && g_sim_ready) {
            ULONGLONG due = now + S.delay_ms + (S.jitter_ms ? sim_rand() % static_cast<uint32_t>(S.jitter_ms + 1) : 0);
            EnterCriticalSection(&g_sim_cs);
            g_sim_q.push_back({due, std::string(static_cast<const char*>(data), static_cast<size_t>(len)), g_peer});
            LeaveCriticalSection(&g_sim_cs);
            ++g_sim_delayed;
            return len;
        }
    }
    int r = sendto(g_sock, static_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&g_peer), sizeof g_peer);
    if (r < 0) net_note_err("send");
    return r;
}

// Lobby sessions: the socket is connect()ed to the peer (host: when it accepts the HELLO; guest: when it
// starts joining), because Wine/Proton reports ICMP port unreachable (WSAECONNRESET / WSAECONNREFUSED,
// "the peer's game is gone") only on a connected UDP socket (measured: never on the unconnected one).
// The kernel then delivers only the peer's datagrams, which are the only ones a session takes anyway
// (lobby_handle drops other senders); sendto to g_peer is unchanged. Undone with AF_UNSPEC when the
// session ends (after the BYEs), when the lobby is left and before every HOST / JOIN, so a host can
// take a new player's HELLO again; if that fails the socket is closed (the next HOST / JOIN opens a
// new one). Config-mode lockstep never connects.
void session_connect() {
    if (!g_udp_connect || g_sock == INVALID_SOCKET || g_sock_connected) return;
    if (connect(g_sock, reinterpret_cast<const sockaddr*>(&g_peer), sizeof g_peer) == 0) { g_sock_connected = true; logf("session: socket connected to the peer"); }
    else logf("session: connect to the peer failed (error %d); refusals may not be reported", WSAGetLastError());
}
void session_disconnect() {
    if (!g_sock_connected) return;
    g_sock_connected = false;
    if (g_sock == INVALID_SOCKET) return;
    sockaddr_in none{}; none.sin_family = AF_UNSPEC;
    if (connect(g_sock, reinterpret_cast<const sockaddr*>(&none), sizeof none) == 0) { logf("session: socket disconnected from the peer"); return; }
    logf("session: disconnect failed (error %d): socket closed instead", WSAGetLastError());
    closesocket(g_sock); g_sock = INVALID_SOCKET;
}

void net_receive() {
    NetPacket pk;
    for (int i = 0; i < 64; ++i) {
        int n = recv(g_sock, reinterpret_cast<char*>(&pk), sizeof pk, 0);
        if (n <= 0) { if (n < 0) net_note_err("recv"); break; }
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
    net_tx(reinterpret_cast<const char*>(&pk), sizeof pk);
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
    extern bool g_ft_restore;
    if (g_ft_restore && at<unsigned char*>(kPlayerWorkRva) != g_ft_work) {   // a session ended: the config's fixedtime from the next player work on
        g_ft_restore = false; g_fixed_time = g_fixed_time_cfg;
        logf("fixedtime: back to the config's %s", g_fixed_time ? "on" : "off");
    }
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
constexpr uint32_t kLsMagic = 0x344C324D;   // 'M2L4' (2: need fields; 3: need_in as tick + 1, delay1; 4: gd0_1, dl_*)
constexpr int kRing = 512;
constexpr size_t kIn = 0x24;                // pad entry input fields
#pragma pack(push, 1)
struct LsPacket {
    uint32_t magic, epoch, first_tick;
    uint8_t count, fp_have, pad_[2];
    uint32_t fp_tick, fp;
    uint32_t clock0;          // host: state block clock (+0x138) at the start of this epoch
    uint32_t frame0;          // host: engine frame counter [0x17DBC78] at the start of this epoch
    uint32_t rng2;            // host: effect RNG [0x98AE08] at the start of this epoch
    uint32_t world;           // this copy's world id at the start of this epoch (ls_world), 0 = not yet
    char area[16];            // and its area name (state block +0x2C)
    uint32_t rng2k;           // host: effect RNG at the start of tick kRng2Tick (valid when rng2k_have)
    uint8_t rng2k_have, rpad_[3];
    uint32_t sv_seq, sv_epoch, sv_tick, sv_op;   // host: the latest save result (see save_handler)
    int32_t sv_res;
    uint32_t wp_seq, wp_epoch, wp_tick;   // host: the latest test warp (warp_request), applied at wp_tick on both copies
    char wp_area[8];
    int32_t wp_pos[3]; uint8_t wp_has_pos, wpad_[3];   // optional start position (load -p)
    unsigned char e[8][kIn];
    uint32_t snd_first;       // host: agreed sound state for ticks snd_first .. snd_first + snd_count - 1
    uint8_t snd_count, spad_[3];
    struct { uint32_t block[16]; uint32_t ch[8]; uint32_t stream; } snd[8];
    uint32_t my_T;            // the sender's current tick
    uint32_t need_in;         // the sender's first tick (>= max(T, this copy's delay)) without this copy's input, + 1 (0: none / not in an epoch; + 1 as tick 0 can be needed: host delay 0)
    uint32_t need_snd;        // guest: its first tick without the host's sound sample, + 1 (0: none / host)
    uint8_t flags;            // kFlHeld | kFlWantClock0 | kFlWantRng2k | kFlInEpoch
    uint8_t p1look;           // the sender's g_p1_look_tag (1 + the look P1 was built with in this epoch's area, 1: the area's own; 0: none / an older epoch)
    uint8_t delay1;           // the sender's own input delay (my_delay) + 1 (0: not sent); the guest adopts the host's before its tick 0
    uint8_t gd0_1;            // host: the guest delay this epoch started with + 1 (0: not sent); the guest adopts it before its tick 0
    uint32_t dl_seq, dl_epoch, dl_tick;   // host: the latest guest delay change (dl_announce), applied at dl_tick on both copies
    uint8_t dl_value;
    uint8_t gpass1;           // guest: the mean cost of its last 60 passes in ms + 1 (dl_guest_pass1; 0: not sent), for the host's controller
    uint8_t dlpad_[2];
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
struct SndSample { uint32_t block[16]; uint32_t ch[8]; uint32_t stream; };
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
// World check: at each epoch start both copies hash their state block (first 0x200 bytes, the
// clock +0x138 left out: the guest takes the host's) and send it with the area name. The block
// holds the area, the checkpoint and the player's state, so two different saves (or copies that
// drifted into different areas) differ; the per-tick fingerprint already requires it to be equal
// on tick 0. On a difference lockstep stays off ("g_ls_off") until the guest loads the host's
// save (sync_*), instead of running two worlds with the same inputs.
uint32_t g_ls_world = 0, g_ls_peer_world = 0;
char g_ls_area[16] = {}, g_ls_peer_area[16] = {};
bool g_ls_off = false;
int g_sync = 0;   // loading the host's save: 1 guest asked, 2 host sending it, 3 host sent the start, 4 restarted (until the next epoch)
uint64_t g_ls_refusals = 0;
uint32_t fnv(const void* p, size_t n);
uint32_t ls_world(char* area16) {
    auto* blk = state_block();
    if (!blk) return 0;
    unsigned char b[0x200]; std::memcpy(b, blk, sizeof b); std::memset(b + 0x138, 0, 4);
    std::memset(b + 6, 0, 0x16);   // +6..+0x1B: per-PC fields the start routine keeps from the old block (options)
    if (area16) { std::memcpy(area16, blk + 0x2C, 15); area16[15] = 0; }
    uint32_t h = fnv(b, sizeof b);
    return h ? h : 1;
}
std::string g_sync_msg, g_sync_hint;
void ls_refuse(const char* peer_area, uint32_t peer_world) {
    if (g_ls_off) return;
    g_ls_off = true; g_ls_active = false; g_ls_dead = true; ++g_ls_refusals;
    g_ls_peer_world = peer_world; std::memcpy(g_ls_peer_area, peer_area, 15); g_ls_peer_area[15] = 0;
    logf("lockstep: REFUSED at epoch %u: the peer's game (%s, world %08X) is not this one (%s, world %08X); co-op is paused",
         g_ls_epoch, g_ls_peer_area, g_ls_peer_world, g_ls_area, g_ls_world);
    char b[96];
    std::snprintf(b, sizeof b, "CO-OP PAUSED: %s HAS A DIFFERENT GAME (%s, HERE %s)", g_ls_role == 1 ? "PLAYER 2" : "THE HOST", g_ls_peer_area, g_ls_area);
    g_sync_msg = b;
    g_sync_hint = g_ls_role == 2 ? "F8 OR L1+R1+SELECT: LOAD THE HOST'S SAVE" : "PLAYER 2 CAN LOAD YOUR SAVE (YOU RESTART FROM IT)";
}
// P1's look on the two copies (p1_look_begin): each epoch packet carries the sender's g_p1_look_tag.
// The look is chosen during each copy's own area load, so a refusal on one copy only (or a guest with
// another build of the table, which HELLO refuses anyway) would run P1 with different models: both
// screens then say so once per epoch, and play goes on. Not part of the world check (ls_world): a
// resync from the host's save would not change a refused load. Display and log only.
uint64_t g_p1_look_warned = 0;   // the session nonce and epoch the notice was shown in
void toast(const char* s); extern uint64_t g_toast_until; extern uint32_t g_session_nonce;
void p1_look_peer(uint8_t peer_tag) {
    uint64_t when = (static_cast<uint64_t>(g_session_nonce) << 32) | g_ls_epoch;
    if (!g_p1_look_tag || peer_tag == g_p1_look_tag || g_p1_look_warned == when) return;
    g_p1_look_warned = when;
    auto lab = [](uint8_t t) { int i = t - 1; return i > 0 && i < kLookCount ? kLooks[i].label : "area default"; };
    logf("P1 look: the copies differ at epoch %u: here %s, the peer %s (a load refused on one copy? see the 'P1 look' lines)", g_ls_epoch, lab(g_p1_look_tag), lab(peer_tag));
    toast("P1 LOOK DIFFERS ON THE TWO PCS");
    g_toast_until = GetTickCount64() + 10000;
}
// A new session or a new start from the title ends any pause / resync.
void sync_reset(const char* why) {
    if (g_ls_off || g_sync) logf("sync: reset (%s)", why);
    g_ls_off = false; g_sync = 0; g_sync_msg.clear(); g_sync_hint.clear(); g_ls_peer_world = 0; g_ls_peer_area[0] = 0;
}
unsigned char* g_ls_work = nullptr;
uint64_t g_ls_stalls = 0, g_ls_stall_ms = 0, g_ls_fp_checked = 0, g_ls_rx = 0, g_ls_tx = 0;
int64_t g_ls_desync = -1;
uint64_t g_ls_mismatches = 0, g_ls_match_run = 0; int g_ls_relogs = 0;
uint32_t g_ls_clock0 = 0; bool g_ls_have_clock0 = false;
// The engine's frame counter [0x17DBC78] (incremented once per tick by the pad actor 0x0AAA20; 325
// readers: timers, alternations, hit timestamps such as work+0x14B0 in the hit callback 0x53FC76)
// counts from boot, so the copies differed by however long each took to load. A landed punch then
// picked a different reaction on each copy (desync). The guest takes the host's value at each epoch.
uint32_t g_ls_frame0 = 0;
// The effect RNG [0x98AE08] (x * 0x5D588B65 + 1; rain drops, emitters, menus, ...) is not
// touched by loading, so each copy carried its own value from its own menus and load: in w12b the
// rain drops then landed on different ticks. The guest takes the host's value at each epoch start.
uint32_t g_ls_rng2 = 0;
// Second effect-RNG hand-over at tick kRng2Tick of each epoch: work queued while an area loads
// (e.g. a rain emitter's first message) can run just before tick 0 on one copy and on tick 0 on
// the other (seen after the in-game restart from the host's save), so the copies use the same
// draws at different moments. At the start of tick kRng2Tick the guest waits for the host's value
// and takes it; until then the effect RNG is left out of the fingerprint (actors, the main RNG,
// the state block and the players still count).
constexpr uint32_t kRng2Tick = 20;
uint32_t g_ls_rng2k = 0; bool g_ls_rng2k_have = false;
bool g_r2_reseed = true;   // reseed the effect RNG every tick after tick 20 (see ls_pre_tick; shared setting "rng2reseed")
// Saving in a session: the host's game writes its save as usual, the guest's never does. The card
// manager's write handlers (op 8 save 0xFB450, op 4 0xFBA80, op 6 0xF88A0, op 10 0xF8590; rcx =
// manager) return 0 while busy, then 1 / -1 / -2, and 0xF55A0 runs the game's own epilogue (on a
// save: +0x14C, and state block +0x13C = +0x138, which the fingerprint covers). So the host keeps
// its handler's result and hands it to its game only at tick + delay + 3, sending it with its
// lockstep packets; the guest returns 0 until that tick and then the host's result.
struct SaveRes { uint32_t seq = 0, epoch = 0, tick = 0, op = 0; int32_t res = 0; bool have = false; };
SaveRes g_sv_host, g_sv_guest;
uint32_t g_sv_seq = 0, g_sv_guest_done = 0;
// ---- Test warp: "/warp <area>" in the host's chat box, or bridge ls.warp ---------------------------
// Does what the stage script's `load '<area>'` command (37C884, handler 0x7E730) does with no options:
// the previous-area history in the state block (+0xC4..+0xD3 moved up, +0xC4 / +0xD4 = the current
// area's hash +0xBC), 0x69D10(current hash, name) (copies the name to +0x2C, its hash to +0xBC), and
// the load request [0x1540058] = 1 | 0x10. Story progress stays as it is: the area loads as it would
// at this point of the story. Like a save result, the host schedules it at tick + delay + 3 and sends
// it in every lockstep packet, so the guest has it before it can run that tick; both copies apply it
// at the start of the same tick.
struct WarpReq { uint32_t seq = 0, epoch = 0, tick = 0; char area[8] = {}; bool have = false; bool has_pos = false; int32_t pos[3] = {}; };
WarpReq g_wp, g_wp_tx;   // g_wp: to apply on this copy; g_wp_tx: the host's latest, sent in every packet
uint32_t g_wp_seq = 0, g_wp_done = 0;
bool stage_file_exists(const std::string& area) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::wstring a(area.begin(), area.end());
    for (const wchar_t* reg : {L"eu", L"us", L"jp"}) {
        std::wstring f = dir + L"\\assets\\gcx\\" + reg + L"\\_bp\\scenerio_stage_" + a + L".gcx";
        if (GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}
unsigned char* state_block();
void warp_apply(const char* area, const int32_t* pos = nullptr) {
    auto* sb = state_block();
    if (!sb) { logf("warp: no state block"); return; }
    std::memmove(sb + 0xC8, sb + 0xC4, 0xC);
    uint32_t cur = *reinterpret_cast<uint32_t*>(sb + 0xBC);
    *reinterpret_cast<uint32_t*>(sb + 0xC4) = cur; *reinterpret_cast<uint32_t*>(sb + 0xD4) = cur;
    char name[16]; std::snprintf(name, sizeof name, "%s", area);
    char from[16]; std::snprintf(from, sizeof from, "%s", reinterpret_cast<const char*>(sb + 0x2C));
    reinterpret_cast<void (*)(uint32_t, const char*)>(g_base + 0x069D10)(cur, name);
    if (pos) {   // load -p fields (+0xD8..) and the player position the next stage starts the player at (+0xE8.., ints; seen live)
        std::memcpy(sb + 0xD8, &pos[0], 4); std::memcpy(sb + 0xDC, &pos[1], 4); std::memcpy(sb + 0xE0, &pos[2], 4);
        std::memcpy(sb + 0xE8, &pos[0], 4); std::memcpy(sb + 0xEC, &pos[1], 4); std::memcpy(sb + 0xF0, &pos[2], 4);
    }
    at<uint32_t>(0x1540058) = 0x11;
    logf("warp: load '%s' requested at epoch %u tick %u (from %s)%s", name, g_ls_epoch, g_ls_T, from, pos ? " with a start position" : "");
}
void toast(const char* s);
// "" when scheduled, else why not
const char* warp_request(std::string area, const int32_t* pos = nullptr) {
    for (auto& c : area) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (g_ls_role != 1) return "ONLY THE HOST CAN WARP";
    if (!g_ls_active || g_ls_off) return "NOT NOW (CO-OP IS NOT RUNNING)";
    if (area.size() < 3 || area.size() > 7 || area.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) return "NO SUCH AREA";
    if (!stage_file_exists(area)) return "NO SUCH AREA";
    if (g_wp.have) return "A WARP IS ALREADY ON ITS WAY";
    WarpReq w; w.seq = ++g_wp_seq; w.epoch = g_ls_epoch; w.tick = g_ls_T + static_cast<uint32_t>(std::max(guest_delay(), host_delay())) + 3; std::snprintf(w.area, sizeof w.area, "%s", area.c_str()); w.have = true;   // the tick: past both players' inputs in flight (the guest can run at most the host delay ahead of the host)
    if (pos) { w.has_pos = true; std::memcpy(w.pos, pos, sizeof w.pos); }
    g_wp_tx = w; g_wp = w;
    logf("warp: host asks for '%s' at epoch %u tick %u", w.area, w.epoch, w.tick);
    return "";
}
bool g_save_dry = false;   // config "savedry 1" (tests): the host's handlers report success without writing
uint64_t g_saves_blocked = 0;
std::string g_toast; uint64_t g_toast_until = 0;
void toast(const char* s) { g_toast = s; g_toast_until = GetTickCount64() + 4000; }
uint32_t g_ls_remote_max = 0;
bool g_ls_remote_any = false;   // an input of the peer's arrived in this epoch (its first may be tick 0: the host with host delay 0)
LsPacket g_ls_last{};
SafetyHookInline g_padpost_hook;
const unsigned char kNeutral[kIn] = {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0x80, 0x80, 0x80, 0x80};

// ---- adaptive guest delay ----------------------------------------------------------------------------
// The guest delay (g_ls_delay, the guest's input for T + delay) is chosen once per session from the
// lobby's pings; a slower or jittery link then ran held (60+-60 ms at delay 3: 33 ticks/s). The host
// measures the slack of the guest's inputs (lat_ready -> dl_observe) and raises the delay quickly when
// ticks wait for them, lowers it slowly when they arrive well ahead (dl_control). A change is announced
// like a warp: the host picks a tick S past every input in flight (dl_announce) and sends it in every
// lockstep packet; both copies switch g_ls_delay at the start of S (ls_pre_tick -> dl_apply).
// Tick T still uses slot T on both copies (the guest's g_ls_local[T], the host's g_ls_remote[T]); only
// the guest's schedule moves, and the guest settles it before a slot is written and sent
// (ls_place_capture): every slot from the epoch's first guest tick on is written exactly once, in
// order, and never rewritten after it was sent. Raising by n leaves n slots without a capture: they
// repeat the slot before (one-shot fields cleared, so no new press, sound or look pick). Lowering by
// k gives k captures no slot of their own: each is carried and merged into the next written slot
// (presses kept). So a late switch on one copy costs holds, never a desync. Off with an explicit
// "delay N" or "hold 0" (slack is measured at the hold decision); bridge ls.adapt overrides it, and
// ls.delay announces a change by hand. The guest follows announcements whatever its own settings.
struct DelayChange { uint32_t seq = 0, epoch = 0, tick = 0; int value = 0; bool have = false; };
DelayChange g_dl, g_dl_tx;   // g_dl: to apply on this copy; g_dl_tx: the host's latest, sent in every packet
uint32_t g_dl_seq = 0, g_dl_done = 0, g_dl_done_epoch = 0;
uint32_t g_dl_seen = 0;      // guest: the newest change seq taken (the host's seq only grows; reset with the numbering)
int g_dl_prev = 0;           // the guest delay before the last applied change (the guest's packets from before S carry it)
unsigned char g_dl_carry[kIn]; bool g_dl_carry_have = false; int64_t g_dl_carry_qpc = 0;   // guest: a capture whose slot already went out
uint64_t g_dl_filled = 0, g_dl_merged = 0, g_dl_carried = 0, g_dl_ups = 0, g_dl_downs = 0, g_dl_dropped = 0, g_dl_late = 0;
struct DlHist { uint32_t epoch, tick; int from, to; };
DlHist g_dl_hist[16]; uint32_t g_dl_hist_n = 0;
int g_dl_override = -1;      // bridge ls.adapt {on}: -1 none, 0 off, 1 on (even with an explicit delay)
bool dl_adapt_on() { return g_hold_on && (g_dl_override >= 0 ? g_dl_override == 1 : g_dl_adapt_cfg && !g_delay_explicit); }
// Controller state (host). Observations: one per tick that passed the hold decision with the guest's
// input in hand (slack ms, held for INPUT, its first hold check's QPC). The window restarts at each
// epoch, at each applied change's settle tick (S + new delay + 30: its first slot plus half a
// second) and during an outage.
struct DlObs { float slack; bool held; int64_t q; };
constexpr uint32_t kDlObsN = 600;
DlObs g_dl_obs[kDlObsN]; uint32_t g_dl_obs_n = 0;
uint32_t g_dl_settle = 0, g_dl_settle_epoch = 0;
ULONGLONG g_dl_outage_ms = 0, g_dl_last_raise_ms = 0, g_dl_frozen_until = 0;   // frozen: ~0 = until the late ticks clear, a lowering or a new epoch
int g_dl_raise_run = 0, g_dl_noimp = 0;   // raises in the current run; windows after the last raise that showed no gain
int g_dl_base_late = 0; float g_dl_base_p5 = 0; double g_dl_base_rate = 0;   // the window that triggered the last raise
bool g_dl_slow_logged = false;
uint32_t g_dl_ctl_seq = 0;   // the controller's latest change (dl_apply notes it as this session's adapted delay)
// The guest's own pass cost (its packets' gpass1, the mean of its last 60 passes in ms): at
// kDlSlowPassMs or more it cannot keep 60 ticks/s itself (a vsync-bound pass, about 17 ms, still
// can), and when the ticks also run near what that pass allows (rate * pass >= 900: within 10 % of
// 1000 / pass) the guest is the limit and no delay helps. Ticks well below it are latency-limited
// (a slow guest on a slow link): raises go on.
int g_dl_gpass = -1; ULONGLONG g_dl_gpass_ms = 0;
constexpr int kDlSlowPassMs = 18;
bool dl_guest_report(ULONGLONG now) { return g_dl_gpass >= 0 && g_dl_gpass_ms && now - g_dl_gpass_ms < 2000; }
bool dl_guest_slow(ULONGLONG now, double rate) { return dl_guest_report(now) && g_dl_gpass >= kDlSlowPassMs && rate * g_dl_gpass >= 900.0; }
// The largest single raise: a raise by n writes n + 1 slots in the guest's pass S, and an ordinary
// packet carries the newest 8 inputs; past 7 the oldest filled slots reach the host only through a
// held host's need reply (a hold of a round trip at the switch).
constexpr int kDlRaiseStepMax = 7;
// This session's adapted delay (host): the controller's last raise (noted when announced, so one an
// epoch end dropped still counts) or its last applied lowering. An epoch start (ls_epoch_begin) and
// the next game's pick (host_pick_delay) start from it when it is higher.
int g_dl_sess_val = 0; uint32_t g_dl_sess_nonce = 0;
void dl_sess_note(int v) { g_dl_sess_val = v; g_dl_sess_nonce = g_session_nonce; }
int dl_sess_value() { return g_dl_sess_val > 0 && g_dl_sess_nonce == g_session_nonce ? g_dl_sess_val : 0; }
int64_t qpc_now(); int64_t qpc_freq();
void dl_ctl_reset() {
    g_dl_obs_n = 0; g_dl_settle = 0; g_dl_settle_epoch = 0; g_dl_outage_ms = 0;
    g_dl_raise_run = g_dl_noimp = 0; g_dl_frozen_until = 0; g_dl_slow_logged = false;
}
// Lobby start, resync restart, rejoin: nothing pending survives a new numbering.
void dl_reset() {
    g_dl = DelayChange{}; g_dl_tx = DelayChange{}; g_dl_done = g_dl_done_epoch = 0; g_dl_seen = 0;
    g_dl_carry_have = false; dl_ctl_reset(); g_dl_frozen_until = 0; g_dl_last_raise_ms = 0;
    g_dl_gpass = -1; g_dl_gpass_ms = 0;   // (g_dl_sess_val stays: it belongs to the session, see dl_sess_value)
}
// "" when scheduled, else why not. min_ticks (test tool ls.delay): S at least that far ahead.
const char* dl_announce(int value, const char* why, uint32_t min_ticks = 0) {
    if (g_ls_role != 1) return "only the host announces";
    if (!g_ls_active || g_ls_off || g_ls_dead) return "lockstep is not running";
    if (g_dl.have) return "a change is already on its way";
    if (g_ls_T < 60) return "too early in the epoch";
    // One change at a time, and the next only once the guest has surely run past the last one's tick
    // (this copy's tick T needs the guest's slot T, written in a guest pass >= T - the larger delay):
    // packets carry only the latest change, so one built after a new announcement must not be the
    // first to reach a guest that has not applied the previous change yet.
    if (g_dl_tx.seq && g_dl_tx.epoch == g_ls_epoch && g_ls_T < g_dl_tx.tick + static_cast<uint32_t>(std::max(guest_delay(), g_dl_prev)) + 2) return "the last change is still in flight";
    value = std::clamp(value, 1, 15);
    if (value == guest_delay()) return "no change";
    DelayChange c; c.seq = ++g_dl_seq; c.epoch = g_ls_epoch; c.value = value; c.have = true;
    c.tick = g_ls_T + static_cast<uint32_t>(std::max(guest_delay(), host_delay())) + 3;   // as warps / saves: the guest has it before it can run that tick
    c.tick = std::max(c.tick, g_ls_T + min_ticks);
    g_dl_tx = c; g_dl = c;
    logf("delay: host announces guest delay %d -> %d at epoch %u tick %u (now %u; %s)", guest_delay(), value, c.epoch, c.tick, g_ls_T, why);
    return "";
}
// ls_pre_tick, both copies: the announced change reaches its tick (or its epoch ended).
void dl_apply() {
    if (g_dl.epoch != g_ls_epoch) { ++g_dl_dropped; logf("delay: change %d for epoch %u tick %u dropped (now epoch %u)", g_dl.value, g_dl.epoch, g_dl.tick, g_ls_epoch); }
    else {
        if (g_ls_T != g_dl.tick) { ++g_dl_late; logf("delay: late (tick %u, wanted %u)", g_ls_T, g_dl.tick); }
        int from = guest_delay();
        g_dl_prev = from; g_ls_delay = std::max(1, g_dl.value);
        g_dl_hist[g_dl_hist_n++ % 16] = DlHist{g_ls_epoch, g_ls_T, from, g_ls_delay};
        if (g_ls_delay > from) ++g_dl_ups; else if (g_ls_delay < from) ++g_dl_downs;
        if (g_ls_role == 1 && g_ls_delay < from) g_dl_frozen_until = 0;   // a lowering: raises may resume
        if (g_ls_role == 1 && g_dl.seq == g_dl_ctl_seq) dl_sess_note(g_ls_delay);
        logf("delay: guest delay %d -> %d at epoch %u tick %u", from, g_ls_delay, g_ls_epoch, g_ls_T);
        if (g_ls_role == 1) { g_dl_settle = g_ls_T + static_cast<uint32_t>(g_ls_delay) + 30; g_dl_settle_epoch = g_ls_epoch; g_dl_obs_n = 0; }
    }
    g_dl_done = g_dl.seq; g_dl_done_epoch = g_dl.epoch; g_dl.have = false;
}
// lat_ready (host): the slack of the guest's input for tick T.
void dl_observe(uint32_t T, float slack, bool held) {
    if (g_ls_role != 1) return;
    if (g_dl_settle_epoch == g_ls_epoch && T < g_dl_settle) return;
    g_dl_obs[g_dl_obs_n++ % kDlObsN] = DlObs{slack, held, qpc_now()};
}
// lo2: the second-smallest slack; p5: the 5th percentile (with 60: the third-smallest); rate_t: ticks/s
// without the two longest gaps (a single stall does not read as a hold-limited rate).
struct DlWin { uint32_t n = 0; int held = 0, late = 0; float p10 = 0, p5 = 0, lo2 = 0; double rate = 0, rate_t = 0; };
DlWin dl_window(uint32_t last) {
    DlWin w; w.n = std::min({last, g_dl_obs_n, kDlObsN});
    if (!w.n) return w;
    std::vector<float> s; s.reserve(w.n);
    int64_t q0 = 0, q1 = 0, prev = 0, gap1 = 0, gap2 = 0;   // the two longest gaps between observations
    for (uint32_t i = g_dl_obs_n - w.n; i < g_dl_obs_n; ++i) {
        const DlObs& o = g_dl_obs[i % kDlObsN];
        s.push_back(o.slack); if (o.held) ++w.held; if (o.slack < 0) ++w.late;
        if (i == g_dl_obs_n - w.n) q0 = o.q;
        else { int64_t g = o.q - prev; if (g > gap1) { gap2 = gap1; gap1 = g; } else if (g > gap2) gap2 = g; }
        prev = o.q; q1 = o.q;
    }
    std::sort(s.begin(), s.end());
    w.p10 = s[std::min<size_t>(s.size() - 1, s.size() / 10)];
    w.p5 = s[std::min<size_t>(s.size() - 1, s.size() / 20)];
    w.lo2 = s[std::min<size_t>(s.size() - 1, 1)];
    if (w.n >= 2 && q1 > q0) w.rate = (w.n - 1) * static_cast<double>(qpc_freq()) / static_cast<double>(q1 - q0);
    if (w.n >= 6 && q1 - q0 > gap1 + gap2) w.rate_t = (w.n - 3) * static_cast<double>(qpc_freq()) / static_cast<double>(q1 - q0 - gap1 - gap2);
    else w.rate_t = w.rate;
    return w;
}
// ls_post_tick (host, after ++g_ls_T): raise fast, lower slowly.
// Raise: in the last 60 observations >= 6 late (an INPUT-held tick counts: its slack is negative; a
// 2-3 frame guest stutter is not latency), straight to the delay that covers the lateness, capped at
// adaptmax: the current delay + ticks of the 5th-percentile slack + 1; when INPUT holds limited the
// ticks (>= 6 held, under 56 ticks/s), at least what a hold-limited lockstep needs: it runs about
// delay ticks per round trip (the guest runs tick T after the host's sample of T arrives, and its
// input for T + delay reaches the host a trip later), so the round trip is delay / rate and 60/s
// needs delay * 60 / rate + 1 (the slack alone understates it: it is measured against ticks the
// holds already slowed). The next window (from the settle tick) may raise again while still late.
// No raise while the guest reports its own pass at kDlSlowPassMs or more and the ticks run near what
// that pass allows (a slow guest: no delay helps; dl_guest_slow). Each raise is at most
// kDlRaiseStepMax. Without that report (an older guest): when the first window after a raise shows
// no gain over the window that triggered it (late count down by a quarter, the 5th percentile up by
// 12 ms, or the rate up by 15 %), one more window is waited for; no gain there either: no raise until
// the late ticks clear (under 3 of 60), a lowering, a new epoch or a report. The delay is never
// lowered for it.
// Lower: 600 observations (10 s) with no INPUT hold, p10 >= adaptlo and the second-smallest slack >=
// one tick + 5 ms, 20 s after the last raise, by 1. No cycling: the lowering moves the slack by 16.7
// ms, so at most one observation in 600 can turn late (about 1 late tick per 10 s), far below the
// raise trigger's 6 in 60.
// Outage (no packet for 150 ms, or one INPUT hold past 750 ms): silence, not latency; the window is
// cleared until 3 s after it.
void dl_control() {
    if (g_ls_role != 1 || !g_ls_active || g_ls_dead || g_ls_off || !g_ls_remote_any || !dl_adapt_on()) return;
    uint32_t T = g_ls_T;
    if (T < 120 || g_dl.have) return;
    if (g_dl_settle_epoch == g_ls_epoch && T < g_dl_settle) return;
    ULONGLONG now = GetTickCount64();
    if (g_dl_outage_ms && now - g_dl_outage_ms < 3000) { g_dl_obs_n = 0; return; }
    int d = guest_delay();
    if (g_dl_obs_n >= 60) {
        DlWin w = dl_window(60);
        if (g_dl_frozen_until && w.late < 3) {
            logf("delay: the late ticks cleared (%d of 60 at delay %d): raises allowed again", w.late, d);
            g_dl_frozen_until = 0; g_dl_raise_run = g_dl_noimp = 0;
        }
        bool report = dl_guest_report(now);   // the guest reports its pass cost: the no-gain fallback is not needed
        if (report && g_dl_frozen_until == ~0ULL) {
            logf("delay: the guest reports its pass at %d ms (not a slow guest): raises allowed again", g_dl_gpass);
            g_dl_frozen_until = 0; g_dl_raise_run = g_dl_noimp = 0;
        }
        if (w.late >= 6) {
            if (dl_guest_slow(now, w.rate_t)) {
                if (!g_dl_slow_logged) { g_dl_slow_logged = true; logf("delay: %d of 60 late at delay %d, but the guest's own pass takes %d ms (it cannot keep 60 ticks/s): no raise while it does", w.late, d, g_dl_gpass); }
                g_dl_raise_run = g_dl_noimp = 0;   // a later raise is not judged against windows from before
                return;
            }
            if (g_dl_slow_logged) { g_dl_slow_logged = false; logf("delay: the guest's pass is down to %d ms: raises allowed again", g_dl_gpass); }
            if (now < g_dl_frozen_until || d >= g_dl_max) return;
            if (g_dl_raise_run > 0 && !report) {   // no report from the guest: a window after the last raise, still late: did the raise help?
                bool gain = w.late * 4 <= g_dl_base_late * 3 || w.p5 >= g_dl_base_p5 + 12.0f || w.rate_t >= g_dl_base_rate * 1.15;
                if (!gain) {
                    if (++g_dl_noimp >= 2) {
                        g_dl_frozen_until = ~0ULL; g_dl_noimp = 0; g_dl_raise_run = 0;
                        logf("delay: the raise to %d did not lower the late ticks (%d of 60 late, p5 %.1f ms, %.1f ticks/s; before it %d, %.1f ms, %.1f ticks/s), twice: a slow guest, not latency? No raise until they clear, a lowering or a new epoch (delay stays %d)",
                             d, w.late, w.p5, w.rate_t, g_dl_base_late, g_dl_base_p5, g_dl_base_rate, d);
                        return;
                    }
                    logf("delay: no gain yet from the raise to %d (%d of 60 late, p5 %.1f ms; before it %d, %.1f ms): one more window before the next raise", d, w.late, w.p5, g_dl_base_late, g_dl_base_p5);
                    g_dl_obs_n = 0;   // a fresh window
                    return;
                }
                g_dl_noimp = 0;
            }
            int by_slack = d + static_cast<int>(std::ceil(-std::min(w.p5, 0.0f) / (1000.0f / 60.0f))) + 1;
            int by_rate = w.held >= 6 && w.rate_t > 0 && w.rate_t < 56 ? static_cast<int>(std::ceil(d * 60.0 / w.rate_t)) + 1 : 0;
            int to = std::clamp(std::max(by_slack, by_rate), d + 1, std::min(g_dl_max, d + kDlRaiseStepMax));
            char why[160]; std::snprintf(why, sizeof why, "raise: %d held, %d late of 60, p5 %.1f p10 %.1f ms, %.1f ticks/s; covers: slack %d, rate %d", w.held, w.late, w.p5, w.p10, w.rate_t, by_slack, by_rate);
            if (!*dl_announce(to, why)) {
                g_dl_ctl_seq = g_dl.seq; dl_sess_note(to);
                g_dl_base_late = w.late; g_dl_base_p5 = w.p5; g_dl_base_rate = w.rate_t;
                ++g_dl_raise_run; g_dl_noimp = 0; g_dl_last_raise_ms = now;
            }
            return;
        }
        if (g_dl_slow_logged) { g_dl_slow_logged = false; logf("delay: the late ticks cleared (guest pass %d ms)", g_dl_gpass); }
        g_dl_raise_run = 0; g_dl_noimp = 0;
    }
    if (g_dl_obs_n >= kDlObsN && d > std::max(1, g_dl_min) && (!g_dl_last_raise_ms || now - g_dl_last_raise_ms >= 20000)) {
        DlWin w = dl_window(kDlObsN);
        if (w.held == 0 && w.p10 >= static_cast<float>(g_dl_lo_ms) && w.lo2 >= 1000.0f / 60 + 5) {
            // Lower in proportion to the headroom: after k ticks less, the second-smallest slack of the
            // last 600 must still be >= 5 ms, with one more tick kept in hand (jitter); 1..4 per step.
            int k = std::clamp(static_cast<int>(std::floor((w.lo2 - 5.0f) / (1000.0f / 60.0f))) - 1, 1, 4);
            int to = std::max(std::max(1, g_dl_min), d - k);
            char why[112]; std::snprintf(why, sizeof why, "lower: no hold in 600, p10 %.1f lo2 %.1f ms, %.1f ticks/s; by %d", w.p10, w.lo2, w.rate, d - to);
            if (!*dl_announce(to, why)) g_dl_ctl_seq = g_dl.seq;
        }
    }
}
Value dl_value() {
    Value o = Value::object();
    ULONGLONG now = GetTickCount64();
    o.set("on", dl_adapt_on()); o.set("cfg", g_dl_adapt_cfg); o.set("override", static_cast<double>(g_dl_override)); o.set("explicit", g_delay_explicit);
    o.set("min", static_cast<double>(g_dl_min)); o.set("max", static_cast<double>(g_dl_max)); o.set("loMs", static_cast<double>(g_dl_lo_ms));
    o.set("delay", static_cast<double>(guest_delay())); o.set("gd0", static_cast<double>(g_ls_gd0)); o.set("prev", static_cast<double>(g_dl_prev));
    if (g_dl.have) {
        Value p = Value::object();
        p.set("seq", static_cast<double>(g_dl.seq)); p.set("epoch", static_cast<double>(g_dl.epoch)); p.set("tick", static_cast<double>(g_dl.tick)); p.set("value", static_cast<double>(g_dl.value));
        o.set("pending", p);
    } else o.set("pending", Value());
    o.set("ups", static_cast<double>(g_dl_ups)); o.set("downs", static_cast<double>(g_dl_downs));
    o.set("filled", static_cast<double>(g_dl_filled)); o.set("merged", static_cast<double>(g_dl_merged)); o.set("carried", static_cast<double>(g_dl_carried));
    o.set("dropped", static_cast<double>(g_dl_dropped)); o.set("late", static_cast<double>(g_dl_late));
    Value h = Value::array();
    for (uint32_t i = g_dl_hist_n > 16 ? g_dl_hist_n - 16 : 0; i < g_dl_hist_n; ++i) {
        const DlHist& e = g_dl_hist[i % 16];
        Value x = Value::object();
        x.set("epoch", static_cast<double>(e.epoch)); x.set("tick", static_cast<double>(e.tick)); x.set("from", static_cast<double>(e.from)); x.set("to", static_cast<double>(e.to));
        h.push(x);
    }
    o.set("history", h);
    if (g_ls_role == 1) {
        DlWin w60 = dl_window(60), w600 = dl_window(kDlObsN);
        Value w = Value::object();
        w.set("n", static_cast<double>(std::min(g_dl_obs_n, kDlObsN)));
        w.set("p10", static_cast<double>(w600.p10)); w.set("lo2", static_cast<double>(w600.lo2)); w.set("held", static_cast<double>(w600.held));
        w.set("p10_60", static_cast<double>(w60.p10)); w.set("p5_60", static_cast<double>(w60.p5)); w.set("rateT60", w60.rate_t); w.set("held60", static_cast<double>(w60.held)); w.set("late60", static_cast<double>(w60.late)); w.set("rate60", w60.rate);
        o.set("window", w);
        o.set("settleTick", static_cast<double>(g_dl_settle));
        o.set("frozenMs", g_dl_frozen_until == ~0ULL ? -1.0 : static_cast<double>(g_dl_frozen_until > now ? g_dl_frozen_until - now : 0));   // -1: until the late ticks clear, a lowering or a new epoch
        o.set("outageAgoMs", g_dl_outage_ms ? static_cast<double>(now - g_dl_outage_ms) : -1.0);
        o.set("lastRaiseAgoMs", g_dl_last_raise_ms ? static_cast<double>(now - g_dl_last_raise_ms) : -1.0);
        o.set("raiseRun", static_cast<double>(g_dl_raise_run)); o.set("noGain", static_cast<double>(g_dl_noimp));
        o.set("guestPassMs", g_dl_gpass_ms ? static_cast<double>(g_dl_gpass) : -1.0); o.set("slowGuest", dl_guest_slow(now, w60.rate_t));
        o.set("sessionDelay", static_cast<double>(dl_sess_value()));
    }
    return o;
}

// Fingerprint parts per tick, logged by each copy at the first desync so the two logs can be compared.
// head: the state block's first 0x200 bytes (the hashed part "block"), logged as hex for the desync
// tick and the one before, so the two logs name the differing offset (256 KB for the ring).
struct FpParts { uint32_t tick, actors, rng0, rng1, rng2, block, p1, p2, guard, snd; uint32_t lv[12]; uint16_t cnt[12]; std::vector<uint32_t> list[12]; unsigned char head[0x200]; };
void inert_update(unsigned char*);
FpParts g_fp_parts[kRing];
void ls_log_parts(uint32_t tick) {
    for (uint32_t t = tick >= 2 ? tick - 2 : 0; t <= tick; ++t) {
        const FpParts& f = g_fp_parts[t % kRing];
        if (f.tick != t) continue;
        logf("lockstep: parts tick %u: actors %08X rng %08X %08X %08X block %08X p1 %08X p2 %08X guard %08X", t, f.actors, f.rng0, f.rng1, f.rng2, f.block, f.p1, f.p2, f.guard);
        char lv[400] = {}; size_t n = 0;
        for (int i = 0; i < 12 && n < sizeof lv - 24; ++i) n += std::snprintf(lv + n, sizeof lv - n, " L%d:%u/%08X", i, f.cnt[i], f.lv[i]);
        logf("lockstep:   levels tick %u:%s", t, lv);
        logf("lockstep:   sound tick %u: %08X", t, f.snd);
        if (t + 1 >= tick)   // the desync tick and the one before: compare the two logs offline
            for (int o = 0; o < 0x200; o += 16) {
                char hx[64]; size_t k = 0;
                for (int i = 0; i < 16; ++i) k += std::snprintf(hx + k, sizeof hx - k, "%02X", f.head[o + i]);
                logf("lockstep:   block tick %u +%03X: %s", t, o, hx);
            }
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

// ---- latency instrumentation (debug: bridge ls.lat, ls.state, one log line a minute) ---------------
// Timed with QueryPerformanceCounter: one clock for both copies on one PC, so a test matches the
// host's press with the guest's use of it by epoch and tick (lag_test.py). Two rings of 64 events:
// - local: a button newly on in this copy's captured input (ls_pads, against the previous capture):
//   the capture time, the time its tick ran (its inputs chosen in ls_pads) and the next ls_pads
//   start (the pass after it, whose time daemon presents the frame drawn from it: a stand-in for
//   the screen time);
// - remote: a button newly on in the peer's input for a tick (against its tick before): the time
//   the tick ran and the next ls_pads start.
// Pass cost: the hold decision (not held) to the end of hooked_frame (the pass, Present included).
// Slack: for each tick that runs, the time of its first hold check minus the arrival of the peer's
// input for it (and on the guest the host's sound sample); negative = it came late (a spin or a
// hold). Arrival is when ls_receive read it, so it is only as fine as the reads (the frame start,
// the pad actor, the hold spin). Holds by reason: counted at each hold start and each held frame.
// Read-only for the simulation: nothing here is sent or reaches game memory.
struct LatEv { uint32_t seq, epoch, tick, bits; int64_t cap, ran, next; };
constexpr int kLatN = 64;
LatEv g_lat_local[kLatN], g_lat_remote[kLatN];
uint32_t g_lat_seq = 0, g_lat_nl = 0, g_lat_nr = 0;   // event numbers; events pushed per ring
uint32_t g_lat_prev_cap = 0, g_lat_prev_remote = 0;  // buttons of the previous capture / remote input
int64_t g_ls_remote_rx[kRing], g_snd_remote_rx[kRing];   // QPC when each slot of g_ls_remote / g_snd_remote first arrived
int64_t qpc_now() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
int64_t qpc_freq() { static int64_t f = 0; if (!f) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = q.QuadPart ? q.QuadPart : 1; } return f; }
double qpc_ms(int64_t t) { return static_cast<double>(t) * 1000.0 / static_cast<double>(qpc_freq()); }
// The last 1024 values of a measure (ms) and a running count / max; percentiles on demand.
constexpr size_t kLatKeep = 8192;   // kept values per stat: about 136 s at 60/s, so a run and a minute fit
struct LatStat {
    float v[kLatKeep] = {}; uint64_t n = 0; float max_all = -1e9f, min_all = 1e9f;
    void add(float x) { v[n % kLatKeep] = x; ++n; if (x > max_all) max_all = x; if (x < min_all) min_all = x; }
    void reset() { n = 0; max_all = -1e9f; min_all = 1e9f; }
    Value value() const {
        Value o = Value::object();
        size_t k = static_cast<size_t>(std::min<uint64_t>(n, kLatKeep));
        o.set("n", static_cast<double>(n)); o.set("kept", static_cast<double>(k));
        if (!k) return o;
        std::vector<float> s(v, v + k); std::sort(s.begin(), s.end());
        double sum = 0; for (float x : s) sum += x;
        auto pct = [&](int p) { return static_cast<double>(s[std::min(k - 1, k * static_cast<size_t>(p) / 100)]); };
        o.set("avg", sum / static_cast<double>(k)); o.set("min", static_cast<double>(s.front()));
        o.set("p10", pct(10)); o.set("p50", pct(50)); o.set("p90", pct(90)); o.set("p99", pct(99));
        o.set("max", static_cast<double>(s.back())); o.set("maxAll", static_cast<double>(max_all));
        o.set("minAll", static_cast<double>(min_all));
        return o;
    }
    // "p10/p50/p90/max" (low: ".../min") of the values added since count 'from' (at most the kept ones)
    void text(char* b, size_t bn, uint64_t from, bool low) const {
        size_t k = static_cast<size_t>(std::min<uint64_t>(n - std::min(from, n), kLatKeep));
        if (!k) { std::snprintf(b, bn, "-"); return; }
        std::vector<float> s; s.reserve(k);
        for (uint64_t i = n - k; i < n; ++i) s.push_back(v[i % kLatKeep]);
        std::sort(s.begin(), s.end());
        auto pct = [&](int p) { return s[std::min(k - 1, k * static_cast<size_t>(p) / 100)]; };
        std::snprintf(b, bn, "%.1f/%.1f/%.1f/%.1f", pct(10), pct(50), pct(90), low ? s.front() : s.back());
    }
};
LatStat g_lat_pass, g_lat_slack_in, g_lat_slack_snd;
// guest (ls_fill): the mean cost of its last 60 passes, ms + 1 (0: none yet), for the host's adaptive
// guest delay (dl_guest_slow); refreshed every 250 ms.
uint8_t dl_guest_pass1() {
    static ULONGLONG last = 0; static uint8_t v = 0;
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 250) return v;
    last = now;
    size_t k = static_cast<size_t>(std::min<uint64_t>(g_lat_pass.n, 60));
    if (!k) return v = 0;
    double sum = 0;
    for (size_t i = 0; i < k; ++i) sum += g_lat_pass.v[(g_lat_pass.n - 1 - i) % kLatKeep];
    return v = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(sum / static_cast<double>(k))), 0, 253) + 1);
}
enum { HR_INPUT, HR_SOUND, HR_CLOCK0, HR_RNG2K, HR_TEST, HR_OTHER, HR_N };
const char* const kHrName[HR_N] = {"INPUT", "SOUND", "CLOCK0", "RNG2K", "TEST", "other"};
uint64_t g_holds_by[HR_N], g_hold_frames_by[HR_N];
int hold_reason_idx(const char* why) {
    for (int i = 0; i < HR_OTHER; ++i) if (std::strcmp(why, kHrName[i]) == 0) return i;
    return HR_OTHER;
}
uint32_t g_lat_want_tick = 0xFFFFFFFFu, g_lat_want_epoch = 0, g_lat_done_tick = 0xFFFFFFFFu;
int64_t g_lat_want_qpc = 0;
void lat_epoch_reset() { g_lat_prev_cap = g_lat_prev_remote = 0; g_lat_want_tick = g_lat_done_tick = 0xFFFFFFFFu; }
// ls_pads, first thing: the ticks that ran in the previous ls_pads get their "next pass" time.
void lat_pads_start() {
    int64_t now = 0;
    for (LatEv* ring : {g_lat_local, g_lat_remote})
        for (int i = 0; i < kLatN; ++i) {
            LatEv& e = ring[i];
            if (e.seq && e.ran && !e.next && e.epoch == g_ls_epoch) { if (!now) now = qpc_now(); e.next = now; }
        }
}
// ls_pads, after the capture (filters applied): a newly pressed button in this copy's input for 'sched'
// (ls_place_capture: the written slot; cap: a carried capture's own time, 0 = now).
void lat_capture(uint32_t sched, const unsigned char* e, int64_t cap = 0) {
    uint32_t b; std::memcpy(&b, e + 4, 4);
    uint32_t nw = b & ~g_lat_prev_cap; g_lat_prev_cap = b;
    if (!nw) return;
    g_lat_local[g_lat_nl++ % kLatN] = LatEv{++g_lat_seq, g_ls_epoch, sched, nw, cap ? cap : qpc_now(), 0, 0};
}
// ls_pads, once tick T's inputs are chosen: local events of T ran now; a newly pressed button in the
// peer's input for T is a remote event.
void lat_ran(uint32_t T, const unsigned char* remote) {
    int64_t now = qpc_now();
    for (LatEv& e : g_lat_local) if (e.seq && !e.ran && e.epoch == g_ls_epoch && e.tick == T) e.ran = now;
    uint32_t b; std::memcpy(&b, remote + 4, 4);
    uint32_t nw = b & ~g_lat_prev_remote; g_lat_prev_remote = b;
    if (nw) g_lat_remote[g_lat_nr++ % kLatN] = LatEv{++g_lat_seq, g_ls_epoch, T, nw, 0, now, 0};
}
// The hold decision (ls_hold_frame) for the current tick: the first check's time is its "wanted" time.
void lat_want() {
    if (!g_ls_active) return;
    if (g_lat_want_tick != g_ls_T || g_lat_want_epoch != g_ls_epoch) { g_lat_want_tick = g_ls_T; g_lat_want_epoch = g_ls_epoch; g_lat_want_qpc = qpc_now(); }
}
// The tick passed the hold decision: slack of the data it needed (once per tick).
void lat_ready() {
    uint32_t T = g_ls_T;
    if (!g_ls_active || g_ls_dead || g_ls_off || g_lat_want_tick != T || g_lat_want_epoch != g_ls_epoch || g_lat_done_tick == T) return;
    g_lat_done_tick = T;
    if (T >= static_cast<uint32_t>(peer_first())) {
        const InSlot& r = g_ls_remote[T % kRing];
        if (r.have && r.epoch == g_ls_epoch && r.tick == T && g_ls_remote_rx[T % kRing]) {
            float sl = static_cast<float>(qpc_ms(g_lat_want_qpc - g_ls_remote_rx[T % kRing]));
            g_lat_slack_in.add(sl);
            extern ULONGLONG g_hold_since; extern const char* g_hold_reason;   // runs before hold_end: the hold this tick had, if any
            dl_observe(T, sl, g_hold_since != 0 && std::strcmp(g_hold_reason, "INPUT") == 0);
        }
    }
    if (g_ls_role == 2 && g_snd_sync) {
        const SndSlot& x = g_snd_remote[T % kRing];
        if (x.have && x.epoch == g_ls_epoch && x.tick == T && g_snd_remote_rx[T % kRing]) g_lat_slack_snd.add(static_cast<float>(qpc_ms(g_lat_want_qpc - g_snd_remote_rx[T % kRing])));
    }
}
Value lat_ev_value(const LatEv& e) {
    Value o = Value::object(); char b[16];
    o.set("seq", static_cast<double>(e.seq)); o.set("epoch", static_cast<double>(e.epoch)); o.set("tick", static_cast<double>(e.tick));
    std::snprintf(b, sizeof b, "%X", e.bits); o.set("bits", std::string(b));
    o.set("capMs", e.cap ? qpc_ms(e.cap) : 0.0); o.set("ranMs", e.ran ? qpc_ms(e.ran) : 0.0); o.set("nextMs", e.next ? qpc_ms(e.next) : 0.0);
    return o;
}
Value lat_holds_value(const uint64_t* by) {
    Value o = Value::object();
    for (int i = 0; i < HR_N; ++i) o.set(kHrName[i], static_cast<double>(by[i]));
    return o;
}
// One summary line a minute while lockstep runs (hooked_frame, once a second).
void lat_minute() {
    static ULONGLONG last = 0; static uint64_t holds0[HR_N], frames0[HR_N]; static uint32_t tick0 = 0, epoch0 = 0;
    static uint64_t pass0 = 0, sin0 = 0, ssnd0 = 0;   // each stat's count at the start of the minute
    ULONGLONG now = GetTickCount64();
    if (!g_ls_role) { last = 0; return; }
    if (!last) { last = now; std::memcpy(holds0, g_holds_by, sizeof holds0); std::memcpy(frames0, g_hold_frames_by, sizeof frames0); tick0 = g_ls_T; epoch0 = g_ls_epoch; pass0 = g_lat_pass.n; sin0 = g_lat_slack_in.n; ssnd0 = g_lat_slack_snd.n; return; }
    if (now - last < 60000) return;
    char pass[64], sin[64], ssnd[64], hb[160]; size_t n = 0;
    g_lat_pass.text(pass, sizeof pass, pass0, false); g_lat_slack_in.text(sin, sizeof sin, sin0, true); g_lat_slack_snd.text(ssnd, sizeof ssnd, ssnd0, true);
    for (int i = 0; i < HR_N; ++i)
        if (g_holds_by[i] != holds0[i] || g_hold_frames_by[i] != frames0[i])
            n += std::snprintf(hb + n, sizeof hb - n, " %s %llu/%llu", kHrName[i], static_cast<unsigned long long>(g_holds_by[i] - holds0[i]), static_cast<unsigned long long>(g_hold_frames_by[i] - frames0[i]));
    if (!n) std::snprintf(hb, sizeof hb, " none");
    logf("latency: %.0f s, %s ticks; delays host %d guest %d (changes up %llu down %llu); pass ms p10/p50/p90/max %s; holds/frames%s; slack ms p10/p50/p90/min input %s sound %s",
         (now - last) / 1000.0, epoch0 == g_ls_epoch ? std::to_string(g_ls_T - tick0).c_str() : "(new epoch)", host_delay(), guest_delay(),
         static_cast<unsigned long long>(g_dl_ups), static_cast<unsigned long long>(g_dl_downs), pass, hb, sin, ssnd);
    last = now; std::memcpy(holds0, g_holds_by, sizeof holds0); std::memcpy(frames0, g_hold_frames_by, sizeof frames0); tick0 = g_ls_T; epoch0 = g_ls_epoch; pass0 = g_lat_pass.n; sin0 = g_lat_slack_in.n; ssnd0 = g_lat_slack_snd.n;
}

bool lobby_handle(const char* data, int n, const sockaddr_in* from);
bool idle_take(const char* data, int n);
// ---- need-based retransmission ---------------------------------------------------------------------
// Every lockstep packet says what its sender still needs (need_in: its first tick without the
// peer's input, + 1 like need_snd, as with host delay 0 the guest needs the host's tick 0; need_snd: the guest's first tick without the host's sound sample; flags: held /
// wants clock0 / wants the tick-20 effect RNG / in an epoch). Every send builds a fresh packet whose
// 8 inputs (and the host's 8 samples) start at the peer's need when that is older than the newest 8,
// so a wait ends once the link works, at any delay (with only the newest 8 resent, delay >= 5 could
// leave a needed tick outside every packet). A held or asking peer is answered at once (at most every
// 10 ms). The previous epoch's rings and header are kept, so a peer still finishing an epoch this copy
// has left is answered too (its tail was never resent before).
constexpr uint8_t kFlHeld = 1, kFlWantClock0 = 2, kFlWantRng2k = 4, kFlInEpoch = 8;
uint32_t g_ls_newest_in = 0;
uint32_t g_peer_need_epoch = 0, g_peer_need_in = 0, g_peer_need_snd = 0;
uint8_t g_ls_flags = 0;
uint64_t g_need_replies = 0, g_prev_replies = 0;
ULONGLONG g_last_reply = 0;
struct PrevEpoch {
    uint32_t epoch = 0, clock0 = 0, frame0 = 0, rng2 = 0, world = 0, rng2k = 0, newest_in = 0, newest_snd = 0;
    bool rng2k_have = false; char area[16] = {};
};
PrevEpoch g_prev[2];          // [0] the epoch just left, [1] the one before (a very short epoch must not
InSlot g_prev_in[2][kRing];   //  push out the one the peer is still finishing)
SndSlot g_prev_snd[2][kRing];
std::vector<LsPacket> g_tail_q;   // net.sim lstail: the newest K lockstep packets, sent K packets late
void ls_tx(const LsPacket& pk) {
    if (g_netsim.lstail > 0) {
        g_tail_q.push_back(pk);
        if (static_cast<int>(g_tail_q.size()) <= g_netsim.lstail) return;
        LsPacket old = g_tail_q.front(); g_tail_q.erase(g_tail_q.begin());
        net_tx(&old, sizeof old);
        return;
    }
    net_tx(&pk, sizeof pk);
}
// Build a packet from the live rings (src -1) or a kept previous epoch's (src 0 / 1); peer_in /
// peer_snd: what the peer needs in that epoch (0 = not known; both are sent as tick + 1).
// fill: start the 8 inputs / samples at the peer's need when that is older than the newest 8 (only
// for replies to a held or asking peer: under steady lag the peer's need trails the newest ticks,
// which are merely in flight, and starting ordinary sends there kept the newest ticks out of every
// packet: 60+-60 ms at delay 15 ran at 48 ticks/s instead of 60).
void ls_fill(LsPacket& pk, int src, uint32_t peer_in, uint32_t peer_snd, bool fill) {
    pk = LsPacket{};
    pk.magic = kLsMagic;
    bool live = src < 0;
    const PrevEpoch& pv = g_prev[live ? 0 : src];
    const InSlot* in = live ? g_ls_local : g_prev_in[src];
    const SndSlot* snd = live ? g_snd_local : g_prev_snd[src];
    uint32_t epoch = live ? g_ls_epoch : pv.epoch;
    uint32_t newest = live ? g_ls_newest_in : pv.newest_in;
    uint32_t newest_snd = live ? g_ls_T : pv.newest_snd;
    pk.epoch = epoch;
    if (live) {
        pk.clock0 = g_ls_clock0; pk.frame0 = g_ls_frame0; pk.rng2 = g_ls_rng2; pk.world = g_ls_world; std::memcpy(pk.area, g_ls_area, 16);
        pk.rng2k = g_ls_rng2k; pk.rng2k_have = g_ls_rng2k_have && g_ls_role == 1;
        pk.p1look = g_p1_look_tag;
        if (g_ls_role == 1 && g_wp_tx.seq) { pk.wp_seq = g_wp_tx.seq; pk.wp_epoch = g_wp_tx.epoch; pk.wp_tick = g_wp_tx.tick; std::memcpy(pk.wp_area, g_wp_tx.area, sizeof pk.wp_area); pk.wp_has_pos = g_wp_tx.has_pos; std::memcpy(pk.wp_pos, g_wp_tx.pos, sizeof pk.wp_pos); }
        if (g_ls_role == 1) {   // the guest delay this epoch started with, and the latest guest delay change
            pk.gd0_1 = static_cast<uint8_t>(std::clamp(g_ls_gd0, 1, 30) + 1);
            if (g_dl_tx.seq) { pk.dl_seq = g_dl_tx.seq; pk.dl_epoch = g_dl_tx.epoch; pk.dl_tick = g_dl_tx.tick; pk.dl_value = static_cast<uint8_t>(g_dl_tx.value); }
        }
        if (g_ls_role == 2) pk.gpass1 = dl_guest_pass1();   // the guest's own pass cost, for the host's controller
        if (g_ls_role == 1 && g_sv_seq) { pk.sv_seq = g_sv_host.seq ? g_sv_host.seq : g_sv_seq; pk.sv_epoch = g_sv_host.epoch; pk.sv_tick = g_sv_host.tick; pk.sv_op = g_sv_host.op; pk.sv_res = g_sv_host.res; }
    } else {
        pk.clock0 = pv.clock0; pk.frame0 = pv.frame0; pk.rng2 = pv.rng2; pk.world = pv.world; std::memcpy(pk.area, pv.area, 16);
        pk.rng2k = pv.rng2k; pk.rng2k_have = pv.rng2k_have && g_ls_role == 1;
    }
    uint32_t first = newest >= 7 ? newest - 7 : 0;
    if (fill && peer_in && peer_in - 1 < first) first = peer_in - 1;
    while (first <= newest) {   // only ticks we actually have
        const InSlot& x = in[first % kRing];
        if (x.have && x.epoch == epoch && x.tick == first) break;
        ++first;
    }
    pk.first_tick = first;
    for (uint32_t t = first; t <= newest && pk.count < 8; ++t) {
        const InSlot& x = in[t % kRing];
        if (!(x.have && x.epoch == epoch && x.tick == t)) break;
        std::memcpy(pk.e[pk.count++], x.e, kIn);
    }
    if (g_ls_role == 1 && g_snd_sync) {   // the host's sound samples
        uint32_t sf = newest_snd >= 7 ? newest_snd - 7 : 0;
        if (fill && peer_snd && peer_snd - 1 < sf) sf = peer_snd - 1;
        while (sf <= newest_snd) { const SndSlot& x = snd[sf % kRing]; if (x.have && x.epoch == epoch && x.tick == sf) break; ++sf; }
        pk.snd_first = sf;
        for (uint32_t t = sf; t <= newest_snd && pk.snd_count < 8; ++t) {
            const SndSlot& x = snd[t % kRing];
            if (!(x.have && x.epoch == epoch && x.tick == t)) break;
            std::memcpy(&pk.snd[pk.snd_count++], &x.s, sizeof x.s);
        }
    }
    if (!live) return;
    if (g_ls_T > 0) {
        const FpSlot& f = g_fp_local[(g_ls_T - 1) % kRing];
        if (f.have && f.epoch == g_ls_epoch) { pk.fp_have = 1; pk.fp_tick = f.tick; pk.fp = f.fp; }
    }
    pk.my_T = g_ls_T;
    pk.delay1 = static_cast<uint8_t>(my_delay() + 1);
    pk.flags = g_ls_flags | (g_ls_active ? kFlInEpoch : 0);
    if (g_ls_active) {
        uint32_t pd = static_cast<uint32_t>(peer_delay());   // the peer's input exists from its first slot on (0: tick 0; the window is then just T)
        uint32_t lo = std::max(g_ls_T, static_cast<uint32_t>(peer_first()));
        pk.need_in = lo + pd + 1 + 1;   // tick + 1
        for (uint32_t t = lo; t <= lo + pd; ++t) {
            const InSlot& r = g_ls_remote[t % kRing];
            if (!(r.have && r.epoch == g_ls_epoch && r.tick == t)) { pk.need_in = t + 1; break; }
        }
        extern bool g_clock0_gaveup;
        if (g_ls_role == 2 && !g_ls_have_clock0 && !g_clock0_gaveup) pk.need_in = 0;   // the host delay may still change (delay1 adoption): a pre-adoption need must not stick in the host's max
        if (g_ls_role == 2 && g_snd_sync) {
            pk.need_snd = g_ls_T + 9 + 1;   // tick + 1: 0 means "none / not the guest"
            for (uint32_t t = g_ls_T; t < g_ls_T + 9; ++t) {
                const SndSlot& x = g_snd_remote[t % kRing];
                if (!(x.have && x.epoch == g_ls_epoch && x.tick == t)) { pk.need_snd = t + 1; break; }
            }
        }
    }
}
void ls_send() {
    bool known = g_peer_need_epoch == g_ls_epoch;
    ls_fill(g_ls_last, -1, known ? g_peer_need_in : 0, known ? g_peer_need_snd : 0, false);
    ls_tx(g_ls_last);
    ++g_ls_tx;
}
// Kept for the call sites: the newest local input tick the next packets carry.
void ls_build_packet(uint32_t newest_tick) { g_ls_newest_in = newest_tick; }
void ls_reply(int src, const LsPacket& req) {
    ULONGLONG now = GetTickCount64();
    if (now - g_last_reply < 10) return;
    g_last_reply = now;
    LsPacket r;
    if (src < 0) { bool known = g_peer_need_epoch == g_ls_epoch; ls_fill(r, -1, known ? g_peer_need_in : 0, known ? g_peer_need_snd : 0, true); ++g_need_replies; }
    else { ls_fill(r, src, req.need_in, req.need_snd, true); ++g_prev_replies; }
    ls_tx(r);
}
// The current epoch ends (a new one starts): keep its rings for a peer still finishing it.
void ls_forget_prev();
void ls_keep_prev() {
    if (!g_ls_epoch) { ls_forget_prev(); return; }
    g_prev[1] = g_prev[0];
    std::memcpy(g_prev_in[1], g_prev_in[0], sizeof g_prev_in[0]);
    std::memcpy(g_prev_snd[1], g_prev_snd[0], sizeof g_prev_snd[0]);
    PrevEpoch& v = g_prev[0];
    v.epoch = g_ls_epoch; v.clock0 = g_ls_clock0; v.frame0 = g_ls_frame0; v.rng2 = g_ls_rng2;
    v.world = g_ls_world; std::memcpy(v.area, g_ls_area, 16); v.rng2k = g_ls_rng2k; v.rng2k_have = g_ls_rng2k_have;
    v.newest_in = g_ls_newest_in; v.newest_snd = g_ls_T;
    std::memcpy(g_prev_in[0], g_ls_local, sizeof g_prev_in[0]);
    std::memcpy(g_prev_snd[0], g_snd_local, sizeof g_prev_snd[0]);
    g_tail_q.clear();
}
// The epoch counter is reset (a lobby start, a resync's restart): nothing kept from before may be
// sent as data of the new numbering, and the peer's recorded needs belong to the old numbering.
// Test gear sets (ls.gearload) are switched off: both copies pass here at the same restart.
void ls_forget_prev() {
    if (!g_gear_on.empty()) { logf("gear: test sets switched off (epochs restart)"); g_gear_on.clear(); }
    g_gear_reqs.clear(); g_gear_retry.clear();
    g_prev[0] = PrevEpoch{}; g_prev[1] = PrevEpoch{};
    std::memset(g_prev_in, 0, sizeof g_prev_in); std::memset(g_prev_snd, 0, sizeof g_prev_snd);
    g_peer_need_epoch = g_peer_need_in = g_peer_need_snd = 0;
    g_tail_q.clear();
    dl_reset();   // a pending guest delay change belongs to the old numbering
}
void ls_receive() {
    // A datagram-sized buffer (save chunks are larger than a lockstep packet) and the sender's
    // address for the lobby (a new player's HELLO while hosting needs it).
    alignas(8) char buf[2048];
    LsPacket pk;
    for (int i = 0; i < 256; ++i) {
        sockaddr_in from{}; int fl = sizeof from;
        int n = recvfrom(g_sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n <= 0) { if (n < 0) net_note_err("recv"); break; }
        if (lobby_handle(buf, n, &from)) continue;
        if (idle_take(buf, n)) continue;
        if (n != static_cast<int>(sizeof pk)) continue;
        std::memcpy(&pk, buf, sizeof pk);
        if (pk.magic != kLsMagic || pk.count > 8) continue;
        ++g_ls_rx;
        peer_alive();
        if (pk.flags & kFlInEpoch) peer_ls_progress(pk.epoch, pk.my_T);
        if (pk.epoch != g_ls_epoch) {   // the peer is still in an epoch we have left
            for (int k = 0; k < 2; ++k)
                if (g_prev[k].epoch && pk.epoch == g_prev[k].epoch) { if (pk.flags & (kFlHeld | kFlInEpoch)) ls_reply(k, pk); break; }
            if (pk.epoch != g_ls_epoch) continue;
        }
        if (pk.epoch == g_ls_epoch) {
            if (g_peer_need_epoch != pk.epoch) { g_peer_need_epoch = pk.epoch; g_peer_need_in = pk.need_in; g_peer_need_snd = pk.need_snd; }
            else { g_peer_need_in = std::max(g_peer_need_in, pk.need_in); g_peer_need_snd = std::max(g_peer_need_snd, pk.need_snd); }
            // a held or asking peer is answered at once (ordinary sends already start at its need)
            bool asks = pk.flags & (kFlHeld | kFlWantClock0 | kFlWantRng2k);   // ls_reply fills from the recorded (max) need
            if (asks || (!g_ls_active && (pk.flags & kFlInEpoch))) ls_reply(-1, pk);
        }
        if (pk.epoch != g_ls_epoch || !g_ls_active) continue;
        if (g_ls_role == 1 && pk.gpass1) { g_dl_gpass = pk.gpass1 - 1; g_dl_gpass_ms = GetTickCount64(); }   // the guest's own pass cost (dl_guest_slow)
        if (pk.delay1 && pk.delay1 - 1 != peer_delay()) {   // the peer's own input delay differs from what this copy expects
            static uint32_t warned_epoch = 0; extern bool g_clock0_gaveup;
            if (g_ls_role == 2 && !g_ls_have_clock0 && !g_clock0_gaveup && g_ls_T == 0) {   // before the guest's tick 0 (its CLOCK0 hold): take the host's
                logf("lockstep: host delay %d from the host's packets (was %d)", pk.delay1 - 1, g_ls_delay_host);
                g_ls_delay_host = pk.delay1 - 1;
            } else if (g_ls_role == 1 && (pk.delay1 - 1 == g_dl_prev || (g_dl.have && pk.delay1 - 1 == g_dl.value) || pk.my_T == 0)) {
                // a guest delay change in flight (the guest switches up to the host delay ticks before or after
                // this copy), or the guest before its tick 0 (it adopts gd0_1 there)
            } else if (warned_epoch != g_ls_epoch) {
                warned_epoch = g_ls_epoch;
                logf("lockstep: the %s's input delay is %d, this copy expects %d (epoch %u tick %u): set delay / hostdelay alike on both copies",
                     g_ls_role == 1 ? "guest" : "host", pk.delay1 - 1, peer_delay(), g_ls_epoch, g_ls_T);
            }
        }
        extern bool g_clock0_gaveup;
        if (g_ls_role == 2 && pk.gd0_1 >= 2 && pk.gd0_1 - 1 != g_ls_gd0 && !g_ls_have_clock0 && !g_clock0_gaveup && g_ls_T == 0) {
            // the epoch's first guest slot must be the same on both copies (else one waits for a slot the
            // other never writes): before the guest's tick 0 it takes the host's (config-mode lockstep
            // with different "delay" lines, or a change one copy dropped)
            logf("lockstep: guest delay %d from the host's packets at the start of epoch %u (was %d)", pk.gd0_1 - 1, g_ls_epoch, g_ls_gd0);
            g_ls_gd0 = g_ls_delay = pk.gd0_1 - 1;
        }
        if (g_ls_role == 2 && pk.dl_seq > g_dl_seen && pk.dl_epoch == g_ls_epoch && pk.dl_tick) {   // newer only: a late resend of an applied change must not come back
            g_dl = DelayChange{pk.dl_seq, pk.dl_epoch, pk.dl_tick, pk.dl_value, true}; g_dl_seen = pk.dl_seq;
            logf("delay: the host's guest delay change %d -> %d at epoch %u tick %u (now %u)", guest_delay(), g_dl.value, g_dl.epoch, g_dl.tick, g_ls_T);
        }
        if (g_ls_role == 2 && !g_ls_have_clock0) { g_ls_clock0 = pk.clock0; g_ls_frame0 = pk.frame0; g_ls_rng2 = pk.rng2; g_ls_peer_world = pk.world; std::memcpy(g_ls_peer_area, pk.area, 16); g_ls_peer_area[15] = 0; g_ls_have_clock0 = true; }
        if (g_ls_role == 2 && pk.rng2k_have && !g_ls_rng2k_have) { g_ls_rng2k = pk.rng2k; g_ls_rng2k_have = true; }
        if (g_ls_role == 2 && pk.wp_seq && pk.wp_seq != g_wp.seq && pk.wp_seq != g_wp_done && pk.wp_tick) {
            g_wp = WarpReq{}; g_wp.seq = pk.wp_seq; g_wp.epoch = pk.wp_epoch; g_wp.tick = pk.wp_tick; std::memcpy(g_wp.area, pk.wp_area, sizeof g_wp.area); g_wp.area[7] = 0; g_wp.have = true;
            g_wp.has_pos = pk.wp_has_pos != 0; std::memcpy(g_wp.pos, pk.wp_pos, sizeof g_wp.pos);
            logf("warp: the host's warp to '%s' at epoch %u tick %u", g_wp.area, g_wp.epoch, g_wp.tick);
        }
        if (g_ls_role == 2 && pk.sv_seq && pk.sv_seq != g_sv_guest.seq && pk.sv_seq != g_sv_guest_done && pk.sv_tick) {
            g_sv_guest = SaveRes{pk.sv_seq, pk.sv_epoch, pk.sv_tick, pk.sv_op, pk.sv_res, true};
            logf("save: the host's op %u result %d for tick %u (epoch %u)", pk.sv_op, pk.sv_res, pk.sv_tick, pk.sv_epoch);
        }
        if (g_ls_role == 1 && pk.world && g_ls_world && pk.world != g_ls_world) { char a[16]; std::memcpy(a, pk.area, 16); a[15] = 0; ls_refuse(a, pk.world); return; }
        if (pk.p1look) p1_look_peer(pk.p1look);
        int64_t rx_qpc = (pk.count || pk.snd_count) ? qpc_now() : 0;   // arrival (slack, see "latency instrumentation")
        for (int k = 0; k < pk.count; ++k) {
            uint32_t t = pk.first_tick + k;
            InSlot& x = g_ls_remote[t % kRing];
            if (!(x.have && x.epoch == pk.epoch && x.tick == t)) g_ls_remote_rx[t % kRing] = rx_qpc;   // the first copy only (not a resend)
            x.epoch = pk.epoch; x.tick = t; x.have = true; std::memcpy(x.e, pk.e[k], kIn);
            if (t > g_ls_remote_max) g_ls_remote_max = t;
            g_ls_remote_any = true;
        }
        for (int k = 0; k < pk.snd_count && k < 8; ++k) {
            uint32_t t = pk.snd_first + k;
            SndSlot& x = g_snd_remote[t % kRing];
            if (!(x.have && x.epoch == pk.epoch && x.tick == t)) g_snd_remote_rx[t % kRing] = rx_qpc;
            x.epoch = pk.epoch; x.tick = t; x.have = true; std::memcpy(&x.s, &pk.snd[k], sizeof x.s);
        }
        if (pk.fp_have) {
            FpSlot& f = g_fp_remote[pk.fp_tick % kRing];
            f.epoch = pk.epoch; f.tick = pk.fp_tick; f.have = true; f.fp = pk.fp;
            ls_check_fp(pk.fp_tick);
        }
    }
}

// Write an input entry (an unfiltered direct-pad entry) into a pad, recomputing the edges against
// the pad's previous buttons. With filter, apply what the pad update (0x0AC180..) does to pad 0
// for its flags at +0x24: 0x103 -> no buttons, centred sticks (0x20: demo buttons from 0x17DBB10
// instead, else type 2); otherwise 0x04/0x08 AND the masks at 0x17DBB20/24, 0x20 ORs 0x17DBB10.
uint32_t g_ls_prev_buttons[3];
// Scripted input: when pad 0's flags (0x167D734) have 0x1000, the pad writer parses an injected
// report (0x167D868, length 0x167D854) into pad 0 instead of the controller, then clears the bit
// (0x0AC1C8..0x0AC1FF). Cutscenes move the player this way (the stairs cutscene's walk to the wall).
// The injection is simulation state (the same on both copies), so on those ticks pad 0 is left as
// the game built it; lockstep still writes the direct pad and pad 1.
SafetyHookMid g_pad_inject_mid;
bool g_pad0_injected = false;
uint64_t g_pad0_injections = 0;
void pad_inject_mid(SafetyHookContext& ctx) {
    g_pad0_injected = (ctx.r10 & 0x1000) != 0;
    if (g_pad0_injected && g_pad0_injections++ < 5) logf("pad: pad 0 takes injected (scripted) input (frame %llu)", static_cast<unsigned long long>(g_frames));
}   // what lockstep last wrote into the direct pad, pad 0, pad 1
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
    // The radar's "map back" sound 0x6F8D0(0xE) (tail jump here, so the return address is the
    // radar's call site, 0x11CFE6 / 0x11CDB9) follows each screen's own radar (radarscreens): not
    // mirrored on either copy (see "radar per screen").
    uintptr_t ra = reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - reinterpret_cast<uintptr_t>(g_base);
    bool radar_se = g_radar_screens && (ra == 0x11CFEB || ra == 0x11CDBE);
    g_sndset_hook.call<void>(id);
    if (radar_se && g_snd_active && g_ls_active) ++g_radar.snd_skipped;
    if (g_snd_active && g_ls_active && !radar_se) {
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
// Streamed audio (voice, music) is real time: 0x7DEF0 answers 0 / 1 / 2 from the stream pointers
// [0x1551F80] / [0x1551F88]. The game-over screen only acts on its choice, and the stage exit only
// proceeds, while it answers 0, so each copy could act on a different tick. Under lockstep the game
// gets the host's answer sampled at the start of the tick (with the sound state).
SafetyHookInline g_stream_hook;
uint32_t stream_state_real() { return g_stream_hook ? g_stream_hook.call<uint32_t>() : 0; }
uint32_t hooked_stream() {
    if (g_snd_active && g_ls_active) return g_snd_cur.stream;
    return g_stream_hook.call<uint32_t>();
}
void chat_filter_input(unsigned char* e);
void look_stamp_input(unsigned char* e); void look_take_request(const unsigned char* guest);
// Adaptive guest delay (see there): the one-shot fields of an input entry, which a repeated entry must
// not deliver twice: bytes 2..3 (a sound request, 0x8000 = set), 8..9 (a look pick, 0x8000 = set),
// 0xA (Nikita moved) and the float at 0xC (the Nikita mouse term of one capture).
void dl_clear_oneshots(unsigned char* e) {
    std::memset(e + 2, 0, 2); std::memset(e + 8, 0, 2); e[0xA] = 0;
    float z = 0.0f; std::memcpy(e + 0xC, &z, 4);
}
// Two captures for one slot (lowering): the newer one's input, plus a press seen only in the older one
// (against prevb, the buttons of the slot before: held for this tick, released in the next), its
// pressure the larger of the two; a one-shot request of either (the newer's when both); both Nikita
// mouse terms. Computed on the guest only and sent, so both copies run the same bytes.
void dl_merge(unsigned char* out, const unsigned char* older, const unsigned char* newer, uint32_t prevb) {
    std::memcpy(out, newer, kIn);
    uint32_t bo, bn; std::memcpy(&bo, older + 4, 4); std::memcpy(&bn, newer + 4, 4);
    uint32_t added = bo & ~prevb & ~bn, b = bn | (bo & ~prevb);
    std::memcpy(out + 4, &b, 4);
    if (added) for (size_t i = 0x18; i < kIn; ++i) out[i] = std::max(older[i], newer[i]);
    for (size_t o : {size_t{2}, size_t{8}}) {
        uint16_t vn; std::memcpy(&vn, newer + o, 2);
        if (!(vn & 0x8000u)) std::memcpy(out + o, older + o, 2);
    }
    out[0xA] = static_cast<unsigned char>(older[0xA] | newer[0xA]);
    float fo, fn; std::memcpy(&fo, older + 0xC, 4); std::memcpy(&fn, newer + 0xC, 4);
    fo += fn; std::memcpy(out + 0xC, &fo, 4);
}
// ls_pads step 1: this copy's capture goes to slot 'sched' (T + its delay now). Slots are written in
// order, each once: when the delay went up, the slots between the newest written one and sched repeat
// the newest (one-shots cleared); when it went down, sched is at or below the newest (already sent):
// the capture is carried and merged into the next written slot. The epoch's first capture writes its
// slot (rings cleared: nothing written yet). The host's delay is constant in an epoch: never either.
void ls_place_capture(uint32_t sched, const unsigned char* cap) {
    uint32_t newest = g_ls_newest_in;
    const InSlot& last = g_ls_local[newest % kRing];
    bool valid = last.have && last.epoch == g_ls_epoch && last.tick == newest;
    uint32_t prevb = 0;
    unsigned char prev[kIn];
    if (valid) { std::memcpy(prev, last.e, kIn); std::memcpy(&prevb, prev + 4, 4); }
    if (valid && sched <= newest) {   // carry
        if (g_dl_carry_have) { unsigned char m[kIn]; dl_merge(m, g_dl_carry, cap, prevb); std::memcpy(g_dl_carry, m, kIn); }
        else { std::memcpy(g_dl_carry, cap, kIn); g_dl_carry_have = true; g_dl_carry_qpc = qpc_now(); }
        ++g_dl_carried;
        return;
    }
    if (valid)
        for (uint32_t t = newest + 1; t < sched; ++t) {   // fill
            InSlot& f = g_ls_local[t % kRing];
            f.epoch = g_ls_epoch; f.tick = t; f.have = true; std::memcpy(f.e, prev, kIn); dl_clear_oneshots(f.e);
            ++g_dl_filled;
        }
    InSlot& mine = g_ls_local[sched % kRing];
    int64_t cap_qpc = 0;
    if (g_dl_carry_have) { dl_merge(mine.e, g_dl_carry, cap, prevb); g_dl_carry_have = false; cap_qpc = g_dl_carry_qpc; ++g_dl_merged; }
    else std::memcpy(mine.e, cap, kIn);
    mine.epoch = g_ls_epoch; mine.tick = sched; mine.have = true;
    lat_capture(sched, mine.e, cap_qpc);
    ls_build_packet(sched);
}
void ls_pads() {
    uint32_t T = g_ls_T;
    unsigned char* pad0 = g_base + 0x167D710;
    unsigned char* pad1 = g_base + kPad1Rva;
    lat_pads_start();
    ls_receive();
    // 1. capture local input for T + this copy's delay (the host's may be 0: used in this very tick), send
    uint32_t sched = T + static_cast<uint32_t>(my_delay());
    // The input is the unfiltered direct pad (pad 0 is already filtered by the game's pad flags,
    // e.g. zeroed during the VR briefing, which reads the direct pad).
    unsigned char cap[kIn]; std::memcpy(cap, g_base + 0x167D7B0, kIn);
    nik_mouse_capture(cap);   // bytes 0xA..0xF: this player's Nikita mouse throttle (before the filter: its neutral input clears them)
    chat_filter_input(cap);   // chat box open: neutral; quick-chat buttons removed (both copies get the result)
    look_stamp_input(cap);    // bytes 8..9: this copy's look pick or none (after the filter: its neutral input clears them)
    if (g_ls_role == 2 && g_cam_twin && g_cam_view_p2 && g_p2) p2_stick_rotate(cap);
    ls_place_capture(sched, cap);   // slot sched (filling / carrying across a guest delay change); lat_capture; the packets' newest tick
    if (g_snd_sync) {   // this copy's real sound state at the start of tick T (only the host's is used)
        SndSlot& x = g_snd_local[T % kRing];
        x.epoch = g_ls_epoch; x.tick = T; x.have = true;
        std::memcpy(x.s.block, g_base + 0x153F620, sizeof x.s.block);
        for (int ch = 0; ch < 8; ++ch) x.s.ch[ch] = at<uint32_t>(0x16EB054 + ch * 0x74);
        x.s.stream = stream_state_real();
    }
    ls_send();
    // 2. inputs for T: local (neutral before this copy's delay has passed), remote (neutral before the
    // peer's delay has passed, then wait for it)
    const unsigned char* local = kNeutral;
    if (T >= static_cast<uint32_t>(my_first())) {
        const InSlot& l = g_ls_local[T % kRing];
        if (l.have && l.epoch == g_ls_epoch && l.tick == T) local = l.e;
    }
    const unsigned char* remote = kNeutral;
    if (T >= static_cast<uint32_t>(peer_first()) && !g_ls_dead) {
        ULONGLONG t0 = GetTickCount64(), last_send = t0;
        bool waited = false;
        g_ls_flags |= kFlHeld;
        for (;;) {
            ls_receive();
            const InSlot& r = g_ls_remote[T % kRing];
            if (r.have && r.epoch == g_ls_epoch && r.tick == T) { remote = r.e; break; }
            if (g_ls_off) break;   // refused: the peer's game is another one
            ULONGLONG now = GetTickCount64();
            // Until the peer's first input of this epoch arrives (it may still be loading), wait up to
            // 5 minutes; after that, 10 s without input means the peer is gone.
            ULONGLONG limit = !g_ls_remote_any ? 300000 : 10000;
            if (now - t0 > limit) { g_ls_dead = true; logf("lockstep: no input from the peer for %llu s at tick %u; continuing alone", limit / 1000, T); break; }
            if (now - last_send >= 15) { ls_send(); last_send = now; }
            waited = true;
            Sleep(1);
        }
        g_ls_flags &= static_cast<uint8_t>(~kFlHeld);
        if (waited) { ++g_ls_stalls; g_ls_stall_ms += GetTickCount64() - t0; static int bugs = 0; if (g_hold_on && bugs++ < 5) logf("hold: BUG: tick %u waited for input inside the pass", T); }
    }
    // 2b. the agreed sound state for T: the host's own sample; the guest waits for the host's
    if (g_snd_sync) {
        const SndSample* agreed = &g_snd_local[T % kRing].s;
        if (g_ls_role == 2 && !g_ls_dead) {
            ULONGLONG t0 = GetTickCount64(), last_send = t0;
            g_ls_flags |= kFlHeld;
            for (;;) {
                ls_receive();
                const SndSlot& x = g_snd_remote[T % kRing];
                if (x.have && x.epoch == g_ls_epoch && x.tick == T) { agreed = &x.s; break; }
                ULONGLONG now = GetTickCount64();
                if (now - t0 > (!g_ls_remote_any ? 300000u : 10000u)) { g_ls_dead = true; logf("lockstep: no sound state from the host at tick %u; continuing alone", T); break; }
                if (now - last_send >= 15) { ls_send(); last_send = now; }
                Sleep(1);
            }
            g_ls_flags &= static_cast<uint8_t>(~kFlHeld);
        }
        g_snd_cur = *agreed;
        std::memcpy(g_snd_shadow, g_base + 0x153F620, sizeof g_snd_shadow);
        std::memcpy(g_snd_shadow, g_snd_cur.block, sizeof g_snd_cur.block);
        std::memcpy(g_snd_start, g_snd_shadow, sizeof g_snd_start);
        g_snd_active = true;
    }
    lat_ran(T, remote);
    // 3. host's input -> pad 0 (and the direct pad), guest's input -> pad 1
    const unsigned char* host = g_ls_role == 1 ? local : remote;
    const unsigned char* guest = g_ls_role == 1 ? remote : local;
    if (g_session) for (const unsigned char* in : {host, guest}) {   // sound requests in this tick's inputs (see "sounds in a session")
        uint16_t sr; std::memcpy(&sr, in + 2, 2);
        if (!(sr & 0x8000u) || !(sr & 0x7FFu)) continue;
        extern uint64_t g_snd_played; extern uint32_t g_snd_last;
        g_snd_last = sr & 0x7FFu; ++g_snd_played;
        reinterpret_cast<void (*)(uint32_t, uint32_t, uint32_t)>(g_base + 0x6FAF0)(0x20, 0x3F, g_snd_last);
        if (g_snd_played <= 40) logf("sound: effect %03X from %s's input at tick %u", g_snd_last, in == host ? "P1" : "P2", T);
    }
    if (g_session) look_take_request(guest);   // the guest's look pick in this tick's input (applied at the next tick on both copies)
    nik_mouse_take(host, guest);   // both players' Nikita mouse throttle for this tick (see the Nikita section)
    ls_apply(g_base + 0x167D7B0, host, false, 0);
    if (g_pad0_injected) std::memcpy(&g_ls_prev_buttons[1], pad0 + 4, 4);
    else ls_apply(pad0, host, true, 1);
    ls_apply(pad1, guest, false, 2);
}

// Outside lockstep (no player: cinematics, their skip prompts, area loads) each copy runs on its
// own, so P1 skipping a cinematic did not skip it on the guest. After the first epoch, the host
// sends its direct pad every frame while lockstep is off, and the guest applies it to its pads
// (OR-ed with its own buttons; buttons pressed in any packet since the last frame are latched,
// so a one-frame tap is never lost). The lockstep receiver ignores these packets (other size).
constexpr uint32_t kIdleMagic = 0x314C4449;   // 'IDL1'
struct IdlePacket { uint32_t magic, seq; unsigned char e[kIn]; };
uint32_t g_idle_seq = 0, g_idle_last_seq = 0, g_idle_latched = 0;
unsigned char g_idle_e[kIn];
ULONGLONG g_idle_time = 0;
uint64_t g_idle_rx = 0, g_idle_applied = 0;
bool g_idle_was = false;
bool idle_take(const char* data, int n) {
    if (n != static_cast<int>(sizeof(IdlePacket))) return false;
    IdlePacket p; std::memcpy(&p, data, sizeof p);
    if (p.magic != kIdleMagic) return false;
    peer_alive();
    if (g_ls_role != 2 || g_ls_active) return true;   // in lockstep: taken off the socket, not latched
    ++g_idle_rx;
    if (p.seq < g_idle_last_seq && g_idle_last_seq - p.seq < 100000) return true;   // old (host restarts reset seq)
    g_idle_last_seq = p.seq;
    std::memcpy(g_idle_e, p.e, kIn);
    uint32_t b; std::memcpy(&b, p.e + 4, 4); g_idle_latched |= b;
    g_idle_time = GetTickCount64();
    return true;
}
void idle_follow() {
    extern int g_lobby_state;
    // not before the first epoch (save loading by the bots), except in a lobby session that is starting
    if (!g_follow_host || (g_ls_epoch == 0 && g_lobby_state != 4 && g_sync != 4)) return;
    if (!g_idle_was) { g_idle_was = true; g_idle_last_seq = 0; g_idle_latched = 0; g_idle_time = 0; std::memset(g_ls_prev_buttons, 0, sizeof g_ls_prev_buttons); logf("followhost: lockstep off, %s", g_ls_role == 1 ? "sending the host's pad" : "guest pad follows the host"); }
    if (g_ls_role == 1) {
        IdlePacket p{kIdleMagic, ++g_idle_seq, {}};
        std::memcpy(p.e, g_base + 0x167D7B0, kIn);
        net_tx(reinterpret_cast<const char*>(&p), sizeof p);
        return;
    }
    ls_receive();   // idle packets are taken by idle_take
    if (!g_idle_time || GetTickCount64() - g_idle_time > 500) return;   // host silent: keep the guest's own input
    unsigned char e[kIn]; std::memcpy(e, g_idle_e, kIn);
    uint32_t b, own; std::memcpy(&b, e + 4, 4); std::memcpy(&own, g_base + 0x167D7B0 + 4, 4);
    b |= g_idle_latched | own; g_idle_latched = 0;
    std::memcpy(e + 4, &b, 4);
    ls_apply(g_base + 0x167D7B0, e, false, 0);
    if (g_pad0_injected) std::memcpy(&g_ls_prev_buttons[1], g_base + 0x167D710 + 4, 4);
    else ls_apply(g_base + 0x167D710, e, true, 1);
    ++g_idle_applied;
}

// ---- co-op lobby: title-screen panel, join by IP, host-driven NEW GAME ---------------------------
// The main menu (area n_title) is a script-built O2D menu: the driver actor (update 0xDBD20,
// +0x78 state, +0x7C pending; 1 = list up) owns a cursor actor that reads the direct pad. On the
// idle main menu F8 (or Select) opens a panel drawn with the game's 2D font (text slot 1: position
// 0x77970, colour 0x77940, printf 0x777A0); while it is open the pads are cleared so the menu does
// not react. The panel opens a UDP socket at run time: the host waits, the guest sends HELLO with
// the protocol, mod build and game region; the host answers WELCOME (or REJECT) and both take
// their lockstep roles. When the host confirms NEW GAME, its submenu's choices (script proc and its
// four arguments, state block bits) go to the guest, whose copy runs the same proc (GCL_ExecProc
// 0xA7920) and drops its menu, so both start the same game; from then on the guest's pad follows the
// host's until the player appears (intro movies, skips) and lockstep takes over.
SafetyHookInline g_menudrv_hook, g_ngdie_hook;
unsigned char* g_menu_drv = nullptr; uint64_t g_menu_drv_frame = 0;
void hooked_menudrv(unsigned char* d) { g_menu_drv = d; g_menu_drv_frame = g_frames; g_menudrv_hook.call<void>(d); }
bool main_menu_idle() {
    return g_menu_drv && g_frames - g_menu_drv_frame <= 2 && *reinterpret_cast<int*>(g_menu_drv + 0x78) == 1 && *reinterpret_cast<int*>(g_menu_drv + 0x7C) == 0;
}
constexpr uint32_t kLobbyMagic = 0x4C43324D;   // 'M2CL'
// 2: session flag, automatic delay in pad_[0]; 3: session nonce, STATUS, BYE in game; 4: CHAT / CHATACK;
// 5: rejoin RJPROBE / RJSTATE / RJGO, a resync's LOADGO carries the epoch base (blk6) and the delay (pad_[0])
// 6: player names (p1name in WELCOME / RJGO, p2name in HELLO / RJPROBE settings text)
constexpr uint32_t kLobbyProto = 6;
enum : uint8_t { LP_HELLO = 1, LP_WELCOME, LP_REJECT, LP_PING, LP_PONG, LP_BYE, LP_NEWGAME, LP_ACK, LP_BLOB, LP_BLOBACK, LP_LOADGO, LP_SYNCREQ, LP_SYNCNO, LP_REFUSED, LP_STATUS, LP_CHAT, LP_CHATACK,
                 LP_RJPROBE, LP_RJSTATE, LP_RJGO };   // 18..20: rejoin after a drop (rejoin_handle)
#pragma pack(push, 1)
struct LobbyPacket { uint32_t magic; uint8_t type, pad_[3]; uint32_t proto, build; int32_t region, swap, seq, proc; int16_t arg[4]; uint32_t blk6, blk158a; char text[48]; };
#pragma pack(pop)
uint32_t lobby_build() { static uint32_t h = h24(std::string(__DATE__ " " __TIME__)); return h; }
int g_lobby_state = 0;   // 0 off, 1 hosting (waiting), 2 joining, 3 connected, 4 starting (new game sent / applied)
bool g_lobby_open = false;
int g_lobby_row = 0, g_lobby_mode = 0;   // mode 0 host, 1 join
enum { ROW_MODE, ROW_NAME, ROW_IP, ROW_PORT, ROW_LOOK, ROW_GO, ROW_COUNT };   // the panel's rows
std::string g_lobby_ip = "127.0.0.1", g_lobby_port = "47011", g_lobby_msg = "";
// ---- player names on the life bars ----
// Each player can type a name on the panel's NAME row (kept in mgs2coop_lobby.txt). In a lobby
// session the names travel with the other settings (HELLO: the guest's p2name, WELCOME: the host's
// p1name, and the same in the rejoin packets) and each life bar shows its own player's name on both
// screens. The bar (gauge, set up by 0x576F20 from the player init 0x532FE0) is embedded in the
// player work at +0x390: its label is char[16] at +0x00 (copied from the setup's name argument, 15
// characters at most) and is printed from there every frame by the gauge draw 0x577790; +0x5C is
// the label box width, from the pure width function 0x577630(name). So the mod writes the two
// fields in place; no code is patched (MGSHDFix's lifebar-name hook sits inside 0x576F20 and stays
// as it is: its label is what shows when a player set no name, and comes back when the session
// ends). Display only: the desync fingerprint does not read +0x390.., nor does any game logic.
std::string g_my_name;           // this player's name ("" = keep the game's label)
std::string g_name[2];           // the session's names: [0] P1 (the host), [1] P2 (the guest)
constexpr size_t kNameMax = 12;  // the label holds 15; 12 keeps it inside the bar's label box
bool g_name_edit = false;        // the NAME row is being typed
std::string g_name_backup;
uint64_t g_name_bs_ms = 0;
uint32_t g_name_kb = 0;          // 0x167D8B0 & 0x13 when the edit began (typed keys toggle these; restored)
int g_name_prevkey[0x100];
std::string name_clean(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
        bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' || c == '\'' || c == '!';
        if (!ok || (c == ' ' && (out.empty() || out.back() == ' '))) continue;
        if (out.size() < kNameMax) out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
struct NameSlot { unsigned char* g = nullptr; char orig[16] = {}; int orig_w = 0; char mine[16] = {}; int mine_w = 0; bool own = false; };
NameSlot g_name_slot[2];
uint64_t g_name_writes = 0;
// Puts `want` on the gauge (P1's or P2's bar) or, with want empty, puts back the label the game set.
void name_apply(NameSlot& sl, unsigned char* gauge, const std::string& want) {
    if (!gauge || *reinterpret_cast<uint16_t*>(gauge + 0x24) != 0 || !std::memchr(gauge, 0, 16)) return;   // kind 0 = a player's LIFE bar
    auto* w = reinterpret_cast<int*>(gauge + 0x5C);
    // a new gauge, or the game set it up again (CONTINUE, a new area, P2 rebuilt): our label is gone
    if (sl.g != gauge || (sl.own && std::memcmp(gauge, sl.mine, 16) != 0)) { sl.g = gauge; sl.own = false; }
    if (want.empty()) {
        if (sl.own) { std::memcpy(gauge, sl.orig, 16); *w = sl.orig_w; sl.own = false; ++g_name_writes; }
        return;
    }
    if (!sl.own || std::strncmp(sl.mine, want.c_str(), 16) != 0) {
        if (!sl.own) { std::memcpy(sl.orig, gauge, 16); sl.orig_w = *w; }
        std::memset(sl.mine, 0, 16); std::strncpy(sl.mine, want.c_str(), 15);
        sl.mine_w = reinterpret_cast<int (*)(const char*)>(g_base + 0x577630)(sl.mine);
        sl.own = true;
    }
    if (std::memcmp(gauge, sl.mine, 16) != 0 || *w != sl.mine_w) { std::memcpy(gauge, sl.mine, 16); *w = sl.mine_w; ++g_name_writes; }
}
// From the player-update hook, for the player being updated (alive: its gauge is linked between
// its init and its die). In a lobby session each bar gets its player's name; otherwise the game's.
extern bool g_session;
// P2 with no name of its own and another look than P1's: its bar shows the look's character
// (g_p2_model_label is the same on both copies: the guest's pick, adopted by the host; the in-game
// switch changes it on both).
const std::string& look_bar_name(const std::string& label) {   // the catalogue's bar column
    static std::vector<std::string> bars;
    if (bars.empty()) for (auto& d : kLooks) bars.emplace_back(d.bar);
    static const std::string none;
    int i = look_find(label);
    return i > 0 ? bars[i] : none;
}
void names_apply_player(unsigned char* actor) {
    if (!actor) return;
    int i = actor == g_p2 ? 1 : 0;
    static const std::string none;
    // no name: P2's bar shows its look's character; P1's too while P1 wears a look (the same on both copies)
    const std::string& want = !g_session ? none : !g_name[i].empty() ? g_name[i] : i == 1 ? look_bar_name(g_p2_model_label)
                            : g_p1_look_on ? look_bar_name(g_p1_look_label) : none;
    name_apply(g_name_slot[i], actor + 0x390, want);
}
uint64_t g_lobby_last_rx = 0, g_lobby_last_tx = 0;
int g_lobby_seq = 0, g_lobby_acked = -1;
// The panel's last settings (plugins/mgs2coop_lobby.txt, written by the mod, separate from the
// hand-edited mgs2coop_net.txt): MODE, the IP and port a guest last joined, its P2 LOOK. Saved when a
// session connects, read once at startup, so a guest does not type the host's IP after every launch.
// A bad or missing value keeps the default.
std::string g_pref_p2look;   // the file's p2look ("" none, "p1" P1's look, "random", or a model label)
bool g_p2_random = false;     // P2 LOOK: RANDOM (the guest picks one of the tested looks, not P1's, when it joins)
// RANDOM: picked on this copy when it joins; the pick travels in HELLO like any chosen look
void p2_random_pick() {
    if (!g_p2_random) return;
    static uint32_t r = static_cast<uint32_t>(GetTickCount64() * 2654435761u) | 1u;
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    g_p2_model_label = look_tested_nth(static_cast<int>(r % static_cast<uint32_t>(look_tested_count()))); g_p2_model.clear();
    logf("lobby: P2 look RANDOM -> %s", model_display_name(g_p2_model_label));
}
void lobby_prefs_load(const std::wstring& dir) {
    FILE* f = _wfopen((dir + L"\\mgs2coop_lobby.txt").c_str(), L"r");
    if (!f) return;
    char line[128], a[64];
    while (std::fgets(line, sizeof line, f)) {
        if (!std::strncmp(line, "name ", 5)) { std::string v(line + 5); while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back(); g_my_name = name_clean(v); }
        else if (std::sscanf(line, "mode %63s", a) == 1) { if (!std::strcmp(a, "host")) g_lobby_mode = 0; else if (!std::strcmp(a, "join")) g_lobby_mode = 1; }
        else if (std::sscanf(line, "ip %63s", a) == 1) {
            in_addr t{};
            if (std::strlen(a) <= 15 && inet_pton(AF_INET, a, &t) == 1) g_lobby_ip = a;
        }
        else if (std::sscanf(line, "port %63s", a) == 1) {
            int v = std::atoi(a);
            if (std::strlen(a) <= 5 && std::strspn(a, "0123456789") == std::strlen(a) && v > 0 && v <= 65535) g_lobby_port = a;
        }
        else if (std::sscanf(line, "p2look %63s", a) == 1) {
            if (!std::strcmp(a, "p1") || !std::strcmp(a, "random")) g_pref_p2look = a;   // P1's look (the empty label) / RANDOM
            else if (look_find(a) > 0) g_pref_p2look = a;   // any catalogue look (a removed one keeps the default)
        }
        else if (std::sscanf(line, "p1look %63s", a) == 1) {   // the host's P1 LOOK (TEST): "area" or an LF_P1 label
            if (!std::strcmp(a, "area") || look_flag(a, LF_P1)) g_pref_p1look = a;
        }
    }
    std::fclose(f);
    // P1's look the same way: the file's unless the config set p1model (or config-mode lockstep)
    if (!g_pref_p1look.empty() && !g_p1_model_cfg && !g_ls_role) {
        g_p1_model_label = g_pref_p1look == "area" ? "" : g_pref_p1look;
        g_p1_own_label = g_p1_model_label;
        logf("lobby: P1 look (test) from the last settings: %s", g_p1_model_label.empty() ? "area default" : g_p1_model_label.c_str());
    }
    // The remembered look is the guest's own pick: a config p2model or config-mode lockstep (no
    // settings exchange, both configs must agree) keeps the config's.
    if (!g_pref_p2look.empty() && g_p2_model_label.empty() && g_p2_model.empty() && !g_ls_role) {
        g_p2_random = g_pref_p2look == "random";
        if (!g_p2_random) g_p2_model_label = g_pref_p2look == "p1" ? "" : g_pref_p2look;
    }
    logf("lobby: last settings: name '%s', mode %s, ip %s, port %s, P2 look %s (now %s)", g_my_name.c_str(), g_lobby_mode ? "join" : "host", g_lobby_ip.c_str(), g_lobby_port.c_str(), g_pref_p2look.empty() ? "-" : g_pref_p2look.c_str(), g_p2_model_label.empty() ? "p1" : g_p2_model_label.c_str());
}
void lobby_prefs_save(int role) {
    if (g_plugin_dir.empty()) return;
    // Only a guest picks P2 LOOK; a host's label is the guest's (from HELLO) and must not replace its own pick.
    if (role == 2) g_pref_p2look = g_p2_random ? "random" : g_p2_model_label.empty() ? "p1" : g_p2_model_label;
    std::wstring path = g_plugin_dir + L"\\mgs2coop_lobby.txt", tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"w");
    if (!f) { logf("lobby: cannot write the last settings"); return; }
    std::fprintf(f, "mode %s\nip %s\nport %s\n", g_lobby_mode ? "join" : "host", g_lobby_ip.c_str(), g_lobby_port.c_str());
    if (!g_pref_p2look.empty()) std::fprintf(f, "p2look %s\n", g_pref_p2look.c_str());
    if (!g_pref_p1look.empty()) std::fprintf(f, "p1look %s\n", g_pref_p1look.c_str());
    if (!g_my_name.empty()) std::fprintf(f, "name %s\n", g_my_name.c_str());
    bool ok = std::fclose(f) == 0;
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) logf("lobby: saved the last settings (mode %s, ip %s, port %s)", g_lobby_mode ? "join" : "host", g_lobby_ip.c_str(), g_lobby_port.c_str());
    else { DeleteFileW(tmp.c_str()); logf("lobby: cannot write the last settings"); }
}
// Round trip to the peer, from the lobby's PING / PONG (every 250 ms while connected; the PONG echoes
// the PING's seq). When the host starts a game it picks the input delay from it (unless the config
// set "delay N"): with sound sync the copies absorb about `delay` ticks of round trip, so the delay
// covers the 90th percentile of the last 16 samples plus a tick, 3..15. It travels in the NEWGAME /
// LOADGO packet (pad_[0]) and the guest adopts it.
int g_ping_seq = 0, g_pong_echo = 0;
uint64_t g_ping_sent[8] = {};
int g_ping_sent_seq[8] = {};
std::vector<int> g_rtt;
int rtt_pct(int pct) {
    if (g_rtt.empty()) return -1;
    std::vector<int> v = g_rtt; std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, v.size() * static_cast<size_t>(pct) / 100)];
}
int auto_delay() {
    int r = rtt_pct(90);
    if (r < 0 || g_delay_explicit) return g_ls_delay;
    return std::clamp(static_cast<int>(std::ceil(r / (1000.0 / 60.0))) + 1, 3, 15);
}
// A PONG to one of our PINGs: one round-trip sample (the lobby's PONG case, and rejoin_handle while a
// rejoin request waits on the host).
void rtt_take_pong(int seq) {
    if (seq > 0 && g_ping_sent_seq[seq & 7] == seq) {
        g_rtt.push_back(static_cast<int>(GetTickCount64() - g_ping_sent[seq & 7]));
        if (g_rtt.size() > 16) g_rtt.erase(g_rtt.begin());
        g_ping_sent_seq[seq & 7] = 0;
    }
}
void host_pick_delay(LobbyPacket& ng) {
    if (!g_delay_explicit && !g_rtt.empty()) {
        int d = auto_delay();
        logf("lobby: round trip median %d ms, 90%% %d ms (%zu samples): input delay %d (host delay %d)", rtt_pct(50), rtt_pct(90), g_rtt.size(), d, host_delay());
        if (int sv = std::min(dl_sess_value(), g_dl_max); dl_adapt_on() && sv > d) { logf("lobby: input delay %d, this session's adapted delay (higher than the pick)", sv); d = sv; }
        g_ls_delay = d;
    }
    ng.pad_[0] = static_cast<uint8_t>(g_ls_delay);
}
LobbyPacket g_lobby_newgame{};
bool g_lobby_suppress = false, g_lobby_pending_newgame = false;
int g_lobby_prevkey[0x200];
int lobby_region() { return at<int>(0x1659B40); }
int lobby_swap() { auto* ctx = *reinterpret_cast<unsigned char**>(g_base + 0x722118); return ctx ? *reinterpret_cast<int*>(*reinterpret_cast<unsigned char**>(ctx) + 0x24) : 0; }
// Feature / hook agreement: radarscreens, p2lockers, guardnear, guardsquad and doorbrake act only
// where their hooks installed (a hook site whose bytes differ, e.g. another mod there, is left alone), but the
// setting itself is the host's. A feature on with its hooks on one copy only runs on that copy: the
// two simulations part. So the guest sends its sim_hook_mask as the guest-owned "simhooks" (HELLO,
// rejoin request), and the host, after adopting the guest's settings and before WELCOME / RJGO, turns
// off each feature whose bit is missing on either copy; the guest adopts the host's values as usual.
// The host's configured values are kept and put back before each agreement (a later guest that has
// the hooks gets the features again). Config-mode lockstep exchanges no settings: there both configs
// must agree by hand (the mask is logged at startup on each copy). The lockers also need the message
// send hook (0x0AF910): with p2lockers on, hooked_gcldisp lets every mesg of P2's pass through and only
// locker_msg_filter there drops the ones that are not a locker action. The door brake runs in the
// collide mid hook (0x521593). cammissile needs both camera hooks (0x3A880A, 0x3AAEE1); guardmissile
// acts only with guardnear (it runs in the guard update hooks). sensornear needs both sensor update
// hooks (0x3A8720, 0x3AADF0) and acts only with guardnear and guardview; claymorep2 needs the claymore
// contact hook (0x4B7E4D).
enum : int { SH_RADAR = 1, SH_LOCKERS = 2, SH_GUARDNEAR = 4, SH_GUARDSQUAD = 8, SH_DOORBRAKE = 16, SH_CAMMISSILE = 32, SH_SENSORNEAR = 64, SH_CLAYP2 = 128 };
int g_guest_hooks = -1;   // host: the guest's mask from its settings text (-1: not sent)
int sim_hook_mask() {
    int m = 0;
    if (g_radarupd_hook && g_radarmark_hook && g_radarchild_hook && g_radarflags_hook) m |= SH_RADAR;
    if (g_lockin_hook && g_lkclose_mid && g_msgsend_hook) m |= SH_LOCKERS;
    bool guards = true;
    for (auto& h : g_guard_hooks) if (!h) guards = false;
    if (guards) m |= SH_GUARDNEAR;
    if (g_squad_hook) m |= SH_GUARDSQUAD;
    if (g_collide_mid) m |= SH_DOORBRAKE;
    if (g_cammsl_mid[0] && g_cammsl_mid[1]) m |= SH_CAMMISSILE;
    if (sensor_hooked()) m |= SH_SENSORNEAR;
    if (g_clay_mid) m |= SH_CLAYP2;
    return m;
}
void sim_hooks_agree() {
    struct Feat { int bit; const char* name; bool* on; bool cfg; };
    static Feat feats[] = {{SH_RADAR, "radarscreens", &g_radar_screens, false}, {SH_LOCKERS, "p2lockers", &g_p2_lockers, false},
                           {SH_GUARDNEAR, "guardnear", &g_guard_near, false}, {SH_GUARDSQUAD, "guardsquad", &g_guard_squad, false},
                           {SH_DOORBRAKE, "doorbrake", &g_door_brake, false}, {SH_CAMMISSILE, "cammissile", &g_cam_missile, false},
                           {SH_SENSORNEAR, "sensornear", &g_sensor_near, false}, {SH_CLAYP2, "claymorep2", &g_clay_p2, false}};
    static bool have_cfg = false;
    for (auto& f : feats) { if (!have_cfg) f.cfg = *f.on; else *f.on = f.cfg; }
    have_cfg = true;
    int mine = sim_hook_mask();
    int theirs = g_guest_hooks;
    if (theirs < 0) { theirs = 0; logf("sim hooks: the guest sent no hook mask: its hooked features count as missing"); }
    for (auto& f : feats) {
        if (!*f.on || ((mine & theirs) & f.bit)) continue;
        *f.on = false;
        logf("sim hooks: %s turned off for this session: its hooks are missing on %s", f.name,
             !(mine & f.bit) && !(theirs & f.bit) ? "both copies" : !(mine & f.bit) ? "the host" : "the guest");
    }
    logf("sim hooks: host mask %X, guest mask %X; radarscreens %d, p2lockers %d, guardnear %d, guardsquad %d, doorbrake %d, cammissile %d, sensornear %d, claymorep2 %d", mine, g_guest_hooks,
         g_radar_screens ? 1 : 0, g_p2_lockers ? 1 : 0, g_guard_near ? 1 : 0, g_guard_squad ? 1 : 0, g_door_brake ? 1 : 0, g_cam_missile ? 1 : 0,
         g_sensor_near ? 1 : 0, g_clay_p2 ? 1 : 0);
}
// Gameplay settings both copies must share (they change what the simulation does or what the
// desync fingerprint covers). The host's values win: its WELCOME carries them and the guest adopts
// them. P2's model is the guest's choice: its HELLO carries those and the host adopts them.
struct SimSetting { const char* name; char kind; void* p; bool guest_owned; };
const std::vector<SimSetting>& sim_settings() {
    static const std::vector<SimSetting> v = {
        {"delay", 'i', &g_ls_delay, false}, {"hostdelay", 'i', &g_ls_delay_host, false}, {"spawntick", 'i', &g_ls_spawn_tick, false}, {"camtwin", 'b', &g_cam_twin, false},
        {"followhost", 'b', &g_follow_host, false}, {"trapsandbox", 'b', &g_trap_sandbox, false}, {"exitgate", 'b', &g_exit_gate, false}, {"spawnwait", 'b', &g_spawn_wait, false}, {"traprelay", 'b', &g_trap_relay_on, false}, {"relaymove", 's', &g_relay_move, false}, {"selftrap", 'b', &g_selftrap, false}, {"rng2reseed", 'b', &g_r2_reseed, false},
        {"viewfold", 'b', &g_view_fold, false}, {"scenehold", 'b', &g_scene_hold, false}, {"menulend", 'b', &g_menu_lend, false}, {"menuscreens", 'b', &g_menu_screens, false},
        {"invswap", 'b', &g_inv_per_player, false}, {"p2doors", 'b', &g_p2_doors, false}, {"collide", 'b', &g_collide, false},
        {"modelguard", 'b', &g_model_guard, false}, {"lookbudget", 'i', &g_look_budget, false}, {"cachereserve", 'i', &g_cache_reserve, false},
        {"friendlyfire", 'b', &g_friendly_fire, false}, {"ffpunch", 'i', &g_ff_punch, false}, {"collider", 'f', &g_collide_r, false},
        {"p2persist", 'b', &g_p2_persist_on, false}, {"blockswapfull", 'b', &g_block_swap_full, false}, {"hitwrap", 'b', &g_hit_wrap, false},
        {"fpsound", 'b', &g_fp_sound, false}, {"guardnear", 'b', &g_guard_near, false}, {"guardsquad", 'b', &g_guard_squad, false}, {"guardview", 'b', &g_guard_view, false}, {"guardhold", 'b', &g_guard_hold, false}, {"p2helpers", 'b', &g_p2_helpers, false},
        {"p2bit37", 'b', &g_p2_bit37, false}, {"p2hair", 'b', &g_p2_hair, false}, {"p2shadow", 'b', &g_p2_shadow, false},
        {"modelswitch", 'i', &g_model_switch, false}, {"p2hairshadow", 'b', &g_p2_hair_shadow, false}, {"soundsync", 'b', &g_snd_sync, false},
        {"radarscreens", 'b', &g_radar_screens, false},
        {"nikmouse", 'b', &g_nik_mouse_on, false}, {"guardmissile", 'b', &g_guard_missile, false}, {"cammissile", 'b', &g_cam_missile, false},
        {"sensornear", 'b', &g_sensor_near, false}, {"claymorep2", 'b', &g_clay_p2, false},
        {"doorbrake", 'b', &g_door_brake, false}, {"p2lockers", 'b', &g_p2_lockers, false},
        {"p1modellabel", 's', &g_p1_model_label, false},   // P1's look (experimental): the host's pick
        {"p2modellabel", 's', &g_p2_model_label, true}, {"p2model", 's', &g_p2_model, true},
        {"simhooks", 'i', &g_guest_hooks, true},   // the guest's sim_hook_mask (see sim_hooks_agree)
        {"p1name", 's', &g_name[0], false}, {"p2name", 's', &g_name[1], true},   // display only (life bar labels)
    };
    return v;
}
std::string sim_settings_text(bool guest_owned) {
    std::string out; char b[96];
    for (auto& st : sim_settings()) {
        if (st.guest_owned != guest_owned) continue;
        switch (st.kind) {
        case 'b': std::snprintf(b, sizeof b, "%s %d\n", st.name, *static_cast<bool*>(st.p) ? 1 : 0); break;
        case 'i': std::snprintf(b, sizeof b, "%s %d\n", st.name, *static_cast<int*>(st.p)); break;
        case 'f': std::snprintf(b, sizeof b, "%s %g\n", st.name, *static_cast<float*>(st.p)); break;
        default: std::snprintf(b, sizeof b, "%s =%s\n", st.name, static_cast<std::string*>(st.p)->c_str()); break;
        }
        out += b;
    }
    return out;
}
void sim_settings_apply(const char* text, size_t n, bool guest_owned) {
    std::string all(text, strnlen(text, n)), changed;
    size_t pos = 0;
    while (pos < all.size()) {
        size_t e = all.find('\n', pos); if (e == std::string::npos) e = all.size();
        std::string line = all.substr(pos, e - pos); pos = e + 1;
        size_t sp = line.find(' '); if (sp == std::string::npos) continue;
        std::string name = line.substr(0, sp), val = line.substr(sp + 1);
        for (auto& st : sim_settings()) {
            if (name != st.name || st.guest_owned != guest_owned) continue;
            bool diff = false;
            switch (st.kind) {
            case 'b': { bool v = std::atoi(val.c_str()) != 0; diff = *static_cast<bool*>(st.p) != v; *static_cast<bool*>(st.p) = v; break; }
            case 'i': { int v = std::atoi(val.c_str()); diff = *static_cast<int*>(st.p) != v; *static_cast<int*>(st.p) = v; break; }
            case 'f': { float v = static_cast<float>(std::atof(val.c_str())); diff = *static_cast<float*>(st.p) != v; *static_cast<float*>(st.p) = v; break; }
            default: { std::string v = val.size() && val[0] == '=' ? val.substr(1) : val; diff = *static_cast<std::string*>(st.p) != v; *static_cast<std::string*>(st.p) = v; break; }
            }
            if (diff) changed += " " + line;
        }
    }
    g_name[0] = name_clean(g_name[0]); g_name[1] = name_clean(g_name[1]);
    logf("lobby: adopted the %s's settings%s", guest_owned ? "guest" : "host", changed.empty() ? " (all the same)" : (", changed:" + changed).c_str());
}
// Handshake trace: NEWGAME / LOADGO / ACK / BYE sent and received, the first of each (type, seq) and
// every 10th repeat (a lost LOADGO once left the guest on the menu while the host started alone).
void lobby_trace(const char* dir, uint8_t type, int seq) {
    if (type != LP_NEWGAME && type != LP_LOADGO && type != LP_ACK && type != LP_BYE) return;
    static std::map<std::pair<int, int>, int> counts[2];
    int k = dir[0] == 't' ? 0 : 1;
    int c = ++counts[k][{type, seq}];
    if (c == 1 || c % 10 == 0) logf("lobby trace: %s %s seq %d (#%d, lobby state %d)", dir,
        type == LP_NEWGAME ? "NEWGAME" : type == LP_LOADGO ? "LOADGO" : type == LP_ACK ? "ACK" : "BYE", seq, c, g_lobby_state);
}
void lobby_send(uint8_t type, const char* text = "") {
    if (g_sock == INVALID_SOCKET) return;
    LobbyPacket p{}; p.magic = kLobbyMagic; p.type = type; p.proto = kLobbyProto; p.build = lobby_build(); p.region = lobby_region(); p.swap = lobby_swap();
    std::snprintf(p.text, sizeof p.text, "%s", text);
    if (type == LP_NEWGAME || type == LP_LOADGO) { p = g_lobby_newgame; p.magic = kLobbyMagic; p.type = type; }
    if (type == LP_ACK) p.seq = g_lobby_newgame.seq;
    if (type == LP_PING) { p.seq = ++g_ping_seq; g_ping_sent[g_ping_seq & 7] = GetTickCount64(); g_ping_sent_seq[g_ping_seq & 7] = g_ping_seq; }
    if (type == LP_PONG) p.seq = g_pong_echo;
    if (type == LP_WELCOME || type == LP_BYE) p.proc = static_cast<int32_t>(g_session_nonce);   // the session's nonce
    std::string out(reinterpret_cast<const char*>(&p), sizeof p);
    if (type == LP_HELLO) g_guest_hooks = sim_hook_mask();   // the guest's own mask rides with its settings
    if (type == LP_HELLO || type == LP_WELCOME) out += sim_settings_text(type == LP_HELLO);   // extra payload: settings
    net_tx(out.data(), static_cast<int>(out.size()));
    lobby_trace("tx", type, p.seq);
    g_lobby_last_tx = GetTickCount64();
}
// LOAD GAME: the host's save goes to the guest in memory. On the host the save decoder 0xDA8B0
// (rcx = the 0x72A6-byte inner save body, still scrambled; edx = mode) is hooked: its input is
// copied at entry (it is descrambled in place) and, when it returns 1, sent to the guest in chunks
// (LP_BLOB, acknowledged with a bitmap in LP_BLOBACK). The load screen then hands over to the
// title script, which runs the start routine 0xDB1F0 (no arguments: restores the checkpoint copy
// into the live block, keeps a few per-PC fields of the old live block, requests the stage).
// Its entry on the host sends LP_LOADGO with those fields; the guest, on its idle main menu,
// runs its own 0xDA8B0 on the host's body, writes the fields, runs 0xDB1F0 and drops its menu.
// The guest's save files are never read or written.
constexpr size_t kSaveBody = 0x72A6, kBlobChunk = 1200;
std::vector<unsigned char> g_last_save;   // the last save body this copy decoded (scrambled form), for sync_*
int g_last_save_mode = 0; uint32_t g_last_save_ver = 0;
// Where g_last_save came from: 0 none (a new game cleared it), 1 a decode (a load, also of the host's
// body), 2 a save this copy made (hooked_sv8 keeps the body the game wrote; "savekeep 0" turns that
// off). g_saved_since_load: a newer save exists that could not be kept, so a resync or rejoin would
// restart from an older one.
int g_last_save_src = 0; bool g_saved_since_load = false;
bool g_save_keep = true;   // config "savekeep 0|1"
std::vector<unsigned char> g_lobby_blob;   // host: the save body being sent; guest: being received
uint32_t g_lobby_blob_have = 0, g_lobby_blob_hash = 0, g_lobby_blob_ver = 0; int g_lobby_blob_mode = 0, g_lobby_blob_id = 0;
bool g_lobby_blob_sending = false, g_lobby_pending_load = false;
uint64_t g_lobby_blob_tx = 0;
int lobby_blob_chunks() { return static_cast<int>((kSaveBody + kBlobChunk - 1) / kBlobChunk); }
uint32_t lobby_blob_full() { return lobby_blob_chunks() >= 32 ? 0xFFFFFFFFu : (1u << lobby_blob_chunks()) - 1; }
void lobby_send_blob_chunk(int i) {
    LobbyPacket p{}; p.magic = kLobbyMagic; p.type = LP_BLOB; p.proto = kLobbyProto; p.build = lobby_build();
    p.seq = g_lobby_blob_id; p.proc = i; p.arg[0] = static_cast<int16_t>(lobby_blob_chunks()); p.arg[1] = static_cast<int16_t>(g_lobby_blob_mode);
    p.blk6 = static_cast<uint32_t>(kSaveBody); p.blk158a = g_lobby_blob_hash; std::memcpy(p.text, &g_lobby_blob_ver, 4);
    if (g_sync) p.arg[3] = 0x5359;   // a resync's chunk (kSyncTag)
    size_t off = static_cast<size_t>(i) * kBlobChunk, n = std::min(kBlobChunk, kSaveBody - off);
    std::string out(reinterpret_cast<const char*>(&p), sizeof p);
    out.append(reinterpret_cast<const char*>(g_lobby_blob.data() + off), n);
    net_tx(out.data(), static_cast<int>(out.size()));
}
bool lobby_open_socket(int port, bool any) {
    if (g_sock != INVALID_SOCKET) return true;
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in me{}; me.sin_family = AF_INET; me.sin_port = htons(static_cast<u_short>(port));
    me.sin_addr.s_addr = htonl(any ? INADDR_ANY : INADDR_LOOPBACK);
    if (g_sock == INVALID_SOCKET || bind(g_sock, reinterpret_cast<sockaddr*>(&me), sizeof me) != 0) {
        if (g_sock != INVALID_SOCKET) closesocket(g_sock);
        g_sock = INVALID_SOCKET; return false;
    }
    u_long nb = 1; ioctlsocket(g_sock, FIONBIO, &nb);
    return true;
}
void lobby_leave(const char* why) {
    if (g_lobby_state >= 2 && g_lobby_state <= 3) { lobby_send(LP_BYE); ++g_bye_tx; }
    session_disconnect();
    logf("lobby: %s", why);
    g_lobby_msg = why;
    g_lobby_state = 0;
    g_lobby_pending_load = g_lobby_pending_newgame = false;   // a start that arrived before leaving must not run later
    sync_reset("lobby left");
    g_session = false;
    if (!g_ls_work) { g_ls_role = 0; }
    { extern bool g_ft_restore; if (g_fixed_time != g_fixed_time_cfg) g_ft_restore = true; }   // lobby_connected forced fixedtime on
}
void rejoin_off(const char* why);
void lobby_start(bool host) {
    rejoin_off("a new lobby");   // the panel owns the socket from here
    session_disconnect();   // an earlier session's peer must not filter this one's HELLO
    g_refused_since = 0; g_bye_left = 0;   // nor may its last BYEs reach the new peer
    g_name[host ? 0 : 1] = g_my_name; g_name[host ? 1 : 0].clear();   // this player's name goes out in HELLO / WELCOME
    if (!host) { extern void p2_random_pick(); p2_random_pick(); }
    int port = std::atoi(g_lobby_port.c_str());
    if (port <= 0 || port > 65535) { g_lobby_msg = "BAD PORT"; return; }
    bool loop = !host && g_lobby_ip == "127.0.0.1";
    // host binds the port; a guest binds any free port (port+1 for same-PC tests on loopback)
    if (!lobby_open_socket(host ? port : (loop ? port + 1 : 0), !loop || host)) { g_lobby_msg = "CANNOT OPEN THE PORT"; return; }
    {   // packets left from an earlier session (resent HELLO / WELCOME / BYE) must not start or end this one
        char buf[2048]; int drained = 0;
        u_long nb = 1; ioctlsocket(g_sock, FIONBIO, &nb);
        while (drained < 4096 && recv(g_sock, buf, sizeof buf, 0) > 0) ++drained;
        if (drained) logf("lobby: dropped %d old packets", drained);
    }
    if (host) { g_lobby_state = 1; g_lobby_msg = "WAITING FOR A PLAYER"; logf("lobby: hosting on port %d", port); }
    else {
        g_peer = sockaddr_in{}; g_peer.sin_family = AF_INET; g_peer.sin_port = htons(static_cast<u_short>(port));
        if (inet_pton(AF_INET, g_lobby_ip.c_str(), &g_peer.sin_addr) != 1) { g_lobby_msg = "BAD IP ADDRESS"; return; }
        g_session_nonce = 0;   // a BYE sent before WELCOME (lobby_leave) carries 0, not an earlier session's nonce
        g_lobby_state = 2; g_lobby_msg = "CONNECTING..."; g_lobby_last_rx = GetTickCount64();
        logf("lobby: joining %s:%d", g_lobby_ip.c_str(), port);
        session_connect();   // a host that is not there is then reported in about 3 s (lobby_pump)
    }
}
extern int g_sync_go_seq;
void lobby_connected(int role) {
    rejoin_off("a new session");
    sync_reset("lobby connected");
    g_sync_go_seq = -1;   // the host's start seqs count from its own boot: an earlier session's must not be re-ACKed
    g_lobby_state = 3; g_ls_role = role; g_fixed_time = true; g_lobby_last_rx = GetTickCount64();
    g_session = true; g_peer_last_rx = g_lobby_last_rx; g_refused_since = 0;
    g_peer_progress_ms = g_self_progress_ms = g_lobby_last_rx; g_peer_status = PeerStatus{}; g_peer_ls_epoch = g_peer_ls_T = 0;
    g_session_played = false; g_end_pending = SE_NONE; g_nosave = false; g_bye_left = 0;
    { void chat_reset(); chat_reset(); }   // sequence numbers, the outbox and the chat log are per session
    { extern bool g_ft_restore; g_ft_restore = false; }   // an earlier session's pending fixedtime restore must not turn it off in this one
    if (role == 1) session_connect();
    lobby_prefs_save(role);   // a connected session's MODE / IP / port: next launch starts from them
    g_lobby_msg = role == 1 ? "PLAYER 2 JOINED" : "WAITING FOR THE HOST";
    logf("lobby: connected as %s", role == 1 ? "host (P1)" : "guest (P2)");
}
// One received datagram: true when it was a lobby packet (handled here). The lockstep and idle
// receive loops pass theirs through this too (from = nullptr: the peer), so a lobby packet that
// arrives while they own the socket (NEWGAME resends, ACKs) is not lost, and the lobby's own drain
// leaves their packets alone once a game is starting.
bool sync_handle(const LobbyPacket& p, const char* extra, size_t extra_n);
bool session_handle(const LobbyPacket& p, bool from_peer);
bool chat_handle(const LobbyPacket& p, bool from_peer);
uint32_t session_new_nonce();
bool rejoin_handle(const LobbyPacket& p, const char* extra, size_t extra_n, const sockaddr_in* from);
bool lobby_handle(const char* data, int n, const sockaddr_in* from) {
    if (n < static_cast<int>(sizeof(LobbyPacket))) return false;
    LobbyPacket p; std::memcpy(&p, data, sizeof p);
    if (p.magic != kLobbyMagic) return false;
    const char* extra = data + sizeof p; size_t extra_n = static_cast<size_t>(n) - sizeof p;
    if (p.arg[3] != 0x5359) lobby_trace("rx", p.type, p.seq);
    bool from_peer = !from || (from->sin_addr.s_addr == g_peer.sin_addr.s_addr && from->sin_port == g_peer.sin_port);
    // first: a rejoin probe must never count as the liveness of a session its sender has ended
    if (rejoin_handle(p, extra, extra_n, from)) return true;
    if (from_peer && (g_session || g_lobby_state >= 2)) peer_alive();
    if (sync_handle(p, extra, extra_n)) return true;
    if (session_handle(p, from_peer)) return true;   // STATUS, BYE (in game too), PING in game
    if (chat_handle(p, from_peer)) return true;      // CHAT, CHATACK (sessions only)
    if (g_lobby_state == 0 && !(g_session && (p.type == LP_PING || p.type == LP_PONG))) return true;
    if (p.arg[3] == 0x5359 && (p.type == LP_BLOB || p.type == LP_BLOBACK || p.type == LP_LOADGO || p.type == LP_ACK)) return true;   // a resync's, not ours
    if (g_lobby_state == 1 && p.type == LP_HELLO && from) {
        g_peer = *from;
        char why[48] = "";
        if (p.proto != kLobbyProto) std::snprintf(why, sizeof why, "PROTOCOL %u VS %u", p.proto, kLobbyProto);
        else if (p.build != lobby_build()) std::snprintf(why, sizeof why, "DIFFERENT MOD BUILD");
        else if (p.region != lobby_region()) std::snprintf(why, sizeof why, "DIFFERENT GAME REGION");
        else if (p.swap != lobby_swap()) std::snprintf(why, sizeof why, "DIFFERENT CONFIRM BUTTON SETTING");
        if (why[0]) { lobby_send(LP_REJECT, why); logf("lobby: rejected a player: %s", why); return true; }
        g_guest_hooks = -1;
        sim_settings_apply(extra, extra_n, true);
        sim_hooks_agree();   // before WELCOME carries the host's values
        g_session_nonce = session_new_nonce();
        lobby_send(LP_WELCOME); lobby_connected(1);
        return true;
    }
    if (from && !(from->sin_addr.s_addr == g_peer.sin_addr.s_addr && from->sin_port == g_peer.sin_port)) return true;
    g_lobby_last_rx = GetTickCount64();
    switch (p.type) {
    case LP_HELLO: if (g_lobby_state == 3 && g_ls_role == 1) lobby_send(LP_WELCOME); break;   // our WELCOME was lost
    case LP_WELCOME: if (g_lobby_state == 2) { sim_settings_apply(extra, extra_n, false); g_session_nonce = static_cast<uint32_t>(p.proc); lobby_connected(2); } break;
    case LP_REJECT: if (g_lobby_state == 2) { g_lobby_state = 0; g_lobby_msg = std::string("REJECTED: ") + p.text; logf("lobby: rejected: %s", p.text); } break;
    case LP_PING: g_pong_echo = p.seq; lobby_send(LP_PONG); break;
    case LP_PONG: rtt_take_pong(p.seq); break;
    case LP_BYE: if (g_lobby_state >= 1 && g_lobby_state <= 3) lobby_leave(g_ls_role == 1 ? "PLAYER 2 LEFT" : "THE HOST LEFT"); break;
    case LP_NEWGAME:
        if (g_ls_role == 2 && (g_lobby_state == 3 || g_lobby_state == 4)) {
            if (g_lobby_state == 4) { if (p.seq == g_lobby_newgame.seq) lobby_send(LP_ACK); break; }   // our ACK was lost
            g_lobby_newgame = p; g_lobby_pending_newgame = true;
            if (p.pad_[0] >= 1 && p.pad_[0] <= 30 && g_ls_delay != p.pad_[0]) { logf("lobby: input delay %d from the host (was %d)", p.pad_[0], g_ls_delay); g_ls_delay = p.pad_[0]; }
        }
        break;
    case LP_ACK: if (g_ls_role == 1 && p.seq == g_lobby_newgame.seq) g_lobby_acked = p.seq; break;
    case LP_BLOB:   // guest: a chunk of the host's save body
        if (g_ls_role == 2 && (g_lobby_state == 3 || g_lobby_state == 4) && p.blk6 == kSaveBody && p.arg[0] == lobby_blob_chunks() && p.proc >= 0 && p.proc < p.arg[0]) {
            if (p.seq != g_lobby_blob_id || g_lobby_blob.size() != kSaveBody) {
                if (g_lobby_state == 4) break;   // a game is already starting
                g_lobby_blob.assign(kSaveBody, 0); g_lobby_blob_have = 0; g_lobby_blob_id = p.seq;
            }
            size_t off = static_cast<size_t>(p.proc) * kBlobChunk, want = std::min(kBlobChunk, kSaveBody - off);
            if (extra_n != want) break;
            std::memcpy(g_lobby_blob.data() + off, extra, want);
            g_lobby_blob_have |= 1u << p.proc; g_lobby_blob_hash = p.blk158a; g_lobby_blob_mode = p.arg[1]; std::memcpy(&g_lobby_blob_ver, p.text, 4);
            LobbyPacket a{}; a.magic = kLobbyMagic; a.type = LP_BLOBACK; a.seq = g_lobby_blob_id; a.blk6 = g_lobby_blob_have;
            net_tx(reinterpret_cast<const char*>(&a), sizeof a);
            if (g_lobby_blob_have == lobby_blob_full()) {
                static int logged = -1;
                if (logged != g_lobby_blob_id) { logged = g_lobby_blob_id; logf("lobby: received the host's save (%zu bytes, mode %d, version %08X)", kSaveBody, g_lobby_blob_mode, g_lobby_blob_ver); g_lobby_msg = "HOST IS LOADING A SAVE"; }
            }
        }
        break;
    case LP_BLOBACK: if (g_ls_role == 1 && p.seq == g_lobby_blob_id) { g_lobby_blob_have |= p.blk6; if (g_lobby_blob_have == lobby_blob_full() && g_lobby_blob_sending) { g_lobby_blob_sending = false; logf("lobby: the guest has the save"); } } break;
    case LP_LOADGO:
        if (g_ls_role == 2 && (g_lobby_state == 3 || g_lobby_state == 4)) {
            if (g_lobby_state == 4) { if (p.seq == g_lobby_newgame.seq) lobby_send(LP_ACK); break; }
            g_lobby_newgame = p; g_lobby_pending_load = true;
            if (p.pad_[0] >= 1 && p.pad_[0] <= 30 && g_ls_delay != p.pad_[0]) { logf("lobby: input delay %d from the host (was %d)", p.pad_[0], g_ls_delay); g_ls_delay = p.pad_[0]; }
        }
        break;
    }
    return true;
}
void lobby_pump() {
    if (g_sock == INVALID_SOCKET || g_lobby_state == 0 || g_ls_work) return;
    char buf[2048]; sockaddr_in from{}; int fl = sizeof from;
    for (int i = 0; i < 64; ++i) {
        // once a game is starting the lockstep / pad-follow packets are not ours: only peek at them
        int n = recvfrom(g_sock, buf, sizeof buf, g_lobby_state == 4 ? MSG_PEEK : 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n <= 0) { if (n < 0) net_note_err("lobby recv"); break; }
        bool mine = n >= static_cast<int>(sizeof(LobbyPacket)) && std::memcmp(buf, &kLobbyMagic, 4) == 0;
        if (g_lobby_state == 4) {
            if (!mine) break;
            recvfrom(g_sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        }
        lobby_handle(buf, n, &from);
        fl = sizeof from;
    }
    uint64_t now = GetTickCount64();
    if (g_lobby_state == 2 && now - g_lobby_last_tx > 500) lobby_send(LP_HELLO);
    // On the title: 10 s without a packet, or 3 s of "connection refused" with nothing valid since
    // (the peer's port is closed: no game there, or it was closed; reported on the connected socket).
    bool refused = g_refused_since && now - g_refused_since >= static_cast<uint64_t>(g_to_refused);
    if (g_lobby_state == 2 && refused) { g_lobby_state = 0; g_lobby_msg = "NO HOST AT THAT ADDRESS"; logf("lobby: connection refused while joining"); }
    if (g_lobby_state == 2 && now - g_lobby_last_rx > static_cast<uint64_t>(g_to_lobby)) { g_lobby_state = 0; g_lobby_msg = "NO ANSWER FROM THE HOST"; }
    if (g_lobby_state == 3 && now - g_lobby_last_tx > 250) lobby_send(LP_PING);
    if (g_lobby_state == 3 && refused) lobby_leave(g_ls_role == 1 ? "PLAYER 2 CLOSED THE GAME" : "THE HOST CLOSED THE GAME");
    else if (g_lobby_state == 3 && now - g_lobby_last_rx > static_cast<uint64_t>(g_to_lobby)) lobby_leave("CONNECTION LOST");
    if (g_lobby_state == 4 && g_ls_role == 1 && g_lobby_acked != g_lobby_newgame.seq && now - g_lobby_last_tx > 100) lobby_send(g_lobby_newgame.type == LP_LOADGO ? LP_LOADGO : LP_NEWGAME);
    if (g_ls_role == 1 && g_lobby_blob_sending && now - g_lobby_blob_tx > 100) {
        g_lobby_blob_tx = now;
        for (int i = 0; i < lobby_blob_chunks(); ++i) if (!(g_lobby_blob_have & (1u << i))) lobby_send_blob_chunk(i);
    }
}
// Host: the NEW GAME submenu's die (0xDE1D0) with result 1 starts the game through the menu's
// script proc; its choices are captured and sent to the guest.
void hooked_ngdie(unsigned char* sm) {
    int result = *reinterpret_cast<int*>(sm + 0x8C);
    int proc = *reinterpret_cast<int*>(sm + 0x70);
    int16_t args[4]; std::memcpy(args, sm + 0x90, 8);
    g_ngdie_hook.call<void>(sm);
    if (result == 1 && proc > 1) { g_last_save.clear(); g_last_save_src = 0; g_saved_since_load = false; sync_reset("new game"); if (g_nosave) { g_nosave = false; logf("save: saving is on again (a new game)"); } }
    if (g_lobby_state == 3 && g_ls_role == 1 && result == 1 && proc > 1) {
        auto* blk = state_block();
        g_lobby_newgame = LobbyPacket{}; g_lobby_newgame.seq = ++g_lobby_seq; g_lobby_newgame.proc = proc;
        std::memcpy(g_lobby_newgame.arg, args, 8);
        host_pick_delay(g_lobby_newgame);
        g_lobby_newgame.blk6 = blk ? *reinterpret_cast<uint16_t*>(blk + 6) & 0x0824u : 0;
        g_lobby_newgame.blk158a = blk ? *reinterpret_cast<uint16_t*>(blk + 0x158A) & 3u : 0;
        g_lobby_state = 4; g_ls_epoch = 0; ls_forget_prev();
        g_lobby_msg = "STARTING";
        logf("lobby: NEW GAME (proc %X, %d %d %d %d) sent to the guest", proc, args[0], args[1], args[2], args[3]);
        lobby_send(LP_NEWGAME);
    }
}
// Guest: start the same game as the host (on the idle main menu).
// The host's LOAD GAME goes through the title script, which stops the title music (sd_set 0x01FFFF0B,
// twice) before the start routine 0xDB1F0. The guest (and a resync / rejoin restart, both copies)
// calls 0xDB1F0 directly, so the current song kept playing (BGM state [0x17833D8] 3) while the new
// stage's sound package reloaded the sequence bank (0x61AB0 -> 0x1793C40) under it: the old song's
// channels then read the new bank's bytes, and now and then a loop-end opcode (0xE8, 0x68930) jumped
// to a null loop point and the sound update faulted at 0x677B5 (seen in about 1 of 3 guest loads).
// Stop the song first with the game's own BGM command (0x6F8D0(0x01FFFFFF): queued, the sequencer
// runs it within two frames: song -1, all channels off 0x66040, state 0).
void bgm_stop_before_load() {
    int st = at<int32_t>(0x17833D8); uint32_t song = at<uint32_t>(0x17833DC);
    reinterpret_cast<void (*)(uint32_t)>(g_base + 0x06F8D0)(0x01FFFFFFu);
    logf("sound: music stopped before the load (BGM state %d, song %08X)", st, song);
}
void lobby_apply_newgame() {
    if (!g_lobby_pending_newgame || !main_menu_idle()) return;
    g_lobby_pending_newgame = false;
    g_last_save.clear(); g_last_save_src = 0; g_saved_since_load = false; sync_reset("new game");
    auto& n = g_lobby_newgame;
    if (auto* blk = state_block()) {
        auto& w6 = *reinterpret_cast<uint16_t*>(blk + 6); w6 = static_cast<uint16_t>((w6 & ~0x0824u) | n.blk6);
        auto& w = *reinterpret_cast<uint16_t*>(blk + 0x158A); w = static_cast<uint16_t>((w & ~3u) | n.blk158a);
    }
    at<uint16_t>(0x17DBCF4) = 0x8000; at<uint16_t>(0x17DBCF6) = 0x8000;
    alignas(16) int64_t vals[5] = {1, n.arg[0], n.arg[1], n.arg[2], n.arg[3]};
    alignas(16) struct { uint16_t count; uint8_t pad_[6]; int64_t* p; } argv{6, {}, vals};
    logf("lobby: starting the host's NEW GAME (proc %X, %d %d %d %d)", n.proc, n.arg[0], n.arg[1], n.arg[2], n.arg[3]);
    reinterpret_cast<int64_t (*)(int, void*)>(g_base + 0x0A7920)(n.proc, &argv);
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8B30)(g_menu_drv);
    g_lobby_state = 4; g_ls_epoch = 0; ls_forget_prev(); g_lobby_open = false; g_lobby_suppress = true;
    g_lobby_msg = "STARTING";
    lobby_send(LP_ACK);
}
SafetyHookInline g_savedec_hook, g_loadstart_hook;
int hooked_savedec(unsigned char* body, int mode) {   // 0xDA8B0
    bool cap = g_lobby_state == 3 && g_ls_role == 1;
    std::vector<unsigned char> copy;
    if (cap) copy.assign(body, body + kSaveBody);
    uint32_t ver = at<uint32_t>(0x17D51CC);
    std::vector<unsigned char> keep(body, body + kSaveBody);
    int r = g_savedec_hook.call<int>(body, mode);
    if (r == 1) { g_last_save = std::move(keep); g_last_save_mode = mode; g_last_save_ver = ver; g_last_save_src = 1; g_saved_since_load = false; }
    logf("lobby: save decode 0xDA8B0 (mode %d, version %08X) -> %d, from %p", mode, ver, r, __builtin_return_address(0));
    if (cap && r == 1) {
        g_lobby_blob = std::move(copy); g_lobby_blob_mode = mode; g_lobby_blob_ver = ver; g_lobby_blob_id = ++g_lobby_seq;
        g_lobby_blob_hash = fnv(g_lobby_blob.data(), g_lobby_blob.size()); g_lobby_blob_have = 0; g_lobby_blob_sending = true; g_lobby_blob_tx = 0;
        logf("lobby: sending the save to the guest (%d chunks)", lobby_blob_chunks());
    }
    return r;
}
// The host's live state-block fields that 0xDB1F0 may keep from before the load: +6, +8, +0x14,
// +0x18, +0x1A (bytes 6..0x1B) and +0x158A; they travel in LP_LOADGO's text.
struct LoadKeep { unsigned char head[0x16]; uint16_t w158a; };
void p2_state_reset();
int hooked_loadstart() {   // 0xDB1F0
    sync_reset("load start");
    p2_state_reset();   // a new load: P2 starts from the loaded state, not from an earlier game
    auto* blk = state_block();
    logf("lobby: load start 0xDB1F0 from %p (block +6 %04X +8 %08X +0x158A %04X)", __builtin_return_address(0),
         blk ? *reinterpret_cast<uint16_t*>(blk + 6) : 0, blk ? *reinterpret_cast<uint32_t*>(blk + 8) : 0, blk ? *reinterpret_cast<uint16_t*>(blk + 0x158A) : 0);
    if (g_lobby_state == 3 && g_ls_role == 1 && blk && !g_lobby_blob.empty()) {
        LoadKeep k{}; std::memcpy(k.head, blk + 6, sizeof k.head); k.w158a = *reinterpret_cast<uint16_t*>(blk + 0x158A);
        g_lobby_newgame = LobbyPacket{}; g_lobby_newgame.type = LP_LOADGO; g_lobby_newgame.seq = ++g_lobby_seq;
        g_lobby_newgame.proc = g_lobby_blob_id; g_lobby_newgame.blk158a = g_lobby_blob_hash;
        host_pick_delay(g_lobby_newgame);
        static_assert(sizeof(LoadKeep) <= sizeof(LobbyPacket::text));
        std::memcpy(g_lobby_newgame.text, &k, sizeof k);
        g_lobby_state = 4; g_ls_epoch = 0; ls_forget_prev(); g_lobby_msg = "STARTING";
        logf("lobby: LOAD GAME start sent to the guest");
        lobby_send(LP_LOADGO);
    }
    return g_loadstart_hook.call<int>();
}
SafetyHookInline g_sv4_hook, g_sv6_hook, g_sv10_hook;
// For rejoin_safe ("SAVING"): the last frame the card manager polled any save op on this copy, and
// whether the last real handler call was still busy (0) and on which frame. Read out of ticks only.
uint64_t g_sv_poll_frame = 0, g_sv_busy_frame = 0; bool g_sv_busy = false;
SafetyHookInline g_sv8_hook;
bool g_sv8_wrote = false;   // the real op 8 handler returned 1 (it wrote the file and updated the card's slot list)
int save_handler_real(SafetyHookInline& h, unsigned char* mgr) {
    int r = h.call<int>(mgr);
    if (&h == &g_sv8_hook && r == 1) g_sv8_wrote = true;
    g_sv_busy = r == 0; if (g_sv_busy) g_sv_busy_frame = g_frames;
    return r;
}
int save_handler(uint32_t op, SafetyHookInline& h, unsigned char* mgr) {
    g_sv_poll_frame = g_frames;
    if (g_nosave) {   // the guest after its session ended: this is the host's world (session_end)
        if (g_saves_blocked++ < 20) logf("save: op %u refused (the session ended; saving is off until a load or a new game)", op);
        toast("SAVING IS OFF: THE CO-OP SESSION ENDED");
        return -1;
    }
    // The session ended, or the host's lockstep paused (ls_refuse, between epochs), while the host held
    // a result back: hand it over now, do not write again. Kept for later it would answer a later
    // request without a write (the real handler's last step returns 1 again when polled) and
    // hooked_sv8 would keep a body that was never written.
    if (g_sv_host.have && (!g_ls_role || (g_ls_role == 1 && !g_ls_active))) {
        g_sv_host.have = false;
        logf("save: host op %u hands its held result %d to the game (%s)", op, g_sv_host.res, g_ls_role ? "lockstep paused" : "the session ended");
        return g_sv_host.res;
    }
    if (!g_ls_role) {   // no co-op role; after a lobby session ended (session_end), "savedry 1" still applies on the host
        if (g_save_dry && g_session_ends) { logf("save: op %u result 1 (dry run, nothing written; the session ended)", op); return 1; }
        return save_handler_real(h, mgr);
    }
    if (g_ls_role == 2) {
        if (!g_ls_active) {   // paused / between epochs: the guest never writes
            if (g_saves_blocked++ < 20) logf("save: guest op %u refused (no lockstep)", op);
            toast("SAVING HAPPENS ON THE HOST'S GAME");
            return -1;
        }
        if (g_sv_guest.have && g_sv_guest.epoch == g_ls_epoch && g_ls_T >= g_sv_guest.tick) {
            if (g_ls_T != g_sv_guest.tick) logf("save: guest late for the host's result (tick %u, wanted %u)", g_ls_T, g_sv_guest.tick);
            int r = g_sv_guest.res; g_sv_guest_done = g_sv_guest.seq; g_sv_guest.have = false; ++g_saves_blocked;
            logf("save: guest op %u takes the host's result %d at tick %u (nothing written here)", op, r, g_ls_T);
            if (op == 8) toast(r == 1 ? "SAVED ON THE HOST'S GAME" : "THE HOST'S SAVE FAILED");
            return r;
        }
        return 0;
    }
    if (!g_ls_active) return g_save_dry ? 1 : save_handler_real(h, mgr);
    if (g_sv_host.have && (g_sv_host.epoch != g_ls_epoch || g_sv_host.op != op)) {   // not this request's result
        logf("save: host drops a held result %d of op %u epoch %u (now op %u epoch %u)", g_sv_host.res, g_sv_host.op, g_sv_host.epoch, op, g_ls_epoch);
        g_sv_host.have = false;
    }
    if (g_sv_host.have) {
        if (g_ls_T < g_sv_host.tick) return 0;
        g_sv_host.have = false;
        logf("save: host op %u hands its result %d to the game at tick %u", op, g_sv_host.res, g_ls_T);
        return g_sv_host.res;
    }
    int r = g_save_dry ? 1 : save_handler_real(h, mgr);
    if (r == 0) return 0;
    g_sv_host = SaveRes{++g_sv_seq, g_ls_epoch, g_ls_T + static_cast<uint32_t>(std::max(guest_delay(), host_delay())) + 3, op, r, true};   // as warp_request
    logf("save: host op %u result %d at tick %u%s (index %d), applied at tick %u on both copies", op, r, g_ls_T, g_save_dry ? " (dry run, nothing written)" : "",
         *reinterpret_cast<int*>(mgr + 0x13C), g_sv_host.tick);
    return 0;
}
// Keeping the newest save (read from the code dump; NOTES "Keeping the host's newest save"):
// - the save actor (0xCF5D0) encodes the checkpoint into its own 0x72A6-byte body at actor+0x35C0
//   with 0xDB300(body, slot, mode = [actor+0x35B8]), then asks the card manager to write it
//   (0xF7B70, its only caller): manager+0x190 = that body, +0x198 = 0x72A6, +0x140 = 0 (step);
// - the op 8 handler (0xFB450) steps through the write: step 11 encrypts the body in place (0xF8D40)
//   right before the file write, step 12 decrypts it back (0xF8DA0) when the write ends, ok or not;
// - the load screen decodes the same layout: 0xDA8B0(actor+0x35C0, [actor+0x35B8]).
// So at step 0 the body is plain, complete, and in the form 0xDA8B0 takes, with its mode 8 bytes
// before it. It is copied there (also under "savedry 1", where the real handler never runs) and
// kept when the op hands result 1 to the game.
std::vector<unsigned char> g_sv8_cand; int g_sv8_cand_mode = 0; bool g_sv8_cand_ok = false;
uint64_t g_slot_guard_until = 0;   // last_slot_guard: frames to watch after a save result with no write here
void sv8_capture(unsigned char* m) {
    if (*reinterpret_cast<int*>(m + 0x140) != 0) return;   // not step 0: the body may be encrypted
    auto* body = *reinterpret_cast<unsigned char**>(m + 0x190);
    uint32_t len = *reinterpret_cast<uint32_t*>(m + 0x198);
    g_sv8_cand_ok = false;
    if (!body || len != kSaveBody) return;
    uint32_t ver = at<uint32_t>(0x17D51CC);   // the same markers 0xDA8B0 checks first
    if (body[0x1598] != 0xAA || body[0x159D] != 0x55 || std::memcmp(body + 0x1599, &ver, 4) != 0) return;
    g_sv8_cand.assign(body, body + kSaveBody);
    g_sv8_cand_mode = *reinterpret_cast<int*>(body - 8);
    g_sv8_cand_ok = true;
}
int hooked_sv8(unsigned char* m) {
    bool keep = g_save_keep && g_ls_role != 2 && !g_nosave;   // the guest never saves its own game
    if (keep) sv8_capture(m);
    int r = save_handler(8, g_sv8_hook, m);
    if (r == 0) return r;
    // a save this copy made (real or dry run; a guest's result is the host's save, not its own)
    if (r == 1 && keep && g_sv8_cand_ok) {
        g_last_save = g_sv8_cand; g_last_save_mode = g_sv8_cand_mode; g_last_save_ver = at<uint32_t>(0x17D51CC);
        g_last_save_src = 2; g_saved_since_load = false;
        logf("save: kept this save for a later resync or rejoin (%zu bytes, mode %d)", g_last_save.size(), g_last_save_mode);
    } else if (r == 1 && g_ls_role != 2 && !g_nosave && !g_saved_since_load) {
        g_saved_since_load = true;
        logf("save: saved since the last load, not kept (%s): a resync or rejoin restarts from an older save", g_save_keep ? "no body found" : "savekeep 0");
    }
    if (r == 1 && !g_sv8_wrote) { g_slot_guard_until = g_frames + 600; logf("save: op 8 result 1 without a write on this copy: watching the save screen's last slot"); }
    g_sv8_cand_ok = false; g_sv8_wrote = false;
    return r;
}
// The save screen's slot list (0xCE3BE / 0xCF9D0) puts its cursor on the last slot used,
// [0x17DBCF4] (slot; [0x17DBCF6] the card, 0x8000 none), and searches for it page by page in the
// card manager's slot bitmap ([0x1698EE0]+0x1420, 2 bits per slot, 0xFAAA0), with no end if that
// slot is not in the bitmap. Only the real op 8 handler's last step (0xFB6DD) adds a new slot there,
// but the save screen sets the last slot (0xD05F7) on every copy that got result 1: a guest (it
// never writes) or a dry-run host then hung for good the next time the list opened (seen live:
// both copies, after a second SAVE in a Rose call). On those copies the last slot is set back to
// none when the bitmap does not hold it, as after the guest's loads (lobby_apply_load, sync_restart).
// Only for 600 frames after such a result (the save screen sets it a few frames later): on the
// title the bitmap is not read yet, and a host's real last slot must stay.
void last_slot_guard() {
    if (!g_slot_guard_until) return;
    if (g_frames > g_slot_guard_until) { g_slot_guard_until = 0; return; }
    uint16_t slot = at<uint16_t>(0x17DBCF4);
    if (slot == 0x8000 && at<uint16_t>(0x17DBCF6) == 0x8000) return;
    auto* mgr = at<unsigned char*>(0x1698EE0);
    if (!mgr) return;
    bool have = slot <= 0x31 && ((*reinterpret_cast<uint32_t*>(mgr + 0x1420 + (slot >> 4) * 4) >> ((slot & 15) * 2)) & 3) != 0;
    if (have) return;
    logf("save: last slot %u (card %u) is not on this PC's card: set to none (the save list would search for it forever)", slot, at<uint16_t>(0x17DBCF6));
    at<uint16_t>(0x17DBCF4) = 0x8000; at<uint16_t>(0x17DBCF6) = 0x8000;
    g_slot_guard_until = 0;
}
int hooked_sv4(unsigned char* m) { return save_handler(4, g_sv4_hook, m); }
int hooked_sv6(unsigned char* m) { return save_handler(6, g_sv6_hook, m); }
int hooked_sv10(unsigned char* m) { return save_handler(10, g_sv10_hook, m); }
// Guest: load the host's save from memory (on the idle main menu, once the whole body is here).
void lobby_apply_load() {
    if (!g_lobby_pending_load || !main_menu_idle()) return;
    auto& n = g_lobby_newgame;
    if (g_lobby_blob_id != n.proc || g_lobby_blob_have != lobby_blob_full()) return;   // still receiving
    g_lobby_pending_load = false;
    auto fail = [&](const char* why) { logf("lobby: cannot load the host's save: %s", why); g_lobby_msg = why; lobby_leave(why); };
    if (fnv(g_lobby_blob.data(), g_lobby_blob.size()) != n.blk158a || n.blk158a != g_lobby_blob_hash) return fail("SAVE DATA DAMAGED IN TRANSFER");
    if (g_lobby_blob_ver != at<uint32_t>(0x17D51CC)) return fail("SAVE FROM ANOTHER GAME DATA VERSION");
    auto* blk = state_block();
    if (!blk || !at<uint64_t>(0x1675340)) return fail("GAME NOT READY");
    std::vector<unsigned char> body = g_lobby_blob;   // descrambled in place
    int r = reinterpret_cast<int (*)(unsigned char*, int)>(g_base + 0x0DA8B0)(body.data(), g_lobby_blob_mode);
    logf("lobby: decoded the host's save -> %d", r);
    if (r != 1) return fail("THE HOST'S SAVE DID NOT DECODE");
    LoadKeep k; std::memcpy(&k, n.text, sizeof k);
    std::memcpy(blk + 6, k.head, sizeof k.head); *reinterpret_cast<uint16_t*>(blk + 0x158A) = k.w158a;
    bgm_stop_before_load();
    reinterpret_cast<int (*)()>(g_base + 0x0DB1F0)();
    at<uint16_t>(0x17DBCF4) = 0x8000; at<uint16_t>(0x17DBCF6) = 0x8000;   // no save slot of this PC is in use
    reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8B30)(g_menu_drv);
    g_lobby_state = 4; g_ls_epoch = 0; ls_forget_prev(); g_lobby_open = false; g_lobby_suppress = true; g_lobby_msg = "STARTING";
    logf("lobby: started the host's save (area %s)", reinterpret_cast<const char*>(blk + 0x2C));
    lobby_send(LP_ACK);
}

// Loading the host's save in game, after the world check found different games (g_ls_off). The
// guest asks (F8, or L1+R1+Select on its pad: LP_SYNCREQ); the host sends the last save it decoded
// (g_last_save, kept from its own load or its newest save: no file is read) in the LP_BLOB chunks of LOAD GAME, then
// LP_LOADGO with its live head fields. The guest decodes it in memory, writes the fields and runs
// the start routine 0xDB1F0 (restore the checkpoint, request the stage), then LP_ACK; on the ACK
// the host restarts from the body it sent (g_lobby_blob) the same way. Both then count epochs from
// the base the host chose (a multiple of 1000 above every epoch either copy has used, in LOADGO.blk6),
// so the next player that appears is epoch base + 1 on both, and the world check runs again there.
// The guest re-ACKs a repeated LOADGO by its seq even after its first epoch (all ACKs lost).
// A rejoin after a drop (rejoin_begin_session) starts from the same paused state and runs this flow.
constexpr int16_t kSyncTag = 0x5359;   // arg[3] of BLOB / BLOBACK / LOADGO / ACK that belong to a resync
uint64_t g_sync_tx = 0;
int g_sync_go_seq = -1;   // guest: the resync start it acknowledged
int g_sync_prevkey = 0;
uint32_t g_sync_base = 1000;     // host: the epoch base of the restart it sent (LOADGO.blk6)
uint32_t g_sync_restarts = 0;    // successful sync_restart calls on this copy (ls.state syncRestarts)

// ---- rejoin after a dropped session (state; the functions are before session_end) ----------------
// After a lobby session ends the guest plays on in the host's world (g_nosave) and probes the host's
// port with the old session nonce; the host listens for it. Once the host answers "ready" the guest
// can ask (F8 / L1+R1+Select), the host accepts (the same keys), and both start a new session in the
// "co-op paused" state of a refused world check, from which the resync above loads the host's save
// on both copies and lockstep resumes. Protocol and rules: "rejoin after a dropped session", before session_end.
enum : int { RJ_READY = 0, RJ_NOSAVE, RJ_BUSY, RJ_TITLE };
struct Rejoin {
    int role = 0;                 // 1 host / 2 guest of the ended session; 0 = rejoin off
    uint32_t nonce = 0;           // the ended session's nonce (the credential)
    uint32_t nonce_prev = 0;      // host: also accepted (an accepted rejoin whose guest never answered)
    uint64_t armed_ms = 0;
    bool want = false;            // F8 / L1+R1+Select (rejoin_input, mid-pass): acted on at the next frame start
    int prevkey = 0;
    // guest
    int host_status = -1, shown_status = -2; std::string host_why;
    uint64_t state_rx_ms = 0, probe_tx_ms = 0; int32_t probe_seq = 0;
    int16_t req_id = 0; bool asking = false; uint64_t ask_ms = 0; int ask_left_s = 0;
    // host
    int16_t host_req = 0; int req_state = 0; uint64_t req_ms = 0, req_last_ms = 0, ping_tx_ms = 0;   // req_state: 0 none, 1 waiting, 2 expired, 3 accepted
    uint32_t req_nonce = 0;       // host: the nonce the request arrived with (nonce or nonce_prev): RJGO carries it,
                                  // resends match it, and a failed flight keeps it accepted (session_end's prev)
    std::string guest_settings; uint32_t peer_epoch = 0; char guest_area[16] = {};
    LobbyPacket go{}; std::string go_extra; uint64_t go_tx_ms = 0;
    // a session started by a rejoin, until lockstep resumes
    bool flight = false; uint64_t flight_ms = 0, defer_ms = 0;
    // the on-screen lines out of a session (lobby_draw)
    std::string msg1, msg2; uint64_t msg_until = 0;
};
Rejoin g_rj;
struct RejoinStats { uint64_t probes_tx = 0, probes_rx = 0, states_tx = 0, states_rx = 0, foreign_rx = 0, asks = 0,
                     accepts = 0, rejoins = 0, fails = 0, expired = 0; std::string last_fail; };
RejoinStats g_rjs;               // never reset (tests read deltas)
bool g_rejoin_on = true;         // config "rejoin 0" turns the feature off
int g_rj_ask_ms = 30000, g_rj_probe_ms = 2000;   // bridge session.timeouts {rejoinAsk, probe}
// For rejoin_safe; kept across arm / off so a fresh arm does not look like a player work change.
unsigned char* g_rj_work = nullptr; uint64_t g_rj_work_frame = 0, g_rj_inject_frame = 0;
bool rejoin_safe(bool host, const char** why);
void rejoin_fail(const std::string& why);
// After this restart the host usually reloads an area it already has loaded (faster) and the guest
// comes from another one, so actors that run while the area loads can start a tick apart (seen:
// w14a's emitters 0x1A7770, the effect RNG a tick behind on the guest). A second restart at tick 10
// or 300 did not line them up either (area loading is not frame-exact). Actors, the main RNG, the
// state block and the players matched; the effect RNG is therefore only logged, not hashed.
bool sync_restart(const std::vector<unsigned char>& saved, int mode, uint32_t ver, const LoadKeep& k, bool guest, uint32_t base = 1000) {
    auto* blk = state_block();
    if (!blk || !at<uint64_t>(0x1675340)) { g_sync_msg = "GAME NOT READY"; return false; }
    if (ver != at<uint32_t>(0x17D51CC)) { g_sync_msg = "THE SAVE IS FROM ANOTHER GAME DATA VERSION"; return false; }
    std::vector<unsigned char> body = saved;   // descrambled in place
    int r = reinterpret_cast<int (*)(unsigned char*, int)>(g_base + 0x0DA8B0)(body.data(), mode);
    logf("sync: decoded the %s save -> %d", guest ? "host's" : "own", r);
    if (r != 1) { g_sync_msg = "THE SAVE DID NOT DECODE"; return false; }
    std::memcpy(blk + 6, k.head, sizeof k.head); *reinterpret_cast<uint16_t*>(blk + 0x158A) = k.w158a;
    bgm_stop_before_load();
    reinterpret_cast<int (*)()>(g_base + 0x0DB1F0)();
    if (guest) { at<uint16_t>(0x17DBCF4) = 0x8000; at<uint16_t>(0x17DBCF6) = 0x8000; }   // no save slot of this PC is in use
    // Restarted epochs are numbered from the base (>= 1000, above every epoch used before), so packets
    // of the epochs before (the peer resends while it waits; LsPacket has no nonce) are never taken
    // for the new ones. g_ls_dead is cleared too: a world-check refusal (ls_refuse) set it, and with
    // g_ls_off now false session_tick would read it as a lockstep that gave up and end the session.
    g_ls_off = false; g_ls_dead = false; g_ls_epoch = base; ls_forget_prev(); g_sync = 4; ++g_sync_restarts;
    g_ls_active = false;   // the rest of this epoch (until the area unloads) runs without lockstep
    g_sync_msg = "RESTARTING FROM THE HOST'S SAVE"; g_sync_hint = "";
    logf("sync: restarted from the host's save (area %s, epochs from %u)", reinterpret_cast<const char*>(blk + 0x2C), base);
    return true;
}
void sync_send(uint8_t type, const char* text = "", int seq = 0, uint32_t world = 0) {
    LobbyPacket n{}; n.magic = kLobbyMagic; n.type = type; n.seq = seq; n.blk6 = world; n.arg[3] = kSyncTag;
    std::snprintf(n.text, sizeof n.text, "%s", text);
    net_tx(reinterpret_cast<const char*>(&n), sizeof n);
}
bool sync_handle(const LobbyPacket& p, const char* extra, size_t extra_n) {
    if (!g_ls_role) return false;
    bool tagged = p.arg[3] == kSyncTag;
    if ((p.type == LP_BLOB || p.type == LP_BLOBACK || p.type == LP_LOADGO || p.type == LP_ACK) && !tagged) return false;
    switch (p.type) {
    case LP_REFUSED:   // the host refused this epoch (e.g. our clock wait timed out before its world arrived)
        if (g_ls_role == 2 && !g_ls_off && g_ls_work && p.seq == static_cast<int>(g_ls_epoch)) { char a[16]; std::memcpy(a, p.text, 15); a[15] = 0; ls_refuse(a, p.blk6); }
        return true;
    case LP_SYNCREQ:
        if (g_ls_role != 1 || !g_ls_off) return true;
        if (g_sync >= 2) return true;   // already sending
        if (g_last_save.size() != kSaveBody) {
            sync_send(LP_SYNCNO, "THE HOST HAS NO SAVE TO SHARE");
            logf("sync: the guest asked for the save, but this copy has none (new game?)");
            if (g_rj.flight) rejoin_fail("THE HOST HAS NO SAVE TO SHARE");
            return true;
        }
        g_lobby_blob = g_last_save; g_lobby_blob_mode = g_last_save_mode; g_lobby_blob_ver = g_last_save_ver; g_lobby_blob_id = ++g_lobby_seq;
        g_lobby_blob_hash = fnv(g_lobby_blob.data(), g_lobby_blob.size()); g_lobby_blob_have = 0; g_lobby_blob_sending = true; g_lobby_blob_tx = 0;
        g_sync = 2; g_sync_msg = "PLAYER 2 IS LOADING YOUR SAVE"; g_sync_hint = "";
        logf("sync: the guest asked for the save: sending it (%d chunks)", lobby_blob_chunks());
        return true;
    case LP_SYNCNO:
        if (g_ls_role == 2 && g_sync == 1) { g_sync = 0; g_sync_msg = p.text; logf("sync: refused by the host: %s", p.text); }
        if (g_ls_role == 1 && (g_sync == 2 || g_sync == 3)) {   // the guest could not take the save
            g_sync = 0; g_lobby_blob_sending = false; g_sync_msg = std::string("PLAYER 2 COULD NOT LOAD: ") + p.text;
            logf("sync: the guest could not load the save: %s", p.text);
        }
        if (g_rj.flight) { char t[48]; std::memcpy(t, p.text, 47); t[47] = 0; rejoin_fail(t); }   // a rejoin has no paused co-op to go back to
        return true;
    case LP_BLOB:
        if (g_ls_role != 2 || g_sync != 1) return false;
        if (p.blk6 != kSaveBody || p.arg[0] != lobby_blob_chunks() || p.proc < 0 || p.proc >= p.arg[0]) return true;
        if (p.seq != g_lobby_blob_id || g_lobby_blob.size() != kSaveBody) { g_lobby_blob.assign(kSaveBody, 0); g_lobby_blob_have = 0; g_lobby_blob_id = p.seq; }
        {
            size_t off = static_cast<size_t>(p.proc) * kBlobChunk, want = std::min(kBlobChunk, kSaveBody - off);
            if (extra_n != want) return true;
            std::memcpy(g_lobby_blob.data() + off, extra, want);
            g_lobby_blob_have |= 1u << p.proc; g_lobby_blob_hash = p.blk158a; g_lobby_blob_mode = p.arg[1]; std::memcpy(&g_lobby_blob_ver, p.text, 4);
            LobbyPacket a{}; a.magic = kLobbyMagic; a.type = LP_BLOBACK; a.seq = g_lobby_blob_id; a.blk6 = g_lobby_blob_have; a.arg[3] = kSyncTag;
            net_tx(reinterpret_cast<const char*>(&a), sizeof a);
        }
        return true;
    case LP_BLOBACK:
        if (g_ls_role != 1 || g_sync != 2) return false;
        if (p.seq == g_lobby_blob_id) g_lobby_blob_have |= p.blk6;
        if (g_lobby_blob_have == lobby_blob_full()) {
            auto* blk = state_block();
            LoadKeep k{}; if (blk) { std::memcpy(k.head, blk + 6, sizeof k.head); k.w158a = *reinterpret_cast<uint16_t*>(blk + 0x158A); }
            g_lobby_newgame = LobbyPacket{}; g_lobby_newgame.type = LP_LOADGO; g_lobby_newgame.seq = ++g_lobby_seq;
            g_lobby_newgame.proc = g_lobby_blob_id; g_lobby_newgame.blk158a = g_lobby_blob_hash; g_lobby_newgame.arg[3] = kSyncTag;
            std::memcpy(g_lobby_newgame.text, &k, sizeof k);
            // the epoch base: above every epoch either copy has used (ours, the peer's live packets and
            // STATUS, the epoch a rejoining guest reported), and the input delay as a check
            g_sync_base = (std::max({g_ls_epoch, g_peer_ls_epoch, g_peer_status.epoch, g_rj.peer_epoch}) / 1000 + 1) * 1000;
            g_lobby_newgame.blk6 = g_sync_base; g_lobby_newgame.pad_[0] = static_cast<uint8_t>(g_ls_delay);
            g_lobby_blob_sending = false; g_sync = 3; g_sync_tx = 0;
            logf("sync: the guest has the save; start sent (epochs from %u, delay %d)", g_sync_base, g_ls_delay);
        }
        return true;
    case LP_LOADGO:
        // our ACK was lost: answer again, also after our first epoch began (g_sync back to 0), or the
        // host would wait in g_sync 3 for good
        if (g_ls_role == 2 && p.seq == g_sync_go_seq) { sync_send(LP_ACK, "", p.seq); return true; }
        if (g_ls_role != 2 || g_sync != 1) return false;
        if (g_lobby_blob_id != p.proc || g_lobby_blob_have != lobby_blob_full()) return true;   // still receiving
        if (fnv(g_lobby_blob.data(), g_lobby_blob.size()) != p.blk158a) {
            g_sync = 0; g_sync_msg = "SAVE DATA DAMAGED IN TRANSFER"; g_lobby_blob_have = 0; g_lobby_blob_id = 0;
            sync_send(LP_SYNCNO, g_sync_msg.c_str());
            if (g_rj.flight) rejoin_fail(g_sync_msg);
            return true;
        }
        if (const char* why = ""; g_rj.flight && !rejoin_safe(false, &why)) {   // a rejoin: not in a game over, a scene, a load; the host resends LOADGO every 100 ms
            if (!g_rj.defer_ms) { g_rj.defer_ms = GetTickCount64(); logf("sync: restart deferred (%s)", why); }
            g_sync_msg = std::string("WAITING TO RESTART: ") + why;
            return true;
        }
        {
            if (p.pad_[0] >= 1 && p.pad_[0] <= 30 && g_ls_delay != p.pad_[0]) { logf("sync: input delay %d from the host (was %d)", p.pad_[0], g_ls_delay); g_ls_delay = p.pad_[0]; }
            LoadKeep k; std::memcpy(&k, p.text, sizeof k);
            if (!sync_restart(g_lobby_blob, g_lobby_blob_mode, g_lobby_blob_ver, k, true, p.blk6 >= 1000 ? p.blk6 : 1000)) {
                sync_send(LP_SYNCNO, g_sync_msg.c_str());
                g_sync = 0;
                if (g_rj.flight) rejoin_fail(g_sync_msg);
                return true;
            }
            g_rj.defer_ms = 0;
            g_sync_go_seq = p.seq;
            sync_send(LP_ACK, "", p.seq);
        }
        return true;
    case LP_ACK:
        if (g_ls_role != 1 || g_sync != 3) return false;
        if (p.seq != g_lobby_newgame.seq) return true;
        if (const char* why = ""; g_rj.flight && !rejoin_safe(true, &why)) {   // dropped: LOADGO goes on every 100 ms and the guest re-ACKs it by seq
            if (!g_rj.defer_ms) { g_rj.defer_ms = GetTickCount64(); logf("sync: restart deferred (%s)", why); }
            g_sync_msg = std::string("WAITING TO RESTART: ") + why;
            return true;
        }
        {
            // the body that was sent, not g_last_save: a load in between must not split the copies
            LoadKeep k; std::memcpy(&k, g_lobby_newgame.text, sizeof k);
            if (!sync_restart(g_lobby_blob, g_lobby_blob_mode, g_lobby_blob_ver, k, false, g_sync_base)) {
                logf("sync: the host could not restart: %s", g_sync_msg.c_str());
                if (g_rj.flight) rejoin_fail(g_sync_msg);
            } else g_rj.defer_ms = 0;
        }
        return true;
    }
    return false;
}
// Pad post hook, every frame while co-op is paused or a restart is in flight.
void sync_pump() {
    if (g_sock == INVALID_SOCKET) return;
    if (!g_ls_active && g_ls_off && g_ls_work) {   // nothing else reads the socket now (lockstep and pad-follow are off)
        char buf[2048];
        for (int i = 0; i < 64; ++i) {
            int n = recv(g_sock, buf, sizeof buf, 0);
            if (n <= 0) { if (n < 0) net_note_err("recv"); break; }
            lobby_handle(buf, n, nullptr);
        }
    }
    uint64_t now = GetTickCount64();
    if (g_ls_role == 2 && g_ls_off && g_sync == 0 && g_ls_work) {
        auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
        uint32_t held = at<uint32_t>(0x167D7B0 + 4);
        int k = (keys[0x77] ? 1 : 0) | ((held & 0x10C) == 0x10C ? 2 : 0);
        if (k & ~g_sync_prevkey) { g_sync = 1; g_sync_tx = 0; g_sync_msg = "ASKING THE HOST FOR ITS SAVE"; g_sync_hint = ""; logf("sync: asking the host for its save"); }
        g_sync_prevkey = k;
    }
    if (g_ls_role == 2 && g_ls_off && now - g_sync_tx > 300) {   // keep the host informed (its world check) and ask again
        g_sync_tx = now;
        ls_build_packet(0); ls_send();
        if (g_sync == 1) lobby_send(LP_SYNCREQ);
    }
    if (g_ls_role == 1 && g_ls_off && g_sync == 0 && now - g_sync_tx > 300) { g_sync_tx = now; sync_send(LP_REFUSED, g_ls_area, static_cast<int>(g_ls_epoch), g_ls_world); }
    if (g_ls_role == 1 && g_sync == 2 && now - g_lobby_blob_tx > 100) {
        g_lobby_blob_tx = now;
        for (int i = 0; i < lobby_blob_chunks(); ++i) if (!(g_lobby_blob_have & (1u << i))) lobby_send_blob_chunk(i);
    }
    if (g_ls_role == 1 && g_sync == 3 && now - g_sync_tx > 100) { g_sync_tx = now; lobby_send(LP_LOADGO); }
}
// ---- look pickers (the panel's P2 LOOK list, the guest's list in game) ---------------------------
// One list of the catalogue: group headers ("- SOLDIERS -", never selected), each followed by its
// looks; the panel's list starts with RANDOM. Up / down (d-pad or arrow keys) move one look (held:
// again after 400 ms, then every 70 ms; the ends wrap), L1 / R1 or PageUp / PageDown a page,
// confirm or Enter picks, cancel, Esc or Backspace go back. A look not yet seen right in game (no
// LF_TESTED) is drawn dimmer and marked (NEW). Buttons held when a list opens (the press that
// opened it) are ignored until released. Lines are drawn with chat_text (it skips a line when the
// game's text buffer lacks room).
struct PickLine { int8_t kind; int16_t look; };   // kind 0 header (look = its group), 1 RANDOM, 2 a look
struct LookPicker {
    bool open = false, fresh = false, ingame = false, with_random = true;
    bool p1 = false;             // the host's P1 LOOK (TEST) list: LF_P1 looks, index 0 shown as AREA DEFAULT, no (NEW) marks
    uint8_t mask = 0;            // only looks with all these flags (0: every look)
    int cur = 0, top = 0, window = 10;   // the cursor line, the first line shown, lines shown
    uint32_t block = 0;          // buttons held when it opened: ignored until released
    int rep_dir = 0; uint64_t rep_ms = 0;
};
LookPicker g_lp_panel, g_lp_game;
constexpr int kPanelPickRows = 10;   // the panel's list: y 126..270 (markers at 110 / 286), at or above the menu hint (330)
bool g_look_release = false;     // the in-game list closed: input neutral until what was pressed in it is let go
uint64_t g_look_closed_ms = 0;
uint16_t g_look_req_out = 0;     // this copy's pick (0x8000 | look index), taken into the next captured entry
bool g_look_inflight = false;    // the guest: a pick stamped into a captured entry whose tick has not run yet
int g_look_req = -1;             // the guest's pick read from tick T's input (both copies), applied at the next tick
uint64_t g_look_picks = 0, g_look_applied = 0, g_look_refused = 0;
bool look_blocks_input() { return g_session && (g_lp_game.open || g_look_release); }
std::vector<PickLine> look_lines(const LookPicker& p) {
    std::vector<PickLine> v;
    if (p.with_random) v.push_back({1, -1});
    for (int g = 0; g < LG_COUNT; ++g) {
        bool head = false;
        for (int i = 0; i < kLookCount; ++i) {
            if (kLooks[i].group != g || ((kLooks[i].flags & p.mask) != p.mask && !(p.p1 && i == 0))) continue;
            if (!head) { v.push_back({0, static_cast<int16_t>(g)}); head = true; }
            v.push_back({2, static_cast<int16_t>(i)});
        }
    }
    return v;
}
void picker_scroll(LookPicker& p, const std::vector<PickLine>& L) {
    int n = static_cast<int>(L.size()), c = p.cur;
    int want_top = c > 0 && L[c - 1].kind == 0 ? c - 1 : c;   // a group's first look shows its header too
    if (want_top < p.top) p.top = want_top;
    if (c >= p.top + p.window) p.top = c - p.window + 1;
    bool first = true;
    for (int k = 0; k < c; ++k) if (L[k].kind) first = false;
    if (first) p.top = 0;
    p.top = std::clamp(p.top, 0, std::max(0, n - p.window));
}
void picker_move(LookPicker& p, int d) {   // +-1: the next / previous look (wraps); more: a page (stops at the ends)
    auto L = look_lines(p);
    int n = static_cast<int>(L.size()), c = p.cur;
    if (n == 0) return;
    if (d == 1 || d == -1) {
        for (int k = 0; k < n; ++k) { c = (c + d + n) % n; if (L[c].kind) break; }
    } else {
        int step = d > 0 ? 1 : -1;
        c = std::clamp(c + d, 0, n - 1);
        while (c >= 0 && c < n && !L[c].kind) c += step;
        if (c < 0 || c >= n) { c = std::clamp(c, 0, n - 1); while (c >= 0 && c < n && !L[c].kind) c -= step; }
        if (c < 0 || c >= n) c = p.cur;
    }
    p.cur = c;
    picker_scroll(p, L);
}
void picker_open(LookPicker& p, int look /* -1 RANDOM */, int window) {
    auto L = look_lines(p);
    p.open = true; p.fresh = true; p.window = std::max(3, window); p.cur = -1; p.top = 0; p.rep_dir = 0;
    for (int k = 0; k < static_cast<int>(L.size()); ++k)
        if ((look < 0 && L[k].kind == 1) || (L[k].kind == 2 && L[k].look == look)) p.cur = k;
    if (p.cur < 0) for (int k = static_cast<int>(L.size()) - 1; k >= 0; --k) if (L[k].kind) p.cur = k;   // the first look
    if (p.cur < 0) { p.open = false; return; }
    picker_scroll(p, L);
}
PickLine picker_line(const LookPicker& p) {
    auto L = look_lines(p);
    return p.cur >= 0 && p.cur < static_cast<int>(L.size()) ? L[p.cur] : PickLine{0, 0};
}
std::string picker_label(const LookPicker& p) {   // the cursor's look: "random" or a catalogue label
    PickLine e = picker_line(p);
    return e.kind == 1 ? std::string("random") : e.kind == 2 ? std::string(kLooks[e.look].label) : std::string();
}
// One frame of a list's input: held / press = buttons held / newly pressed, kedge(vk) = a key went
// down. Returns 1 pick (the cursor's line), 2 back, 0 nothing.
template <class KeyEdge>
int picker_input(LookPicker& p, uint32_t held, uint32_t press, const int* keys, KeyEdge kedge, uint32_t confirm, uint32_t cancel, uint32_t more_back) {
    if (p.fresh) { p.fresh = false; p.block = held; p.rep_dir = 0; return 0; }   // the frame after it opened: what is held now is the opening press
    p.block &= held; press &= ~p.block;
    uint32_t live = held & ~p.block;
    uint64_t now = GetTickCount64();
    int dir = (live & 0x1000) || keys[0x26] ? -1 : (live & 0x4000) || keys[0x28] ? 1 : 0;
    if ((press & 0x1000) || kedge(0x26)) { picker_move(p, -1); p.rep_ms = now + 400; }   // a key mapped to the d-pad moves one line, not two
    else if ((press & 0x4000) || kedge(0x28)) { picker_move(p, 1); p.rep_ms = now + 400; }
    else if (dir && dir != p.rep_dir) p.rep_ms = now + 400;
    else if (dir && now >= p.rep_ms) { picker_move(p, dir); p.rep_ms = now + 70; }
    p.rep_dir = dir;
    if ((press & 0x04) || kedge(0x21)) picker_move(p, -p.window);
    if ((press & 0x08) || kedge(0x22)) picker_move(p, p.window);
    if ((press & confirm) || kedge(0x0D)) return 1;
    if ((press & (cancel | more_back)) || kedge(0x1B) || kedge(0x08)) return 2;
    return 0;
}
void chat_text(int x, int y, int r, int g, int b, int a, const char* s);
// y: the "..." line above; the lines from y + 16; "..." below at y + 16 + window * 16. chosen: the
// look in use (-1 RANDOM, -2 none), marked (NOW).
void picker_draw(const LookPicker& p, int x, int y, int chosen) {
    auto L = look_lines(p);
    int n = static_cast<int>(L.size());
    char line[64];
    if (p.top > 0) chat_text(x, y, 0x50, 0x50, 0x50, 0x80, "  ...");
    for (int k = p.top, row = 0; k < n && row < p.window; ++k, ++row) {
        int ly = y + 16 + row * 16;
        const PickLine& e = L[k];
        if (e.kind == 0) {
            std::snprintf(line, sizeof line, "  - %s -", kGroupName[e.look]);
            chat_text(x, ly, 0x50, 0x70, 0x70, 0x80, line);
            continue;
        }
        bool sel = k == p.cur, now = e.kind == 1 ? chosen == -1 : chosen == e.look;
        bool fresh = e.kind == 2 && !p.p1 && !(kLooks[e.look].flags & LF_TESTED);
        const char* nm = e.kind == 1 ? "RANDOM" : p.p1 && e.look == 0 ? "AREA DEFAULT" : kLooks[e.look].name;
        std::snprintf(line, sizeof line, "%s %s%s%s", sel ? ">" : " ", nm, fresh ? " (NEW)" : "", now ? "  (NOW)" : "");
        chat_text(x, ly, sel ? 0x80 : fresh ? 0x48 : 0x60, sel ? 0x80 : fresh ? 0x50 : 0x70, sel ? 0x40 : fresh ? 0x48 : 0x60, 0x80, line);
    }
    if (p.top + p.window < n) chat_text(x, y + 16 + p.window * 16, 0x50, 0x50, 0x50, 0x80, "  ...");
}
// The panel's pick (the list, the row's left / right, the bridge's lobby.pickLook): "random" or a label.
void panel_look_pick(const std::string& lab) {
    g_p2_random = lab == "random";
    if (!g_p2_random) { g_p2_model_label = lab; g_p2_model.clear(); }
    logf("lobby: P2 look -> %s", g_p2_random ? "RANDOM" : model_display_name(g_p2_model_label));
}
// The host's P1 LOOK (TEST) pick ("" = the area's model, else an LF_P1 label): this copy's own choice,
// remembered in the lobby file (p1look), sent to the guest in WELCOME (p1modellabel); also solo.
// Applied when P1 is built next (a new area, CONTINUE, a load): P1 is never rebuilt for it.
const char* p1_look_name(const std::string& lab) { return lab.empty() ? "AREA DEFAULT" : model_display_name(lab); }
void panel_p1_look_pick(const std::string& lab) {
    if (!lab.empty() && !look_flag(lab, LF_P1)) return;
    g_p1_model_label = g_p1_own_label = lab;
    g_pref_p1look = lab.empty() ? "area" : lab;
    logf("lobby: P1 look (test) -> %s", p1_look_name(lab));
    lobby_prefs_save(0);
}

// Panel input (in the pad post hook, before the game's own use of the pads).
char chat_char(int vk, bool shift);
extern const uint32_t kKbStateBits;
void lobby_input() {
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    auto edge = [&](int vk) { return keys[vk] && !g_lobby_prevkey[vk]; };
    unsigned char* dp = g_base + 0x167D7B0;
    uint32_t press = *reinterpret_cast<uint32_t*>(dp + 8);
    bool toggle = edge(0x77) || ((press & 0x100) && !g_lobby_open && main_menu_idle());
    if (g_lobby_open && !g_name_edit && ((press & 0x100) || edge(0x77))) toggle = true;
    if (toggle && (g_lobby_open || main_menu_idle()) && !g_ls_active) { g_lobby_open = !g_lobby_open; g_lobby_suppress = true; press = 0; }
    if (g_lobby_open && g_name_edit) {
        // typing the NAME: keys only (keyboard-mapped pad buttons must not move rows or start a game);
        // Enter keeps it, Esc puts the old one back, F8 keeps it and closes the panel
        bool shift = keys[0x10] || keys[0xA0] || keys[0xA1];
        uint64_t now = GetTickCount64();
        auto nedge = [&](int vk) { return keys[vk] && !g_name_prevkey[vk]; };
        for (int vk = 0x20; vk < 0x100; ++vk) {
            if (!nedge(vk) || vk == 0x0D || vk == 0x1B || vk == 0x77) continue;
            if (vk == 0x20 && g_my_name.empty()) continue;
            char c = chat_char(vk, shift);
            if (c == ' ' ? (g_my_name.empty() || g_my_name.back() == ' ') : name_clean(std::string(1, c)).empty()) continue;   // the name's characters only
            if (g_my_name.size() < kNameMax) g_my_name += c;
        }
        if (nedge(0x08)) { if (!g_my_name.empty()) g_my_name.pop_back(); g_name_bs_ms = now + 400; }
        else if (keys[0x08] && now >= g_name_bs_ms) { if (!g_my_name.empty()) g_my_name.pop_back(); g_name_bs_ms = now + 60; }
        bool done = nedge(0x0D) || nedge(0x77), undo = nedge(0x1B);
        if (done || undo) {
            if (undo) g_my_name = g_name_backup;
            g_my_name = name_clean(g_my_name);
            g_name_edit = false;
            logf("lobby: name %s'%s'", undo ? "kept as " : "set to ", g_my_name.c_str());
            if (!undo) lobby_prefs_save(0);
            if (nedge(0x77)) g_lobby_open = false;
        }
        auto* kb = reinterpret_cast<uint32_t*>(g_base + 0x167D8B0);
        g_name_kb &= *kb | 0x3u;   // a held bit (4) that dropped stays dropped, as in chat_input
        *kb = (*kb & ~kKbStateBits) | g_name_kb;   // typed keys must not flip the keyboard state toggles
        press = 0; g_lobby_suppress = true;
    } else if (g_lobby_open) {
        uint32_t confirm = reinterpret_cast<uint32_t (*)()>(g_base + 0xCCB0)(), cancel = reinterpret_cast<uint32_t (*)()>(g_base + 0xCC90)();
        // the P2 LOOK list (guest, before joining): confirm / Enter on the row opens it; while open it
        // takes the frame's input (nothing below sees it: rows, HOST / JOIN, closing the panel)
        bool listed = false;
        // (HOST mode: the same row is P1 LOOK (TEST), the list of LF_P1 looks with AREA DEFAULT first)
        if (g_lp_panel.open && !(g_lobby_state == 0 && g_lobby_mode == (g_lp_panel.p1 ? 0 : 1))) g_lp_panel.open = false;
        if (g_lp_panel.open) {
            int act = picker_input(g_lp_panel, *reinterpret_cast<uint32_t*>(dp + 4), press, keys, edge, confirm, cancel, 0);
            if (act == 1) { if (g_lp_panel.p1) panel_p1_look_pick(picker_label(g_lp_panel)); else panel_look_pick(picker_label(g_lp_panel)); g_lp_panel.open = false; }
            else if (act == 2) g_lp_panel.open = false;
            press = 0; listed = true;
        } else if (g_lobby_state == 0 && g_lobby_row == ROW_LOOK && ((press & confirm) || edge(0x0D))) {
            g_lp_panel.ingame = false; g_lp_panel.p1 = g_lobby_mode == 0;
            g_lp_panel.with_random = !g_lp_panel.p1; g_lp_panel.mask = static_cast<uint8_t>(g_lp_panel.p1 ? LF_P1 : 0);
            if (g_lp_panel.p1) picker_open(g_lp_panel, std::max(0, look_find(g_p1_model_label)), kPanelPickRows);
            else picker_open(g_lp_panel, g_p2_random ? -1 : std::max(0, look_find(g_p2_model_label)), kPanelPickRows);
            press = 0; listed = true;
        }
        int rows = ROW_COUNT;   // MODE, NAME, IP, PORT, P2 LOOK, HOST/JOIN (or LEAVE)
        if (press & 0x1000) g_lobby_row = (g_lobby_row + rows - 1) % rows;
        if (press & 0x4000) g_lobby_row = (g_lobby_row + 1) % rows;
        bool editable = g_lobby_state == 0;
        if (editable && g_lobby_row == ROW_NAME && edge(0x0D)) {   // the Enter key only: the edit ends by keys (Steam Deck: Steam + X)
            g_name_edit = true; g_name_backup = g_my_name; g_name_bs_ms = 0;
            g_name_kb = *reinterpret_cast<uint32_t*>(g_base + 0x167D8B0) & kKbStateBits;
            for (int vk = 0; vk < 0x100; ++vk) g_name_prevkey[vk] = keys[vk];   // the Enter that opened it is not typed
            press = 0;
        }
        if (editable && g_lobby_row == ROW_MODE && (press & 0xA000)) {
            g_lobby_mode ^= 1;
            // a host adopted its guest's look from HELLO: joining starts again from this copy's own remembered pick
            extern std::string g_pref_p2look;
            if (g_lobby_mode == 1 && !g_pref_p2look.empty()) {
                g_p2_random = g_pref_p2look == "random";
                if (!g_p2_random) { g_p2_model_label = g_pref_p2look == "p1" ? "" : g_pref_p2look; g_p2_model.clear(); }
            }
            if (g_lobby_mode == 0) g_p1_model_label = g_p1_own_label;   // a guest adopted its host's P1 look: hosting uses this copy's own
        }
        // P2 LOOK: the guest picks its model before joining (sent in HELLO, the host adopts it); left /
        // right step through the catalogue, then RANDOM (the list above is the main way)
        if (editable && g_lobby_row == ROW_LOOK && g_lobby_mode == 1 && (press & 0xA000)) {
            int n = kLookCount + 1, cur = g_p2_random ? kLookCount : std::max(0, look_find(g_p2_model_label));
            cur = (cur + ((press & 0x2000) ? 1 : n - 1)) % n;
            panel_look_pick(cur == kLookCount ? std::string("random") : std::string(kLooks[cur].label));
        }
        // P1 LOOK (TEST), HOST mode: left / right step through AREA DEFAULT and the LF_P1 looks
        if (editable && g_lobby_row == ROW_LOOK && g_lobby_mode == 0 && (press & 0xA000)) {
            int cur = std::max(0, look_find(g_p1_model_label)), step = (press & 0x2000) ? 1 : kLookCount - 1;
            do cur = (cur + step) % kLookCount; while (cur != 0 && !(kLooks[cur].flags & LF_P1));
            panel_p1_look_pick(kLooks[cur].label);
        }
        std::string* field = g_lobby_row == ROW_IP ? &g_lobby_ip : g_lobby_row == ROW_PORT ? &g_lobby_port : nullptr;
        if (editable && field) {
            for (int vk = 0x30; vk <= 0x39; ++vk) if (edge(vk) && field->size() < 15) *field += static_cast<char>(vk);
            for (int vk = 0x60; vk <= 0x69; ++vk) if (edge(vk) && field->size() < 15) *field += static_cast<char>('0' + vk - 0x60);
            if (field == &g_lobby_ip && (edge(0xBE) || edge(0x6E)) && field->size() < 15) *field += '.';
            if (edge(0x08) && !field->empty()) field->pop_back();
        }
        bool go = (press & confirm) || edge(0x0D);
        bool back = (press & cancel) || edge(0x1B);
        if (g_name_edit || listed) go = back = false;   // the press that began the edit; the look list's keys
        if (go && g_lobby_row == ROW_GO) {
            if (g_lobby_state == 0) lobby_start(g_lobby_mode == 0);
            else if (g_lobby_state <= 3) lobby_leave("LEFT THE SESSION");
        }
        if (back) { if (g_lobby_state == 0 || g_lobby_state == 3) g_lobby_open = false; else lobby_leave("CANCELLED"); }
    }
    for (int vk = 0; vk < 0x200; ++vk) g_lobby_prevkey[vk] = keys[vk];
    if (g_name_edit) for (int vk = 0; vk < 0x100; ++vk) g_name_prevkey[vk] = keys[vk];
    if (!g_lobby_open && g_name_edit) { g_name_edit = false; g_my_name = name_clean(g_my_name); lobby_prefs_save(0); }   // closed while typing: keep it
    if (!g_lobby_open) g_lp_panel.open = false;   // F8 / Select closes the list with the panel
    // the menu must not see the panel's input (nor the press that closed it, until released)
    if (g_lobby_open || g_lobby_suppress) {
        for (unsigned char* pd : {dp, g_base + 0x167D710}) std::memset(pd + 4, 0, 12);
        if (!g_lobby_open && *reinterpret_cast<uint32_t*>(dp + 4) == 0) g_lobby_suppress = false;
    }
    if (!g_lobby_open && (*reinterpret_cast<uint32_t*>(dp + 4) == 0)) g_lobby_suppress = false;
}
void lobby_tick() {   // pad post hook, every frame
    // Saving comes back on the title (every load and new game starts there; a game over's CONTINUE
    // does not, and stays in the host's world).
    if (g_nosave && main_menu_idle()) { g_nosave = false; logf("save: saving is on again (the title)"); }
    if (g_ls_active) { if (g_lobby_state) { g_lobby_state = 0; g_lobby_msg = ""; } g_lobby_open = false; g_lp_panel.open = false; return; }
    lobby_pump();
    lobby_apply_newgame();
    lobby_apply_load();
    lobby_input();
}
void lobby_text(int x, int y, int r, int g, int b, const char* s) {
    reinterpret_cast<void (*)(int, int, int, int)>(g_base + 0x77970)(1, x, y, 0);   // flags & 3: 0 left, 1 right, 2 centred
    reinterpret_cast<void (*)(int, int, int, int, int)>(g_base + 0x77940)(1, r, g, b, 0x80);
    reinterpret_cast<void (*)(const char*, ...)>(g_base + 0x777A0)("%s", s);
}
uint64_t g_lobby_draws = 0;
// In a session, while the other player's weapon or item menu is open (the game pauses the world for
// both, the menu is drawn only on its owner's screen: menuscreens), this screen says so. The menu
// must have been open for 10 updates (a quick tap of R2 / L2 to switch does not flash the notice).
// Owner 0 is P1 (the host), 1 is P2 (the guest); this copy's own player is P1 on the host.
extern int g_menu_open_n[2], g_menu_open_owner[2]; extern uint64_t g_menu_seen_frame[2];
const char* exit_notice_text();
const char* menu_notice_text() {
    if (!g_session || !g_ls_active) return nullptr;
    if (const char* e = exit_notice_text()) return e;
    int L = g_ls_role == 2 ? 1 : 0;
    static char b[48];
    for (int k = 0; k < 2; ++k) {
        if (g_frames - g_menu_seen_frame[k] > 2 || g_menu_open_n[k] < 10 || g_menu_open_owner[k] == L) continue;
        std::snprintf(b, sizeof b, k == 0 ? "PLAYER %d IS CHOOSING A WEAPON" : "PLAYER %d IS IN THE ITEM MENU", g_menu_open_owner[k] + 1);
        return b;
    }
    return nullptr;
}
extern std::string g_end_msg, g_end_msg2; extern uint64_t g_end_until, g_session_ends;
bool chat_draw_wanted(uint64_t now); void chat_draw(uint64_t now); void look_draw();
bool rejoin_text(uint64_t now, const char** l1, const char** l2);
void lobby_draw() {
    uint64_t now = GetTickCount64();
    bool ingame = !main_menu_idle() && (g_ls_work || at<unsigned char*>(kPlayerWorkRva));
    bool syncmsg = (g_ls_off || g_sync) && !g_sync_msg.empty() && g_ls_work;
    // (after a session ended g_ls_work is no longer kept: the player work counts then)
    bool toastmsg = !syncmsg && (g_ls_work || (g_session_ends && ingame)) && now < g_toast_until;
    bool endmsg = ingame && now < g_end_until && !g_end_msg.empty();   // the session-end message (session_end), 8 s
    const char* menumsg = menu_notice_text();
    bool hint = !g_lobby_open && main_menu_idle() && !g_ls_active;
    bool status = !g_lobby_open && g_lobby_state != 0 && !g_ls_work && main_menu_idle();
    bool chatmsg = ingame && !g_lobby_open && chat_draw_wanted(now);   // chat lines / the chat box (sessions)
    const char *rj1 = nullptr, *rj2 = nullptr;   // rejoin after a drop: "host is back", the request / prompt lines (out of a session)
    bool rjmsg = ingame && !g_lobby_open && !g_session && rejoin_text(now, &rj1, &rj2);
    bool lookmsg = ingame && !g_lobby_open && g_lp_game.open;   // the guest's look list (sessions)
    // Desync status (both screens): the fingerprints differ since g_ls_desync; "back in sync" once
    // 120 ticks in a row match again (shown 4 s). Display only.
    static bool desync_was = false; static uint64_t insync_until = 0;
    bool desync_on = g_session && g_ls_active && g_ls_desync >= 0 && g_ls_match_run < 120;
    if (desync_was && !desync_on && g_session && g_ls_active && g_ls_desync >= 0) insync_until = now + 4000;
    desync_was = desync_on;
    bool desyncmsg = ingame && !g_lobby_open && (desync_on || now < insync_until);
    if (!g_lobby_open && !hint && !status && !syncmsg && !toastmsg && !endmsg && !menumsg && !chatmsg && !rjmsg && !lookmsg && !desyncmsg) return;
    if (at<uint64_t>(0x1541068) != reinterpret_cast<uint64_t>(g_base + 0x769C0) || !at<uint64_t>(0x15410C8)) return;
    // text buffer: 0x15411B0..0x15491B0 (0x8000 bytes), [0x1541140] is its end (set at 0x76FB0),
    // [0x15410D8] the write cursor ([0x15410C8] is the font-descriptor table, 0x77B77)
    auto cur = at<uint64_t>(0x15410D8), lo = reinterpret_cast<uint64_t>(g_base + 0x15411B0), hi = at<uint64_t>(0x1541140);
    if (cur < lo || cur + 0x1000 > hi) return;
    float inset = at<float>(0x15410EC); unsigned char slots[0x30]; std::memcpy(slots, g_base + 0x15410F0, sizeof slots);
    reinterpret_cast<void (*)(float)>(g_base + 0x77840)(0.0f);
    ++g_lobby_draws;
    if (chatmsg) chat_draw(now);
    if (lookmsg) look_draw();
    if (desyncmsg) {   // y 186: the rejoin lines use it only outside a session
        char b[64];
        if (desync_on) std::snprintf(b, sizeof b, "OUT OF SYNC SINCE TICK %lld (%llu TICKS DIFFER)", static_cast<long long>(g_ls_desync), static_cast<unsigned long long>(g_ls_mismatches));
        else std::snprintf(b, sizeof b, "BACK IN SYNC");
        lobby_text(20, 186, desync_on ? 0x80 : 0x60, desync_on ? 0x50 : 0x80, desync_on ? 0x40 : 0x60, b);
    }
    if (endmsg || menumsg || toastmsg || syncmsg || rjmsg) {   // in game: each kind on its own line
        if (rjmsg) {   // above the end message, so both can show
            if (rj1) lobby_text(20, 170, 0x60, 0x80, 0x60, rj1);
            if (rj2) lobby_text(20, 186, 0x70, 0x80, 0x70, rj2);
        }
        if (endmsg) {
            lobby_text(20, 202, 0x80, 0x60, 0x40, g_end_msg.c_str());
            if (!g_end_msg2.empty()) lobby_text(20, 218, 0x80, 0x70, 0x50, g_end_msg2.c_str());
        }
        if (menumsg) lobby_text(20, 234, 0x70, 0x80, 0x80, menumsg);
        if (toastmsg) {
            lobby_text(20, 250, 0x80, 0x80, 0x60, g_toast.c_str());
        } else if (syncmsg) {
            lobby_text(20, 250, 0x80, 0x70, 0x40, g_sync_msg.c_str());
            if (!g_sync_hint.empty()) lobby_text(20, 266, 0x70, 0x80, 0x70, g_sync_hint.c_str());
        }
    } else if (g_lobby_open && g_lp_panel.open) {   // the P2 LOOK list in place of the rows
        int x = 300;
        lobby_text(x, 70, 0x80, 0x80, 0x80, "CO-OP");
        chat_text(x, 94, 0x80, 0x80, 0x40, 0x80, g_lp_panel.p1 ? "P1 LOOK (TEST)" : "P2 LOOK");
        picker_draw(g_lp_panel, x, 110, g_lp_panel.p1 ? std::max(0, look_find(g_p1_model_label)) : g_p2_random ? -1 : look_find(g_p2_model_label));
        chat_text(x, 302, 0x50, 0x50, 0x50, 0x80, "CONFIRM: PICK   CANCEL: BACK");
        chat_text(x, 318, 0x50, 0x50, 0x50, 0x80, "L1/R1: PAGE   F8 / SELECT: CLOSE");
    } else if (g_lobby_open) {
        int x = 300, y = 70;   // the empty right half of the main menu (screen x ~ 2.15 * x + 47 at 1280 wide)
        lobby_text(x, y, 0x80, 0x80, 0x80, "CO-OP"); y += 24;
        static const char* states[] = {"OFF", "HOSTING", "JOINING", "CONNECTED", "STARTING"};
        char line[96];
        auto row = [&](int i, const char* text) {
            bool sel = g_lobby_row == i;
            lobby_text(x, y, sel ? 0x80 : 0x50, sel ? 0x80 : 0x60, sel ? 0x40 : 0x50, text); y += 16;
        };
        auto sel = [&](int r) { return g_lobby_row == r ? ">" : " "; };
        std::snprintf(line, sizeof line, "%s MODE: %s", sel(ROW_MODE), g_lobby_mode == 0 ? "HOST" : "JOIN"); row(ROW_MODE, line);
        std::snprintf(line, sizeof line, "%s NAME: %s%s", sel(ROW_NAME), g_my_name.empty() && !g_name_edit ? "-" : g_my_name.c_str(), g_name_edit ? "_" : (g_lobby_row == ROW_NAME && g_lobby_state == 0 ? "  (ENTER)" : "")); row(ROW_NAME, line);
        std::snprintf(line, sizeof line, "%s IP:   %s%s", sel(ROW_IP), g_lobby_mode == 0 ? "(any)" : g_lobby_ip.c_str(), g_lobby_row == ROW_IP && g_lobby_state == 0 ? "_" : ""); row(ROW_IP, line);
        std::snprintf(line, sizeof line, "%s PORT: %s%s", sel(ROW_PORT), g_lobby_port.c_str(), g_lobby_row == ROW_PORT && g_lobby_state == 0 ? "_" : ""); row(ROW_PORT, line);
        if (g_lobby_mode == 1 || g_lobby_state == 3 || g_lobby_state == 4)
            std::snprintf(line, sizeof line, "%s P2 LOOK: %s%s%s", sel(ROW_LOOK), g_p2_random && g_lobby_state != 3 && g_lobby_state != 4 ? "RANDOM" : g_p2_random && g_lobby_mode == 1 ? "RANDOM: " : "",
                          g_p2_random && g_lobby_state != 3 && g_lobby_state != 4 ? "" : model_display_name(g_p2_model_label), g_lobby_row == ROW_LOOK && g_lobby_state == 0 && g_lobby_mode == 1 ? "  <>" : "");
        else   // HOST mode: the row is P1's look (experimental); P2's look shows under the status once connected
            std::snprintf(line, sizeof line, "%s P1 LOOK (TEST): %s%s", sel(ROW_LOOK), p1_look_name(g_p1_model_label), g_lobby_row == ROW_LOOK && g_lobby_state == 0 ? "  <>" : "");
        if (g_lobby_mode == 0 && (g_lobby_state == 3 || g_lobby_state == 4))
            std::snprintf(line, sizeof line, "%s P1 LOOK (TEST): %s", sel(ROW_LOOK), p1_look_name(g_p1_model_label));
        row(ROW_LOOK, line);
        std::snprintf(line, sizeof line, "%s %s", sel(ROW_GO), g_lobby_state == 0 ? (g_lobby_mode == 0 ? "HOST GAME" : "JOIN GAME") : "LEAVE"); row(ROW_GO, line);
        y += 8;
        std::snprintf(line, sizeof line, "STATUS: %s", states[g_lobby_state]); lobby_text(x, y, 0x60, 0x80, 0x60, line); y += 16;
        if (!g_lobby_msg.empty()) { lobby_text(x, y, 0x80, 0x70, 0x40, g_lobby_msg.c_str()); y += 16; }
        if (g_lobby_state == 3 || g_lobby_state == 4) {   // the other side's look: P2's on the host, P1's (test) on the guest when set
            if (g_lobby_mode == 0) { std::snprintf(line, sizeof line, "P2 LOOK: %s", model_display_name(g_p2_model_label)); lobby_text(x, y, 0x60, 0x70, 0x70, line); y += 16; }
            else if (!g_p1_model_label.empty()) { std::snprintf(line, sizeof line, "P1 LOOK (TEST): %s", p1_look_name(g_p1_model_label)); lobby_text(x, y, 0x60, 0x70, 0x70, line); y += 16; }
        }
        if (g_lobby_state >= 3 && !g_rtt.empty()) {
            std::snprintf(line, sizeof line, "PING %d MS  INPUT DELAY P1 %d P2 %d%s", rtt_pct(50), host_delay(), g_ls_role == 1 ? std::max(1, auto_delay()) : guest_delay(), g_delay_explicit ? " (SET)" : g_ls_role == 1 ? " (AUTO)" : "");
            lobby_text(x, y, 0x60, 0x80, 0x60, line); y += 16;
        }
        lobby_text(x, y + 8, 0x50, 0x50, 0x50, g_lobby_row == ROW_LOOK && g_lobby_state == 0 ? "UP/DOWN: ROW   CONFIRM: LIST" : "UP/DOWN: ROW   LEFT/RIGHT: CHANGE");
        lobby_text(x, y + 24, 0x50, 0x50, 0x50, g_name_edit ? "TYPE THE NAME   ENTER: OK   ESC: UNDO" : "KEYBOARD: DIGITS . BACKSPACE");
        lobby_text(x, y + 40, 0x50, 0x50, 0x50, "F8 / SELECT: CLOSE");
    } else if (status) {
        lobby_text(300, 330, 0x60, 0x80, 0x60, (std::string("CO-OP: ") + g_lobby_msg).c_str());
    } else if (hint) {   // (chat alone reaches here too)
        lobby_text(300, 330, 0x50, 0x50, 0x50, "F8 / SELECT: CO-OP");
    }
    at<float>(0x15410EC) = inset; std::memcpy(g_base + 0x15410F0, slots, sizeof slots);
}

// ---- chat between the players (lobby sessions) ----------------------------------------------------
// Text chat and quick chat, in lobby sessions only (g_session; config-mode lockstep has none).
// Messages are lobby packets: LP_CHAT (seq = the sender's message number, proc = session nonce,
// blk6 = the sender's player 1 / 2, arg[0] = kind 0 typed / 1 preset, arg[1] = preset index,
// blk158a = the preset's sound slot, text), acknowledged with LP_CHATACK and resent every 200 ms
// until acknowledged or the session ends (g_to_silence); the receiver drops repeats by number. They
// change nothing but the mod's own state and the 2D text drawn in the render pass (lobby_draw, not
// on held frames), so they cannot make the copies differ. Each message shows on both screens, the
// sender's at once: the last 4 lines in the top-left corner under the life bar, "P1:" (host) /
// "P2:" (guest), 8 s each, fading over the last 2 s. The log is per session (chat_reset).
// Free text: the chat key (chat_pick_key: T unless the game binds it, config "chatkey") opens a box
// while lockstep runs. Typed: A-Z, 0-9, space and . , ! ? ' - : / + ( ) (shown in uppercase: the
// 2D font has cells for 0x20..0x7F (0x77AF0: (c - 0x20) in a 32-wide grid, widths from a table) and
// the mod has only ever drawn uppercase); at most kChatMax. Backspace deletes, Enter sends, Esc
// cancels. Typing is read every frame (chat_type, from session_tick too, so held frames lose no
// letters). While the box is open, and after it closes until no key is held (10 s at most), this
// copy's input is made neutral where lockstep captures it (chat_filter_input, from ls_pads), so
// both copies run the same neutral input for this player and no game memory is changed on one
// copy only. Buttons already held when the box opens stay held until the player lets go
// (g_chat_hold), so opening it makes no release edge (a held Square would fire, a held R2 equip).
// The keyboard reaches the game only through that input: every read of the key array 0x167D8D0 is
// in the pad code 0x0AD000..0x0AEA00 (the keyboard handler 0x0AE160 builds a pad report from the
// bindings 0x949800 and a few fixed keys), and the PC action table (0xAB850, 0x167D448) reads the
// mouse object 0x167D3D0, not keys. The handler also keeps state between frames in 0x167D8B0:
// toggles (bit 1: 0x0AE419, action 0xE; bit 0: 0x0AE6AB, action 0x15) and a held bit (bit 4:
// 0x0AE72A, read outside the pad code by 0xAD1B0 from 0x522250); chat_input puts bits 0, 1, 4 back
// as they were at open while the box is open or releasing, so typed keys leave none of them
// changed. This is the local handler's state before capture, so both copies still see the same
// input. Outside lockstep (cutscenes) nothing is captured, so the box cannot open there; a gap
// between epochs (a load) keeps it open, and it closes (keeping the draft, with a toast) only when
// co-op stops for this session.
// Quick chat (controllers): hold the modifier (R3, 0x400; config "chatmod") and press a d-pad
// direction: up FOLLOW ME, right OK, down WAIT, left HELP (config "chatpreset"). While the
// modifier is held, it and the d-pad bits are removed from the captured input, and a direction
// the d-pad made is reset (the parser 0x0AC520 takes the direction from the d-pad bits when any is
// set, else from the left stick with +0x12 bit 4), so while a d-pad direction is held the player
// stands (the parser ignores the stick then); stick walking without the d-pad is unchanged. D-pad
// bits held under the modifier stay removed until they are released (g_qc_latch), even when the
// modifier is let go first. A preset fires on a d-pad press, not a stick push, at most every
// 600 ms; a d-pad press one tick before the modifier also counts (that one tick has already gone
// into lockstep).
// Preset sounds (slot per preset, empty for now): the slot travels with the message (blk158a); the
// playing itself is not implemented. To play one on both copies on the same tick safely, the sender
// must not play it when the packet arrives (each copy would start it at its own wall time, and a
// started sound changes the sound status the game reads: 0x05D740 sets bits, channel states
// 0x6464B0). Instead the preset index would go into the lockstep input itself (a spare byte of
// the captured entry, e.g. a pressure byte the modifier owns), so both copies see it at the same
// tick T, and ls_pre_tick would call the game's sound start (GM_SeSet in MGSHDFix's map; its
// address in this exe is not checked) with the slot's id at that point of the tick on both copies,
// with sound sync on (the host's sample then includes it, the mirrored start bits match). Only short
// one-shot effect ids are safe (no streams: 0x7DEF0 / the stream actor wait on those).
constexpr size_t kChatMax = 40;      // fits LobbyPacket::text and one line at x 20 (the mod's in-game lines reach ~60 characters)
constexpr int kChatLines = 4, kChatX = 20, kChatY = 60;   // top-left under the life bar: lines y 60..108, the box at 124, above the notices (202..266)
constexpr uint64_t kChatShowMs = 8000, kChatFadeMs = 2000;
constexpr uint32_t kNoSound = 0xFFFFFFFFu;
struct ChatLine { int who; std::string text; uint64_t at; int kind, preset; uint32_t sound; };
std::vector<ChatLine> g_chat_log;     // the newest 16 (the screen shows the last kChatLines)
struct ChatPreset { const char* dir; std::string text; uint32_t sound; };
// default sounds (resident effects, every area): codec ring, menu confirm, codec close, the "!" stinger
ChatPreset g_chat_presets[4] = {{"up", "FOLLOW ME", 0x58}, {"right", "OK", 0xFA}, {"down", "WAIT", 0x5A}, {"left", "HELP", 0x53}};
// Sounds in a session (quick-chat presets, "/sound ID", bridge snd.play): the request rides in the
// sender's own lockstep input entry, bytes 2..3 (0x8000 | id; ls_apply copies only bytes 0..1 of that
// word into the pad), so both copies see it in the same tick's input and start the effect at the same
// point of that tick (ls_pads, after the agreed sound state is in place): 0x6FAF0(pan 0x20, volume
// 0x3F, id), the game's flat (non-positional) effect start; ids 0x001..0x0FF are the resident
// effects (every area), 0x100.. the area's own bank (silent on both copies where it has none).
uint16_t g_snd_req = 0;          // this copy's next request (0 none), taken into the next captured entry
uint64_t g_snd_played = 0; uint32_t g_snd_last = 0;
struct ChatOut { LobbyPacket p; uint64_t first, last; };
std::vector<ChatOut> g_chat_out;      // sent, not yet acknowledged
std::vector<int32_t> g_chat_seen;     // the peer's latest message numbers (repeats are dropped)
int32_t g_chat_tx_seq = 0;
uint64_t g_chat_tx = 0, g_chat_rx = 0, g_chat_acked = 0, g_chat_resends = 0, g_chat_lost = 0, g_chat_dups = 0;
uint64_t g_chat_neutral_ticks = 0, g_chat_strip_ticks = 0, g_chat_quick = 0;
int g_chat_key_cfg = 0, g_chat_key = 0;   // config "chatkey VK" (0 = pick); the key in use
bool g_chat_key_picked = false;           // chat_pick_key ran this session (g_chat_key may still be 0: none free)
uint32_t g_chat_mod = 0x400;              // config "chatmod MASK": the quick-chat modifier (R3); 0 = no quick chat
std::string g_chat_key_note;
bool g_chat_open = false, g_chat_release = false;
std::string g_chat_draft;
uint64_t g_chat_closed_ms = 0, g_chat_bs_ms = 0, g_qc_last = 0;
uint32_t g_qc_prev = 0, g_qc_prev2 = 0;   // the raw captured button word one / two ticks ago
uint32_t g_qc_latch = 0;                  // d-pad bits held under the modifier: removed until released
uint32_t g_qc_out = 0;                    // the button word last put into lockstep (after the filter)
uint32_t g_chat_hold = 0;                 // buttons held when the box opened: kept until released
uint32_t g_chat_kbtoggle = 0;             // 0x167D8B0 bits 0, 1, 4 when the box opened (restored while open)
extern const uint32_t kKbStateBits = 0x13;
int g_chat_prevkey[0x100];                // key array as chat_type last saw it (typing edges)
int g_chat_prevpad[0x100];                // key array as chat_input last saw it (the open key)

// Config lines: "chatkey 0x54" (a virtual-key code), "chatmod 400" (hex button mask, 0 = off),
// "chatpreset <up|right|down|left> <sound id or -> <TEXT>": the preset's text and its sound slot
// (MGS2's own sound id, e.g. 0x1F; "-" = none; not played yet, see above).
bool chat_config_line(const char* line) {
    char a[32] = {}, snd[32] = {}; int n = 0; unsigned m = 0;
    if (std::sscanf(line, "chatkey %31s", a) == 1) { g_chat_key_cfg = static_cast<int>(std::strtol(a, nullptr, 0)) & 0xFF; return true; }
    if (std::sscanf(line, "chatmod %x", &m) == 1) { g_chat_mod = m & 0xFFFF; return true; }
    if (std::sscanf(line, "chatpreset %31s %31s %n", a, snd, &n) == 2 && n > 0) {
        for (auto& pr : g_chat_presets) {
            if (_stricmp(pr.dir, a) != 0) continue;
            std::string t;
            for (const char* c = line + n; *c && *c != '\r' && *c != '\n'; ++c) t += *c;
            while (!t.empty() && t.back() == ' ') t.pop_back();
            extern std::string chat_clean(const std::string&);
            t = chat_clean(t);
            if (!t.empty()) pr.text = t;
            pr.sound = std::strcmp(snd, "-") == 0 ? kNoSound : static_cast<uint32_t>(std::strtoul(snd, nullptr, 0));
        }
        return true;
    }
    return false;
}
// Allowed characters, uppercase, at most kChatMax.
std::string chat_clean(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr(" .,!?'-:/+()", c)) out += c;
        if (out.size() >= kChatMax) break;
    }
    size_t b = out.find_first_not_of(' ');
    return b == std::string::npos ? std::string() : out.substr(b);
}
// A typed key (virtual-key code, US layout) -> a character, 0 = none.
char chat_char(int vk, bool shift) {
    if (vk >= 0x41 && vk <= 0x5A) return static_cast<char>(vk);
    if (vk >= 0x30 && vk <= 0x39) {
        if (!shift) return static_cast<char>(vk);
        return vk == 0x31 ? '!' : vk == 0x39 ? '(' : vk == 0x30 ? ')' : 0;
    }
    if (vk >= 0x60 && vk <= 0x69) return static_cast<char>('0' + vk - 0x60);
    switch (vk) {
    case 0x20: return ' ';
    case 0xBE: case 0x6E: return '.';
    case 0xBC: return ',';
    case 0xBD: case 0x6D: return '-';
    case 0xBF: return shift ? '?' : '/';
    case 0x6F: return '/';
    case 0xDE: return shift ? 0 : '\'';
    case 0xBA: return shift ? ':' : 0;
    case 0xBB: return shift ? '+' : 0;
    case 0x6B: return '+';
    }
    return 0;
}
// The chat key: "chatkey" if set, else the first of T, Y, F7, F6 that the game's keyboard bindings
// (0x949800: 21 entries {action, key, key}, read by 0x0AD070) do not use and the keyboard handler
// does not read itself (0x0AE160: Enter, Backspace, 1, 2, shift, mouse buttons; Esc / F8 / F10 /
// Alt are kept out too). The bindings are the player's (the launcher can remap them), so they are
// read at run time, once per session.
std::string g_chat_bind_text;
void chat_pick_key() {
    auto* tbl = reinterpret_cast<const int32_t*>(g_base + 0x949800);
    std::vector<int> bound;
    g_chat_bind_text.clear();
    for (int i = 0; i < 21; ++i) {
        char b[24]; std::snprintf(b, sizeof b, "%s%d:%X/%X", i ? " " : "", tbl[i * 3], tbl[i * 3 + 1], tbl[i * 3 + 2]);
        g_chat_bind_text += b;
        bound.push_back(tbl[i * 3 + 1]); bound.push_back(tbl[i * 3 + 2]);
    }
    static const int fixed[] = {0x01, 0x02, 0x04, 0x08, 0x0D, 0x10, 0x11, 0x12, 0x1B, 0x31, 0x32, 0x77, 0x79, 0xA0, 0xA1};
    auto used = [&](int vk) {
        for (int f : fixed) if (f == vk) return true;
        for (int b : bound) if (b == vk) return true;
        return false;
    };
    if (g_chat_key_cfg) {
        g_chat_key = g_chat_key_cfg;
        g_chat_key_note = used(g_chat_key) ? "config; ALSO A GAME KEY" : "config";
    } else {
        g_chat_key = 0;
        for (int vk : {0x54, 0x59, 0x76, 0x75}) if (!used(vk)) { g_chat_key = vk; break; }
        g_chat_key_note = g_chat_key ? "picked" : "none free";
    }
    logf("chat: key %02X (%s); game key bindings {action:key/key}: %s", g_chat_key, g_chat_key_note.c_str(), g_chat_bind_text.c_str());
    g_chat_key_picked = true;   // once per session, even when none is free (no search and log every frame)
    if (!g_chat_key) toast("CHAT: NO FREE KEY (SET CHATKEY)");
}
void chat_reset() {
    g_chat_out.clear(); g_chat_seen.clear(); g_chat_log.clear(); g_chat_tx_seq = 0;   // the log too: P1 / P2 name other people next session
    g_chat_open = false; g_chat_release = false; g_chat_draft.clear(); g_chat_key = 0; g_chat_key_picked = false;
    g_qc_prev = g_qc_prev2 = g_qc_latch = g_qc_out = g_chat_hold = 0;
    g_lp_game.open = false; g_look_release = false; g_look_req_out = 0;   // the look list too (same input filter)
}
void chat_log_add(int who, const std::string& text, int kind, int preset, uint32_t sound) {
    g_chat_log.push_back({who, text, GetTickCount64(), kind, preset, sound});
    if (g_chat_log.size() > 16) g_chat_log.erase(g_chat_log.begin());
}
bool chat_send(const std::string& text, int kind, int preset, uint32_t sound) {
    if (!g_session || g_sock == INVALID_SOCKET || (g_ls_role != 1 && g_ls_role != 2) || text.empty()) return false;
    ChatOut o{};
    LobbyPacket& p = o.p;
    p.magic = kLobbyMagic; p.type = LP_CHAT; p.proto = kLobbyProto; p.build = lobby_build();
    p.seq = ++g_chat_tx_seq; p.proc = static_cast<int32_t>(g_session_nonce);
    p.arg[0] = static_cast<int16_t>(kind); p.arg[1] = static_cast<int16_t>(preset);
    p.blk6 = static_cast<uint32_t>(g_ls_role); p.blk158a = sound;
    std::snprintf(p.text, sizeof p.text, "%s", text.c_str());
    o.first = o.last = GetTickCount64();
    if (g_chat_out.size() >= 16) { g_chat_out.erase(g_chat_out.begin()); ++g_chat_lost; }
    g_chat_out.push_back(o);
    net_tx(&p, sizeof p);
    ++g_chat_tx;
    chat_log_add(g_ls_role, text, kind, preset, sound);   // the sender's own screen too
    logf("chat: P%d says \"%s\" (%s, message %d)", g_ls_role, text.c_str(), kind ? "quick chat" : "typed", p.seq);
    return true;
}
void chat_pump(uint64_t now) {   // session_tick, every frame in a session
    for (size_t i = 0; i < g_chat_out.size();) {
        ChatOut& o = g_chat_out[i];
        if (now - o.first > static_cast<uint64_t>(g_to_silence)) { logf("chat: message %d was not acknowledged in %d ms", o.p.seq, g_to_silence); ++g_chat_lost; g_chat_out.erase(g_chat_out.begin() + static_cast<long>(i)); continue; }   // the session ends (NO SIGNAL) by then
        if (now - o.last >= 200) { o.last = now; o.p.proc = static_cast<int32_t>(g_session_nonce); net_tx(&o.p, sizeof o.p); ++g_chat_resends; }
        ++i;
    }
}
bool chat_handle(const LobbyPacket& p, bool from_peer) {
    if (p.type != LP_CHAT && p.type != LP_CHATACK) return false;
    if (!g_session || !from_peer || static_cast<uint32_t>(p.proc) != g_session_nonce) return true;
    if (p.type == LP_CHATACK) {
        for (size_t i = 0; i < g_chat_out.size(); ++i)
            if (g_chat_out[i].p.seq == p.seq) { g_chat_out.erase(g_chat_out.begin() + static_cast<long>(i)); ++g_chat_acked; break; }
        return true;
    }
    LobbyPacket a{}; a.magic = kLobbyMagic; a.type = LP_CHATACK; a.proto = kLobbyProto; a.build = lobby_build();
    a.seq = p.seq; a.proc = static_cast<int32_t>(g_session_nonce);
    net_tx(&a, sizeof a);   // every copy is acknowledged (the first ACK may be lost)
    if (static_cast<int>(p.blk6) != 3 - g_ls_role) return true;   // only the other player's
    for (int32_t s : g_chat_seen) if (s == p.seq) { ++g_chat_dups; return true; }
    g_chat_seen.push_back(p.seq);
    if (g_chat_seen.size() > 64) g_chat_seen.erase(g_chat_seen.begin());
    std::string t = chat_clean(std::string(p.text, strnlen(p.text, sizeof p.text)));
    if (t.empty()) return true;
    chat_log_add(static_cast<int>(p.blk6), t, p.arg[0], p.arg[1], p.blk158a);
    ++g_chat_rx;
    logf("chat: P%u said \"%s\" (%s, message %d)", p.blk6, t.c_str(), p.arg[0] ? "quick chat" : "typed", p.seq);
    return true;
}
void chat_close(bool keep_draft, const char* why) {
    if (!g_chat_open) return;
    g_chat_open = false;
    if (!keep_draft) g_chat_draft.clear();
    // the input stays neutral until no key is held (the Enter / Esc that closed it, letters still down)
    g_chat_release = true; g_chat_closed_ms = GetTickCount64();
    logf("chat: box closed (%s)", why);
}
void look_chat_command(const std::string& arg);
// Typing into the open box: every frame (session_tick, held frames too, and chat_input before the
// capture), so a key pressed and released during a lockstep hold is not lost.
void chat_type(uint64_t now) {
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    auto edge = [&](int vk) { return keys[vk] && !g_chat_prevkey[vk]; };
    if (g_chat_open) {
        bool shift = keys[0x10] || keys[0xA0] || keys[0xA1];
        for (int vk = 0x20; vk < 0x100; ++vk) {
            if (!edge(vk) || g_chat_draft.size() >= kChatMax) continue;
            if (vk == 0x20 && g_chat_draft.empty()) continue;   // no leading space
            if (char c = chat_char(vk, shift)) g_chat_draft += c;
        }
        if (edge(0x08)) { if (!g_chat_draft.empty()) g_chat_draft.pop_back(); g_chat_bs_ms = now + 400; }
        else if (keys[0x08] && now >= g_chat_bs_ms) { if (!g_chat_draft.empty()) g_chat_draft.pop_back(); g_chat_bs_ms = now + 60; }   // held: repeat
        if (edge(0x0D)) {
            std::string t = chat_clean(g_chat_draft);
            while (!t.empty() && t.back() == ' ') t.pop_back();
            if (t.rfind("/WARP ", 0) == 0 || t.rfind("/warp ", 0) == 0) {
                std::string a = t.substr(6); while (!a.empty() && a.front() == ' ') a.erase(a.begin());
                char an[16] = {}; int32_t xyz[3]; int got = std::sscanf(a.c_str(), "%15s %d %d %d", an, &xyz[0], &xyz[1], &xyz[2]);
                a = an;
                const char* why = warp_request(a, got == 4 ? xyz : nullptr);
                if (*why) toast(why); else { static char b[40]; std::snprintf(b, sizeof b, "WARPING TO %s", a.c_str()); toast(b); }
                chat_close(false, "warp command");
            } else if (t.rfind("/SOUND ", 0) == 0 || t.rfind("/sound ", 0) == 0) {   // "/sound 53": effect id in hex
                unsigned long id = std::strtoul(t.c_str() + 7, nullptr, 16);
                static std::string tb;
                if (id >= 1 && id <= 0x7FF) { g_snd_req = static_cast<uint16_t>(id); char b[32]; std::snprintf(b, sizeof b, "SOUND %03lX", id); tb = b; }
                else tb = "SOUND: AN ID 1..7FF (HEX)";
                toast(tb.c_str());
                chat_close(false, "sound command");
            } else if (t == "/LOOK" || t.rfind("/LOOK ", 0) == 0) {   // the guest's look list; "/LOOK SEL": pick at once
                std::string a = t.substr(5); while (!a.empty() && a.front() == ' ') a.erase(a.begin());
                chat_close(false, "look command");
                look_chat_command(a);
            } else {
                if (!t.empty()) chat_send(t, 0, -1, kNoSound);
                chat_close(false, t.empty() ? "empty" : "sent");
            }
        } else if (edge(0x1B)) chat_close(false, "cancelled");
    }
    for (int vk = 0; vk < 0x100; ++vk) g_chat_prevkey[vk] = keys[vk];
}
// The open key, the end of the release, the keyboard handler's state (pad post hook, before ls_pads
// captures this tick's input).
void chat_input() {
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    auto* kbstate = reinterpret_cast<uint32_t*>(g_base + 0x167D8B0);
    uint64_t now = GetTickCount64();
    bool can = g_session && g_ls_active && !g_ls_off && !g_ls_dead && (g_ls_role == 1 || g_ls_role == 2);
    bool keep = g_session && !g_ls_off && !g_ls_dead && (g_ls_role == 1 || g_ls_role == 2);   // a load between epochs does not close the box
    if (can && !g_chat_key_picked) chat_pick_key();
    if (g_chat_open && !keep) {
        chat_close(true, g_session ? "co-op paused; draft kept" : "session over");
        if (g_session) toast("CHAT CLOSED (DRAFT KEPT)");
    } else if (!g_chat_open && can && g_chat_key && keys[g_chat_key] && !g_chat_prevpad[g_chat_key] && !keys[0x12] && !look_blocks_input()) {
        g_chat_open = true;
        if (!g_chat_release) {   // a new box: keep the buttons lockstep holds now (no release edge), no d-pad
            g_chat_hold = g_qc_out & ~0xF000u;
            g_chat_kbtoggle = *kbstate & kKbStateBits;
        }
        g_chat_release = false;
        for (int vk = 0; vk < 0x100; ++vk) g_chat_prevkey[vk] = keys[vk];   // the open key is not typed
        logf("chat: box opened");
    } else chat_type(now);
    if (g_chat_release) {   // after closing: neutral until no key at all is held (at most 10 s)
        bool held = false;
        for (int vk = 1; vk < 0x100 && !held; ++vk) if (keys[vk]) held = true;
        if (!held || now - g_chat_closed_ms > 10000) g_chat_release = false;
    }
    if (g_chat_open || g_chat_release || look_blocks_input()) {   // typed keys flip no toggle (bits 0 / 1: 0x0AE6AB / 0x0AE419) and set no held bit (4: 0x0AE72A)
        g_chat_kbtoggle &= *kbstate | 0x3u;   // a held bit that dropped stays dropped
        *kbstate = (*kbstate & ~kKbStateBits) | g_chat_kbtoggle;
    }
    for (int vk = 0; vk < 0x100; ++vk) g_chat_prevpad[vk] = keys[vk];
}
// The captured input (ls_pads, this copy's direct-pad entry for tick T + delay), before it is
// scheduled and sent: what both copies will run for this player.
void chat_filter_input(unsigned char* e) {
    if (!g_session) return;
    {   // bytes 2..3: a sound request (or none); the pad's own bytes there are not input
        uint16_t sr = g_snd_req ? static_cast<uint16_t>(0x8000u | (g_snd_req & 0x7FFu)) : 0;
        g_snd_req = 0;
        std::memcpy(e + 2, &sr, 2);
    }
    uint32_t raw; std::memcpy(&raw, e + 4, 4);
    if (g_chat_open || g_chat_release || look_blocks_input()) {   // typing (or the look list): stand still, no new button
        g_chat_hold &= raw;                              // held at open: kept until let go (the release edge then comes as it would have)
        std::memcpy(e + 4, &g_chat_hold, 4);
        std::memset(e + 8, 0, 8);                        // edges (ls_apply recomputes them)
        uint16_t dir = 0xFFFF, fl = 0; std::memcpy(e + 0x10, &dir, 2); std::memcpy(e + 0x12, &fl, 2);
        std::memset(e + 0x14, 0x80, 4);                  // sticks centred
        if (!g_chat_hold) std::memset(e + 0x18, 0, kIn - 0x18);   // pressure bytes (kept while a held button needs its pressure)
        ++g_chat_neutral_ticks;
        g_qc_latch = 0;
        g_qc_prev2 = g_qc_prev; g_qc_prev = raw; g_qc_out = g_chat_hold;
        return;
    }
    if (g_chat_mod && (raw & g_chat_mod) == g_chat_mod) {
        uint16_t fl; std::memcpy(&fl, e + 0x12, 2);
        bool dpad_dir = !(fl & 4);   // the direction (if any) came from the d-pad, not the stick
        // a d-pad press this tick, or on the tick before the modifier went down
        bool first = (g_qc_prev & g_chat_mod) != g_chat_mod;
        uint32_t press = raw & 0xF000u & ~(first ? (g_qc_prev & g_qc_prev2) : g_qc_prev);
        uint64_t now = GetTickCount64();
        if (press && dpad_dir && now - g_qc_last >= 600 && (g_ls_role == 1 || g_ls_role == 2)) {
            int i = (press & 0x1000) ? 0 : (press & 0x2000) ? 1 : (press & 0x4000) ? 2 : 3;
            g_qc_last = now;
            if (chat_send(g_chat_presets[i].text, 1, i, g_chat_presets[i].sound)) ++g_chat_quick;
            if (g_chat_presets[i].sound != kNoSound && g_chat_presets[i].sound >= 1 && g_chat_presets[i].sound <= 0x7FF) {
                uint16_t sr = static_cast<uint16_t>(0x8000u | g_chat_presets[i].sound);
                std::memcpy(e + 2, &sr, 2);   // played on both copies at this entry's tick
            }
        }
        g_qc_latch = raw & 0xF000u;   // these stay removed until released, even after the modifier
        uint32_t b = raw & ~(g_chat_mod | 0xF000u);
        std::memcpy(e + 4, &b, 4);
        if (dpad_dir) { uint16_t dir = 0xFFFF, f0 = 0; std::memcpy(e + 0x10, &dir, 2); std::memcpy(e + 0x12, &f0, 2); }
        ++g_chat_strip_ticks;
    } else if (g_qc_latch) {   // the modifier is up, but d-pad bits of the combo are still held
        g_qc_latch &= raw;
        if (g_qc_latch) {
            uint32_t b = raw & ~g_qc_latch;
            std::memcpy(e + 4, &b, 4);
            uint16_t fl; std::memcpy(&fl, e + 0x12, 2);
            if (!(fl & 4)) { uint16_t dir = 0xFFFF, f0 = 0; std::memcpy(e + 0x10, &dir, 2); std::memcpy(e + 0x12, &f0, 2); }
            ++g_chat_strip_ticks;
        }
    }
    g_qc_prev2 = g_qc_prev; g_qc_prev = raw;
    std::memcpy(&g_qc_out, e + 4, 4);
}
// Drawing (lobby_draw, render pass).
bool chat_draw_wanted(uint64_t now) {
    if (!g_session && g_chat_log.empty()) return false;
    if (g_chat_open) return true;
    for (auto& l : g_chat_log) if (now - l.at < kChatShowMs) return true;
    return false;
}
void chat_text(int x, int y, int r, int g, int b, int a, const char* s) {
    // 0x20 bytes a glyph (0x95020), no bounds check in 0x77AF0: skip a line that would leave the
    // game's own text drawn after ours less than 0x100 bytes of the buffer (end [0x1541140])
    if (at<uint64_t>(0x15410D8) + (std::strlen(s) + 4) * 0x20 + 0x100 > at<uint64_t>(0x1541140)) return;
    reinterpret_cast<void (*)(int, int, int, int)>(g_base + 0x77970)(1, x, y, 0);
    reinterpret_cast<void (*)(int, int, int, int, int)>(g_base + 0x77940)(1, r, g, b, a);
    reinterpret_cast<void (*)(const char*, ...)>(g_base + 0x777A0)("%s", s);
}
void chat_draw(uint64_t now) {
    size_t n = g_chat_log.size(), first = n > static_cast<size_t>(kChatLines) ? n - kChatLines : 0;
    char line[64];
    int row = 0;
    for (size_t i = first; i < n; ++i, ++row) {   // oldest at the top; a line keeps its row while it fades
        const ChatLine& l = g_chat_log[i];
        uint64_t age = now - l.at;
        if (!g_chat_open && age >= kChatShowMs) continue;
        int a = 0x80;
        if (!g_chat_open && age > kChatShowMs - kChatFadeMs) a = static_cast<int>(0x80 * (kChatShowMs - age) / kChatFadeMs);
        if (a <= 0) continue;   // the glyph writer (0x77C2A) treats alpha 0 as 0x80 (opaque)
        int r = l.who == 1 ? 0x60 : 0x80, g = 0x80, b = l.who == 1 ? 0x80 : 0x50;   // P1 cyan, P2 yellow
        std::snprintf(line, sizeof line, "P%d: %s", l.who, l.text.c_str());
        chat_text(kChatX, kChatY + row * 16, r * a / 0x80, g * a / 0x80, b * a / 0x80, a, line);
    }
    if (g_chat_open) {
        std::snprintf(line, sizeof line, "SAY: %s_", g_chat_draft.c_str());
        chat_text(kChatX, kChatY + kChatLines * 16, 0x80, 0x80, 0x80, 0x80, line);
    }
}

void rejoin_input();
void look_input();
void hooked_padpost(void* a, void* b) {   // 0x0AB020, called by the pad actor right after the pad update
    chat_input();   // before ls_pads captures this tick's input (the frame that opens the box is already neutral)
    look_input();   // the guest's look list, likewise
    rejoin_input();   // solo after a drop: F8 / L1+R1+Select only set a flag (rejoin_tick acts at the next frame start)
    if (g_ls_role && (g_ls_off || g_sync)) sync_pump();   // drains the socket itself only while co-op is paused in game
    if (g_ls_role && g_ls_active && g_sock != INVALID_SOCKET) { g_idle_was = false; ls_pads(); }
    else if (g_ls_role && !g_ls_active && !g_ls_off && (g_sync == 0 || g_sync == 4) && g_sock != INVALID_SOCKET) idle_follow();
    lobby_tick();
    g_padpost_hook.call<void>(a, b);
}

void lockstep_spawn_p2(const char* why) {
    try {
        Value args = Value::object(); args.set("diagUpdates", 0.0);
        std::string m = p2_model_arg();
        if (!m.empty()) args.set("model", m);
        else if (!g_p2_model.empty()) args.set("model", g_p2_model);   // must be the same on both copies
        // At P1's live position: the constructor's own point is the checkpoint the script set (-p),
        // which a cut can leave at floor height (y 0 at the codec after the w12b stairs) or far
        // from where P1 now is. The coincident bodies are then pushed apart (P2 only, collide_mid).
        if (auto* w = at<unsigned char*>(kPlayerWorkRva)) {
            float q[3]; std::memcpy(q, w + 0x60, 12);
            args.set("x", q[0]); args.set("y", q[1]); args.set("z", q[2]);
        }
        p2_spawn(args);
        g_p2_updates_at_spawn = g_p2_updates;
        logf("lockstep: P2 spawned at tick %u (%s, model %s)", g_ls_T, why, g_p2_model_label.empty() ? "P1's" : g_p2_model_label.c_str());
        // P2's camera twins must exist before P2's first update: P2 is built inside zones, and the
        // zone's camera request on P2's first check found no twin (lost until P2 left and re-entered).
        if (g_cam_twin) cam_twin_tick();
    } catch (const std::exception& e) { logf("lockstep: P2 spawn failed at tick %u: %s", g_ls_T, e.what()); }
}
// Changing P2's model in play (p2_look_apply): the target model is loaded (model_load), P2 and its
// helpers are destroyed as at an area change (0x0A8CB0; the die hook saves P2's life / equipment /
// inventory), and P2 is built again with the new model 32 ticks later (after the drawable purge
// window) at the position it had. Asked for by the guest's look picker (modelswitch 2, see "the
// guest's look picker in game") or, with modelswitch 1, on controller 2: hold Select and press R1
// (next) or L1 (previous) to cycle the tested looks; pad 1 is lockstep input, so both copies see the
// press on the same tick.
int g_switch_wait = 0, g_switch_select = 0;
float g_switch_pos[3];
// diagnostic: who destroys actors immediately (0x0A8D40) around a model switch
SafetyHookInline g_destroy_hook;
int g_destroy_logs = 0;
void hooked_destroy_now(unsigned char* a) {
    if ((g_switch_wait > 0 || g_spawning) && g_destroy_logs < 120) {
        ++g_destroy_logs;
        uint64_t u = a ? *reinterpret_cast<uint64_t*>(a + 8) : 0;
        uint32_t camid = a && readable(reinterpret_cast<uint64_t>(a) + 0x40 + 0x9C, 4) ? *reinterpret_cast<uint32_t*>(a + 0x40 + 0x9C) & 0xFFFFFF : 0;
        void* frames[16]; USHORT n = RtlCaptureStackBackTrace(0, 16, frames, nullptr);
        std::string st;
        for (USHORT i = 0; i < n; ++i) {
            auto f = reinterpret_cast<uint64_t>(frames[i]), b = reinterpret_cast<uint64_t>(g_base);
            if (f >= b && f < b + 0x2000000) { char x[16]; std::snprintf(x, sizeof x, " %06llX", static_cast<unsigned long long>(f - b)); st += x; }
        }
        logf("destroy-now %p (update %llX, camera id %06X)%s, game stack:%s", static_cast<void*>(a), static_cast<unsigned long long>(u - reinterpret_cast<uint64_t>(g_base)),
             camid, g_spawning ? " during P2's constructor" : "", st.c_str());
    }
    g_destroy_hook.call<void>(a);
}
void inert_update(unsigned char*) {}
// Remove P2 and its helpers (model switch, scripted scenes); returns the number of helpers.
// Camera unregister (0x80C80, called by a camera actor's die 0x6B840) finds the camera to drop from
// the camera table [0x1540CE0] by id (0x75480: the first entry with that id is flagged dead and
// removed). P1 and P2 each own cameras with the same ids (1BF6B8, B5BFA1: slot 0 / slot 1), and P1's
// come first: every removal of P2 (model switch, scripted scene, game over) killed P1's cameras and
// left P2's, freed, in the table. P1's first person then kept the zone camera. While a camera
// unregisters, other cameras with its id carry a placeholder id, so the lookup finds this one.
SafetyHookInline g_camunreg_hook;
uint64_t g_camunreg_fixed = 0;
void hooked_camunreg(unsigned char* cam) {
    std::vector<std::pair<uint32_t*, uint32_t>> hidden;
    if (cam && !(*reinterpret_cast<uint32_t*>(cam + 0xA0) & 0x40000000)) {
        uint32_t id = *reinterpret_cast<uint32_t*>(cam + 0x9C);
        int n = at<int>(0x1540CD8);
        auto** tab = reinterpret_cast<unsigned char**>(g_base + 0x1540CE0);
        bool self = false;
        for (int i = 0; i < n && i < 256; ++i) if (tab[i] == cam) self = true;
        for (int i = 0; self && i < n && i < 256; ++i) {
            auto* c = tab[i];
            if (!c || c == cam) continue;
            auto* f = reinterpret_cast<uint32_t*>(c + 0x9C);
            if (*f == id) { hidden.emplace_back(f, *f); *f = 0xFFFFFFFF; }
        }
        if (!hidden.empty() && ++g_camunreg_fixed <= 40)
            logf("camera: unregister of %p (id %06X, slot %d) kept off %zu other camera(s) with its id", static_cast<void*>(cam), id & 0xFFFFFF, *reinterpret_cast<int*>(cam + 0xA4), hidden.size());
    }
    g_camunreg_hook.call<void>(cam);
    for (auto& [f, v] : hidden) *f = v;
}
int p2_remove() {
    // Remove P2 and its helpers exactly the way an area change removes actors (0x0A8BC0): mark each
    // one (flag +0x10 |= 0x200 "being removed", 0x1C83A0, 0x0A8850, clear the skip bits 0xF0000,
    // update = 0x0A8800) and let the next actor pass unlink them, run their die and free them. Every
    // direct destroy tried before left a helper half-unlinked (crash at 0x0A8810).
    std::vector<unsigned char*> owners{g_p2};
    for (auto& kv : g_p2h_orig) owners.push_back(kv.first);
    for (auto* t : g_p2_twins) owners.push_back(t);
    // P2's own cameras (registered in slot 1 with layer 2 or 4: first person, aim, ...; camera
    // actors are not adopted helpers): left in place, P2's new constructor could not create its
    // cameras again (0x06BAF0 returned null; crash at 0x081220).
    {
        int nc = at<int>(0x1540CD8);
        for (int i = 0; i < nc && i < 256; ++i) {
            auto* cam = reinterpret_cast<unsigned char**>(g_base + 0x1540CE0)[i];
            if (!cam) continue;
            int slot = *reinterpret_cast<int*>(cam + 0xA4), layer = *reinterpret_cast<int*>(cam + 0xA8);
            if (slot == 1 && (layer == 2 || layer == 4)) owners.push_back(cam - 0x40);
        }
    }
    auto live = all_actors();
    int nh = 0;
    // P2's die removes its gun / item actors immediately (0x52B3B0 / 0x52B3C1: 0x0A8D40) while the
    // actor pass has them queued (they are marked below too): let the pass remove them instead.
    for (uint32_t off : {0xB98u, 0xBC0u}) {
        auto* e = *reinterpret_cast<unsigned char**>(g_p2 + off);
        if (e && std::find(owners.begin(), owners.end(), e) == owners.end()) owners.push_back(e);
        *reinterpret_cast<unsigned char**>(g_p2 + off) = nullptr;
    }
    for (auto* a : owners) {
        if (std::find(live.begin(), live.end(), a) == live.end()) continue;
        // P2's first-person hands actor (update 0x57C440, die 0x57D3B0): removing it mid-area always
        // ended with it half-unlinked (crash at 0x0A8810). It is left in place, inert (no update, no
        // die) until the next area change removes it with everything else.
        // Its die is also what takes its model out of the model list (0x17B4C40: {+0 capacity, +4 count,
        // +8 array}, walked by the draw command 0x099EB0): 0x057D3B0 calls 0x67DF10 on its model holder
        // at +0x60 (unregister and free the model at +0x60 / +0x68 / +0x90), then clears [0x17DF698].
        // Without it the entry outlived the actor: the next area change freed the actor but kept the
        // entry (it ended up first in the list), and once new objects took that memory the draw read
        // garbage (crash 0x09A05B / 0x09AFF7 on both copies at P2's first frame after a rejoin restart,
        // 2026-12-10). So release the model here the way the die does, leaving [0x17DF698] alone (live: it did not point at P2's hands).
        auto od = g_p2h_die.find(a);
        if (od != g_p2h_die.end() && od->second == reinterpret_cast<uint64_t>(g_base + 0x57D3B0)) {
            reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x67DF10)(a + 0x60);
            logf("session: P2's hands %p made inert, its model released", static_cast<void*>(a));
            *reinterpret_cast<uint64_t*>(a + 8) = reinterpret_cast<uint64_t>(&inert_update);
            *reinterpret_cast<uint64_t*>(a + 0x20) = 0;
            g_p2h_die.erase(od); g_p2h_orig.erase(a);
            continue;
        }
        *reinterpret_cast<uint32_t*>(a + 0x10) |= 0x200;
        reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x1C83A0)(a);
        reinterpret_cast<void (*)(unsigned char*)>(g_base + 0x0A8850)(a);
        *reinterpret_cast<uint32_t*>(a + 0x10) &= 0xFFF0FFFFu;
        *reinterpret_cast<uint64_t*>(a + 8) = reinterpret_cast<uint64_t>(g_base + 0x0A8800);
        if (a != g_p2) ++nh;
    }
    return nh;   // g_p2 stays set: its die hook (next actor pass) saves its state and clears it
}

bool scene_active();
extern bool g_scene_held;
bool gameover_running();
bool p2_dying();
std::string p2_look_apply(const std::string& target) {   // "" done, else why not (simulation state: the same on both copies)
    if (!g_p2) return "P2 is not in play";
    if (g_switch_wait > 0) return "a change is under way";
    if (p2_age() < 120) return "P2 has just been built";
    if (gameover_running() || p2_dying()) return "game over";   // removing a dying P2 hangs the game over
    std::string r = target.empty() ? "READY" : model_load(target);
    if (r == "READY" && tanker_now() && wig_look(target)) logf("wig for the switch: %s", wig_load().c_str());
    if (r != "READY") return r;
    std::memcpy(g_switch_pos, g_p2 + 0x60, 12);
    g_p2_model_label = target;
    int nh = p2_remove();
    logf("model switch: P2 and %d helpers marked for removal", nh);
    g_switch_wait = 32;
    return "";
}
// The look heap at P2's rebuild (owner's choice: free the old look, so switching is unlimited): when
// the switch's 32 ticks are over, P2's die ran long ago (the next actor pass after p2_remove, which
// also released the hands' model through 0x67DF10), so no actor draws the old look any more. Every
// live look other than the one P2 is about to wear and the one P1 wears (g_p1_look_label, P1's look:
// it stays for the area; the same on both copies when both built P1 with it) is taken out of heap 2 (look_unload_record: as the
// game's 0xA44F0, see "look heap") before P2 is built again; normally that is the previous look only,
// but a look left by an interrupted switch (a session ended in its 32 ticks) goes too. A stale record
// (the area changed since its load: its memory went with the heap rebuild) is only forgotten, never
// unloaded. Runs in p2_model_switch_tick, the same tick on both copies, deciding from the records and
// the cache (simulation state); the deferred frees drain at the game's next heap pass on both. The
// wig and gear sets are never unloaded. If P2 still exists (its die has not run) nothing is unloaded:
// the next switch takes it out.
uint32_t g_heap2_after_epoch = 0, g_heap2_after_tick = 0xFFFFFFFF;   // log heap 2 again once the deferred frees drained
void looks_unload_unused(const char* why) {
    for (auto& [label, P] : g_models) {
        if (!P.loaded || label == g_p2_model_label) continue;
        if (g_p1_look_on && label == g_p1_look_label) continue;   // P1 wears it: kept for the area (P1's die clears g_p1_look_on)
        if (!look_live(P)) {
            look_record_clear(P);
            logf("look heap: %s's record is from an earlier area: forgotten", label.c_str());
            continue;
        }
        size_t bytes = look_unload_record(P);
        logf("look: %s unloaded at tick %u (%zu bytes, %s)", label.c_str(), g_ls_T, bytes, why);
        heap2_log((label + " unloaded (its frees drain in this tick's pad actor)").c_str());
        g_heap2_after_epoch = g_ls_epoch; g_heap2_after_tick = g_ls_T + 1;
    }
}
void look_req_result(int i, const std::string& why);
void p2_model_switch_tick() {
    if (g_ls_T == g_heap2_after_tick && g_ls_epoch == g_heap2_after_epoch) heap2_log("after the unload's heap pass");
    int req = g_look_req; g_look_req = -1;   // the guest's pick, read from the last tick's input on both copies
    if (g_switch_wait > 0) {
        if (req >= 0) look_req_result(req, "a change is under way");
        if (--g_switch_wait == 0) {
            if (!g_p2) looks_unload_unused("model switch");
            else logf("look heap: P2 still exists at the end of the switch: the old look stays loaded for now");
            if (!g_p2 && scene_active()) g_scene_held = true;   // built after the scene instead
            else if (!g_p2) {
                lockstep_spawn_p2("model switch");
                if (g_p2) std::memcpy(g_p2 + 0x60, g_switch_pos, 12);
            }
        }
        return;
    }
    if (req >= 0) { look_req_result(req, g_model_switch == 2 ? p2_look_apply(kLooks[req].label) : std::string("the look picker is off")); return; }
    int ms = (g_model_switch == 2 && !g_session) ? 1 : g_model_switch;   // the picker is sessions only: 2 is the cycle in config mode
    if (ms != 1 || !g_p2) { g_switch_select = 0; return; }
    uint32_t held = at<uint32_t>(kPad1Rva + 4), press = at<uint32_t>(kPad1Rva + 8);
    g_switch_select = (held & 0x100) ? g_switch_select + 1 : 0;
    if (p2_age() < 120 || g_switch_select < 1 || !(press & 0x0C)) return;   // Select held, P2 settled
    if (gameover_running() || p2_dying()) return;   // removing a dying P2 hangs the game over
    int cyc[kLookCount], n = 0, cur = 0;   // the tested looks, in the catalogue's order
    for (int i = 0; i < kLookCount; ++i) if (kLooks[i].flags & LF_TESTED) cyc[n++] = i;
    for (int k = 0; k < n; ++k) if (g_p2_model_label == kLooks[cyc[k]].label) cur = k;
    int next = (cur + ((press & 0x08) ? 1 : n - 1)) % n;
    std::string target = kLooks[cyc[next]].label;
    std::string r = p2_look_apply(target);
    if (!r.empty()) { logf("model switch to %s refused at tick %u: %s", target.empty() ? "P1's" : target.c_str(), g_ls_T, r.c_str()); return; }
    logf("model switch: P2 -> %s at tick %u", target.empty() ? "P1's model" : target.c_str(), g_ls_T);
}

// ---- the guest's look picker in game (modelswitch 2, lobby sessions) -----------------------------
// Player 2 opens the list by holding Select and pressing R1 (controller), or with the chat command
// "/LOOK" ("/LOOK <label or the start of a name>", e.g. "/LOOK SEL", picks at once). It lists every
// look, without RANDOM. While it is open, and after it closes until the buttons and keys pressed in
// it are let go (10 s at most), this copy's input is made neutral where lockstep captures it, as for
// the chat box (chat_filter_input: buttons held when it opened, Select, stay held; the R1 that opened
// it never reaches lockstep; the keyboard handler's toggles are put back as in chat_input).
// A pick is a request in the guest's own lockstep input entry, bytes 8..9 (0x8000 | look index; the
// capture holds the direct pad's press word there, which ls_apply never reads: it recomputes press /
// release from +4), written into every captured entry in a session (0 = none, on both roles). Both
// copies read the guest's entry of tick T in ls_pads (look_take_request) and the next tick's
// p2_model_switch_tick changes P2's look on both (p2_look_apply) or refuses it on both with the same
// reason (its checks and model_load read simulation state), logged as "look: P2 -> <label> at tick
// T" / "look: <label> refused at tick T: <why>" and shown on both screens. A request in an entry of
// an epoch that ends first is dropped on both (g_look_req is reset at each epoch start). The guest
// reads the look's files (model_prepare) when it picks, outside the tick; the host reads them inside
// its tick on its first use of a look (a one-off stall, well under the 10 s dead limit). The previous
// look is taken out of memory when P2 is built again (looks_unload_unused), so picks are unlimited; a
// load that would pass the look budget is refused on both copies ("look budget for this area used
// up", see look_budget_check), as is a full tri table. An applied pick is also kept as the
// guest's P2 LOOK for its next session (mgs2coop_lobby.txt; a RANDOM setting stays RANDOM).
uint32_t g_look_prev_raw = 0;     // the real buttons last frame (own edges: the direct pad's +8 is against what lockstep wrote there)
int g_look_prevkey[0x100];
bool look_menu_allowed() { return g_session && g_ls_active && !g_ls_off && !g_ls_dead && g_ls_role == 2 && g_model_switch == 2; }
void look_game_open(bool from_chat) {
    if (!from_chat) {   // as a new chat box: the buttons lockstep holds now stay held (no release edge), no d-pad
        g_chat_hold = g_qc_out & ~0xF000u;
        g_chat_kbtoggle = at<uint32_t>(0x167D8B0) & kKbStateBits;
    }   // (from the chat command: the box's own, still releasing)
    g_look_release = false;
    g_lp_game.ingame = true; g_lp_game.p1 = false; g_lp_game.with_random = false; g_lp_game.mask = 0;
    picker_open(g_lp_game, std::max(0, look_find(g_p2_model_label)), g_look_rows);
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    for (int vk = 0; vk < 0x100; ++vk) g_look_prevkey[vk] = keys[vk];   // the Enter of the command is not a pick
    logf("look: list opened (%s)", from_chat ? "chat command" : "Select + R1");
}
void look_game_close(const char* why) {
    if (!g_lp_game.open) return;
    g_lp_game.open = false;
    g_look_release = true; g_look_closed_ms = GetTickCount64();
    logf("look: list closed (%s)", why);
}
// The guest picks look i: a quick check on this copy (a hint only: the tick decides on both copies),
// its files read now, then the request goes into the next captured entry. "" queued, else why not.
const char* look_game_pick(int i) {
    if (!look_menu_allowed()) return "LOOK: NOT NOW";
    if (i < 0 || i >= kLookCount) return "LOOK: NO SUCH LOOK";
    if (!g_p2) return "LOOK: PLAYER 2 IS NOT IN PLAY";
    if (g_p2_model_label == kLooks[i].label) return "LOOK: ALREADY WEARING IT";
    if (g_switch_wait > 0 || g_look_req >= 0 || g_look_req_out || g_look_inflight) return "LOOK: A CHANGE IS UNDER WAY";
    if (p2_age() < 120) return "LOOK: WAIT A MOMENT";
    if (gameover_running() || p2_dying()) return "LOOK: NOT NOW";
    if (kLooks[i].stage) {
        auto& P = model_prepare(kLooks[i].label);
        if (!P.ok) { logf("look: %s cannot be prepared: %s", kLooks[i].label, P.error.c_str()); return "LOOK: CANNOT LOAD IT (SEE THE LOG)"; }
    }
    g_look_req_out = static_cast<uint16_t>(0x8000u | static_cast<uint32_t>(i));
    ++g_look_picks;
    logf("look: P2 asks for %s (%s)", *kLooks[i].label ? kLooks[i].label : "P1's model", kLooks[i].name);
    toast("CHANGING LOOK...");
    return "";
}
// "/LOOK", "/LOOK <label>" or "/LOOK <the start of a name>" (the chat box already closed).
void look_chat_command(const std::string& arg) {
    if (!look_menu_allowed()) { toast(g_ls_role != 2 ? "LOOK: PLAYER 2 ONLY" : g_model_switch != 2 ? "LOOK: OFF (MODELSWITCH)" : "LOOK: NOT NOW"); return; }
    if (arg.empty()) { look_game_open(true); return; }
    int i = -1;
    if (_stricmp(arg.c_str(), "P1") == 0) i = 0;
    for (int k = 0; k < kLookCount && i < 0; ++k) if (*kLooks[k].label && _stricmp(arg.c_str(), kLooks[k].label) == 0) i = k;
    for (int k = 0; k < kLookCount && i < 0; ++k) if (_strnicmp(kLooks[k].name, arg.c_str(), arg.size()) == 0) i = k;
    if (i < 0) { toast("LOOK: NO SUCH LOOK"); return; }
    if (const char* why = look_game_pick(i); *why) toast(why);
}
// Pad post hook, after chat_input, before ls_pads captures this tick's input.
void look_input() {
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    auto* kbstate = reinterpret_cast<uint32_t*>(g_base + 0x167D8B0);
    uint32_t raw = at<uint32_t>(0x167D7B0 + 4), press = raw & ~g_look_prev_raw;
    g_look_prev_raw = raw;
    auto kedge = [&](int vk) { return keys[vk] && !g_look_prevkey[vk]; };
    uint64_t now = GetTickCount64();
    LookPicker& p = g_lp_game;
    if (!g_session) { p.open = false; g_look_release = false; }
    else if (p.open && !look_menu_allowed()) look_game_close("co-op paused");
    else if (p.open) {
        uint32_t confirm = reinterpret_cast<uint32_t (*)()>(g_base + 0xCCB0)(), cancel = reinterpret_cast<uint32_t (*)()>(g_base + 0xCC90)();
        int act = picker_input(p, raw, press, keys, kedge, confirm, cancel, 0x100);   // Select pressed again closes it too
        if (act == 1) {
            PickLine e = picker_line(p);
            const char* why = e.kind == 2 ? look_game_pick(e.look) : "LOOK: NO SUCH LOOK";
            if (*why) toast(why);   // refused: the list stays open
            else look_game_close("picked");
        } else if (act == 2) look_game_close("cancelled");
    } else if (!g_look_release && !g_chat_open && !g_chat_release && look_menu_allowed() && (raw & 0x100) && (press & 0x08)) look_game_open(false);
    if (g_look_release) {   // neutral until nothing pressed in the list is held (buttons held since it opened excepted)
        bool held = (raw & ~g_chat_hold) != 0;
        for (int vk = 1; vk < 0x100 && !held; ++vk) if (keys[vk]) held = true;
        if (!held || now - g_look_closed_ms > 10000) g_look_release = false;
    }
    if (look_blocks_input()) {   // keys flip no keyboard toggle (as chat_input)
        g_chat_kbtoggle &= *kbstate | 0x3u;
        *kbstate = (*kbstate & ~kKbStateBits) | g_chat_kbtoggle;
    }
    for (int vk = 0; vk < 0x100; ++vk) g_look_prevkey[vk] = keys[vk];
}
// ls_pads, this copy's captured entry after chat_filter_input: bytes 8..9 always written in a session.
void look_stamp_input(unsigned char* e) {
    if (!g_session) return;
    uint16_t r = g_look_req_out; g_look_req_out = 0;
    if (r & 0x8000u) g_look_inflight = true;   // until its tick runs (look_take_request), then g_look_req
    std::memcpy(e + 8, &r, 2);
}
// ls_pads step 3 (both copies, sessions): the guest's entry for this tick.
void look_take_request(const unsigned char* guest) {
    uint16_t r; std::memcpy(&r, guest + 8, 2);
    if (!(r & 0x8000u)) return;
    if (g_ls_role == 2) g_look_inflight = false;   // the guest: its own pick's tick
    int i = r & 0x7FFF;
    if (i < kLookCount) g_look_req = i;
    else logf("look: request %04X out of range at tick %u", r, g_ls_T);
}
// p2_model_switch_tick, both copies: the result of a request ("" applied).
void look_req_result(int i, const std::string& why) {
    const char* lab = *kLooks[i].label ? kLooks[i].label : "P1's model";
    if (why.empty()) {
        ++g_look_applied;
        logf("look: P2 -> %s at tick %u", lab, g_ls_T);
        toast((std::string("P2 LOOK: ") + kLooks[i].name).c_str());
        if (g_ls_role == 2) lobby_prefs_save(2);   // the guest's P2 LOOK for next time
        return;
    }
    ++g_look_refused;
    logf("look: %s refused at tick %u: %s", lab, g_ls_T, why.c_str());
    std::string t = "P2 LOOK REFUSED: " + why;
    for (char& c : t) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (t.size() > 48) t.resize(48);
    toast(t.c_str());
}
// lobby_draw, in game while the list is open.
void look_draw() {
    chat_text(g_look_x, g_look_y, 0x80, 0x80, 0x40, 0x80, "P2 LOOK   CONFIRM: PICK   CANCEL: BACK");
    picker_draw(g_lp_game, g_look_x, g_look_y + 16, look_find(g_p2_model_label));
}

// Scripted scenes (the game walks P1 for a moment, e.g. down the w12b stairs to the wall press):
// pad 0 takes injected input every tick while they run (0x167D734 bit 0x1000, parsed at 0x0AC1C8;
// g_pad0_injected). P2 has no part in them, so while one runs P2 is removed (as for a model switch)
// or its epoch spawn is held back, and it is built again next to P1 kSceneQuiet ticks after the
// last injected tick. With no P2 the guest's main screen shows slot 0 (P1's / the scene's camera).
// The injection is simulation state (the same on both copies), so both copies act on the same tick.
int g_scene_quiet = 1 << 20;   // ticks since pad 0 last took injected input
bool g_scene_held = false;     // P2 is out for a scripted scene
// P2's epoch spawn waits for P1's walk-in (spawnwait 1, default on; host's value): after a door the
// game walks P1 into the room (status [0x1552098] bit 0x2000, set by the walk-to handler 0x541E53 and
// cleared in the player update 0x521658), so P2, built at P1's live position on tick 60, stood on the
// far side of the door. The spawn now also needs P1 free for 20 ticks: no scripted walk / pose (0x2000),
// not on the dummy pad (bit 41), pad 0 not locked or zeroed ([0x167D734] & 0x103), no load requested
// ([0x1540058]); at the latest 900 ticks after the spawn tick. All simulation state, counted once per tick.
bool g_entry_held = false;   // (g_spawn_wait: defined with g_exit_gate)
int g_p1_free_ticks = 0; uint32_t g_p1_free_T = 0xFFFFFFFF, g_p1_free_epoch = 0;
uint64_t g_scene_count = 0;
const int kSceneQuiet = 40;    // > the 32-tick wait a removed P2 needs before it is built again
bool scene_active() { return g_scene_hold && g_scene_quiet < kSceneQuiet; }
void scene_tick() {
    g_scene_quiet = g_pad0_injected ? 0 : std::min(g_scene_quiet + 1, 1 << 20);
    if (!g_scene_hold || !g_ls_active) return;
    if (scene_active()) {
        if (g_p2 && !g_scene_held && g_switch_wait == 0 && p2_age() >= 30 && !gameover_running() && !p2_dying()) {
            int nh = p2_remove();
            g_scene_held = true; ++g_scene_count;
            logf("scene: scripted input on pad 0: P2 and %d helpers removed at tick %u", nh, g_ls_T);
        }
        return;
    }
    if (g_scene_held && !g_p2 && g_switch_wait == 0 && g_ls_T > static_cast<uint32_t>(g_ls_spawn_tick)) {
        g_scene_held = false;
        lockstep_spawn_p2("after a scripted scene");
    }
}

void r2_view(bool post);
// Game over (read-only research): a player whose life reaches 0 calls GM_GameOver 0x6A750 from its
// update; the game-over actor's CONTINUE / EXIT goes through 0x6A7F0(choice), which tears the stage
// down and (CONTINUE) rebuilds it from the in-memory checkpoint copy (0xA6120). Logged on both copies.
SafetyHookInline g_gameover_hook, g_goexit_hook;
extern bool g_p2_updating;
void hooked_gameover(unsigned char* work) {
    logf("gameover: GM_GameOver (0x6A750) for %s at epoch %u tick %u", g_p2_updating || (work && work == g_p2) ? "P2" : "P1", g_ls_epoch, g_ls_T);
    g_gameover_hook.call<void>(work);
}
SafetyHookInline g_snapshot_hook;
void p2_ckpt_take(); void p2_ckpt_restore();
void hooked_snapshot() {   // 0xA61C0: live -> checkpoint copy
    g_snapshot_hook.call<void>();
    p2_ckpt_take();
}
void hooked_goexit(int choice) {
    logf("gameover: %s chosen (0x6A7F0(%d)) at epoch %u tick %u", choice == 0 ? "CONTINUE" : "EXIT", choice, g_ls_epoch, g_ls_T);
    if (choice == 0) { if (g_p2) g_p2_ckpt_pending = true; else p2_ckpt_restore(); }
    g_goexit_hook.call<void>(choice);
}
// game over running (0x6A5A0): bit 31 of [0x154004C]|[0x1540048], state [0x154008C], timer [0x1540088]
bool gameover_running() { return ((at<uint32_t>(0x154004C) | at<uint32_t>(0x1540048)) & 0x80000000u) || at<uint32_t>(0x154008C) || at<uint32_t>(0x1540088); }
bool p2_dying() { auto* st = p2_saved_global(0x1552098); return st && (*reinterpret_cast<uint32_t*>(st) & 0x8000); }
// Test trigger (bridge ls.kill {who, tick}): lethal damage on the same lockstep tick on both copies.
int g_kill_who = 0; uint32_t g_kill_tick = 0, g_kill_epoch = 0;
// Test: give a weapon or item (bridge ls.give {who 1|2, kind "weapon"|"item", id, count, tick}) on the
// same lockstep tick on both copies. The counts are written straight into the active character's
// arrays (state block +6 bit 0x1000 = Snake: weapons +0x15C / max +0x1A4, items +0x1EC / max +0x24C;
// Raiden: +0x2AC / +0x2F4 / +0x33C / +0x39C; int16 per index): P1 in the live block, P2 in its
// swapped-out copy g_p2_saved.block. The game's grant routine 0x74930 is not used (it reaches the
// Steam achievement code). Maxima live in P1's block (P2's are copied from it every tick): a max of
// 0 is raised to the count. Not owned is -1 for weapons, 0 for items. Gear given to one player is
// shared with the other on the same tick by the inventory rule (inv_mirror), except consumables.
// Gear whose model is not in the current area's cache (gear_missing_model, read-only lookup) is
// refused at the tick only (the same point of the tick on both copies, so both decide alike), unless
// force:1; the bridge reply only reports what the cache held when it answered.
struct GiveReq { int who, kind, id, count; uint32_t epoch, tick; bool force; };
std::vector<GiveReq> g_gives;
// Test: place a player (bridge ls.place {who 1|2, x, y, z, tick}, called on both copies with the same
// tick) with place_player (position, collision map, area code, y kept).
struct PlaceReq { int who; float x, y, z; uint32_t epoch, tick; };
std::vector<PlaceReq> g_places;
void ls_apply_places() {
    for (size_t i = 0; i < g_places.size();) {
        PlaceReq r = g_places[i];
        if (r.epoch != g_ls_epoch) { g_places.erase(g_places.begin() + static_cast<long>(i)); continue; }
        if (g_ls_T < r.tick) { ++i; continue; }
        unsigned char* w = r.who == 2 ? g_p2 : at<unsigned char*>(kPlayerWorkRva);
        if (w) {
            float v[3] = {r.x, r.y, r.z};
            bool ok = place_player(w, v);
            // a copy that got the request after its tick places it later than the other copy: a desync
            logf("test: P%d %s at %.0f %.0f %.0f at tick %u%s", r.who, ok ? "placed" : "not placed (no collision loaded)", r.x, r.y, r.z, g_ls_T,
                 g_ls_T == r.tick ? "" : " (LATE: the copies may differ)");
        }
        g_places.erase(g_places.begin() + static_cast<long>(i));
    }
}
void ls_apply_gives() {
    for (size_t i = 0; i < g_gives.size();) {
        GiveReq g = g_gives[i];
        if (g.epoch != g_ls_epoch) { g_gives.erase(g_gives.begin() + i); continue; }
        if (g.tick != g_ls_T) { ++i; continue; }
        g_gives.erase(g_gives.begin() + i);
        unsigned char* live = state_block();
        if (!live) continue;
        bool snake = (*reinterpret_cast<uint16_t*>(live + 6) & 0x1000) != 0;
        uint32_t cnt_off = g.kind == 0 ? (snake ? 0x15C : 0x2AC) : (snake ? 0x1EC : 0x33C);
        uint32_t max_off = g.kind == 0 ? (snake ? 0x1A4 : 0x2F4) : (snake ? 0x24C : 0x39C);
        unsigned char* dst = g.who == 2 ? (g_p2 ? g_p2_saved.block : nullptr) : live;
        if (!dst || g.id < 0 || g.id > (g.kind == 0 ? 21 : 40)) { logf("give: refused (who %d, %s %d)", g.who, g.kind == 0 ? "weapon" : "item", g.id); continue; }
        if (std::string miss = gear_missing_model(g.kind, g.id); !miss.empty()) {
            if (!g.force) { logf("give: refused (who %d, %s %d): %s", g.who, g.kind == 0 ? "weapon" : "item", g.id, miss.c_str()); continue; }
            logf("give: P%d %s %d forced although %s", g.who, g.kind == 0 ? "weapon" : "item", g.id, miss.c_str());
        }
        int16_t* mx = reinterpret_cast<int16_t*>(live + max_off) + g.id;
        if (*mx < g.count) *mx = static_cast<int16_t>(g.count);
        if (g.who == 2) std::memcpy(g_p2_saved.block + max_off + g.id * 2, mx, 2);
        int16_t* c = reinterpret_cast<int16_t*>(dst + cnt_off) + g.id;
        int16_t before = *c;
        *c = static_cast<int16_t>(g.count);
        logf("give: P%d %s %d (%s set): count %d -> %d, max %d, at epoch %u tick %u", g.who, g.kind == 0 ? "weapon" : "item", g.id, snake ? "Snake's" : "Raiden's", before, g.count, *mx, g_ls_epoch, g_ls_T);
    }
}
// Test: equip a weapon or item (bridge ls.equip {who 1|2, kind "weapon"|"item", id, tick, force}) on
// the same lockstep tick on both copies, without the menu (NVG, Stinger, Nikita... sit in sub-menus
// the bot cannot reach). It does what the menus' setters do: item 0x1E4F30 (cx = id): old = block
// +0x106; if block +6 & 0x200 or old != 0, +0x118 = old; +0x106 = id; [0x16E9944] = 1. Weapon
// 0x1E4F90: the same with +0x104 / +0x116 and [0x16E9940]. The player's handlers then rebuild the
// actor in the player's next update: items 0x526B00 (block +0x106 != work+0xBB4, 0x526C56: drop
// work+0xBC0, build with 0x53AC80 at 0x526CE8), weapons 0x526D10 (flag set and +0x104 != work+0xB90,
// 0x526EDE: drop work+0xB98, build with 0x53B510 at 0x526F39; a flag with the same id is just
// cleared, 0x526EFE). Some player states defer either (0x526C7F.., 0x526E68..). Both handlers also
// set the flag and the previous id themselves when they find the id changed with the flag clear
// (0x526C0D..0x526C2C, 0x526E18..0x526E3F; P2's item flag is cleared at the start of P2's update).
// P1: the live block and globals; P2: g_p2_saved.block (+0x104..+0x119 are in kBlockPlayerRanges)
// and P2's saved flags (both in kPlayerGlobals). Block +6 is a world field (live block). id 0
// unequips. Unlike the menus, no forbid mask (0x16E9A64..) is consulted: a test may equip what the
// menu would grey out. Refused at the tick (both copies alike): who 2 without P2, an id out of range, gear that
// player does not own (count of the active character's set, owned as in inv_owned) or whose model is
// not loaded, unless force:1.
struct EquipReq { int who, kind, id; uint32_t epoch, tick; bool force; };
std::vector<EquipReq> g_equips;
void ls_apply_equips() {
    for (size_t i = 0; i < g_equips.size();) {
        EquipReq q = g_equips[i];
        if (q.epoch != g_ls_epoch) { g_equips.erase(g_equips.begin() + i); continue; }
        if (q.tick != g_ls_T) { ++i; continue; }
        g_equips.erase(g_equips.begin() + i);
        const char* kn = q.kind == 0 ? "weapon" : "item";
        unsigned char* live = state_block();
        if (!live) continue;
        unsigned char* blk = q.who == 2 ? (g_p2 ? g_p2_saved.block : nullptr) : live;
        if (!blk || q.id < 0 || q.id > (q.kind == 0 ? 21 : 40)) { logf("equip: refused (who %d, %s %d)", q.who, kn, q.id); continue; }
        bool snake = (*reinterpret_cast<uint16_t*>(live + 6) & 0x1000) != 0;
        if (q.id != 0 && !q.force) {
            const InvSet& s = kInvGear[(q.kind == 0 ? 0 : 1) + (snake ? 0 : 2)];
            int16_t c; std::memcpy(&c, blk + s.off + q.id * 2, 2);
            if (!inv_owned(s, c)) { logf("equip: refused (who %d, %s %d): not owned (count %d)", q.who, kn, q.id, c); continue; }
            if (std::string miss = gear_missing_model(q.kind, q.id); !miss.empty()) { logf("equip: refused (who %d, %s %d): %s", q.who, kn, q.id, miss.c_str()); continue; }
        }
        uint32_t cur = q.kind == 0 ? 0x104 : 0x106, prev = q.kind == 0 ? 0x116 : 0x118, flag = q.kind == 0 ? 0x16E9940 : 0x16E9944;
        int16_t old; std::memcpy(&old, blk + cur, 2);
        if ((*reinterpret_cast<uint16_t*>(live + 6) & 0x200) || old != 0) std::memcpy(blk + prev, &old, 2);
        int16_t nw = static_cast<int16_t>(q.id); std::memcpy(blk + cur, &nw, 2);
        uint32_t one = 1;
        if (q.who == 1) at<uint32_t>(flag) = 1;
        else if (auto* f = p2_saved_global(flag)) std::memcpy(f, &one, 4);
        logf("equip: P%d %s %d -> %d%s, at epoch %u tick %u", q.who, kn, old, q.id, q.force ? " (forced)" : "", g_ls_epoch, g_ls_T);
    }
}
// Test: switch a gear set on or off (bridge ls.gearload {set, on, tick}; see the gear loader) at that
// lockstep tick on both copies. On: the set is loaded at once (gear_load, the same point of the tick
// on both copies, before the gives and equips of that tick) and again at every later epoch's model
// tick (gear_epoch_tick). Off: no more reloads; what the area holds stays until the area changes.
// A load refused only because a stage load is still running is tried again on each later tick (up
// to 300). stage_loader_idle is taken to read the same on both copies at the same tick, as for P2's
// look (INFERENCE: the HD pending count [0xAAA478] is not traced); a copy loading on another tick
// would show as mismatching ticks once a player builds the gear.
void gear_load_logged(const std::string& set, const char* why) {
    std::string r = gear_load(set);
    g_gear_last[set] = r;
    logf("gear %s (%s) at epoch %u tick %u: %s", set.c_str(), why, g_ls_epoch, g_ls_T, r.c_str());
    if (r == "stage loader busy") { g_gear_retry[set] = g_ls_epoch; g_gear_retry_n[set] = 0; }
}
void ls_apply_gearloads() {
    for (size_t i = 0; i < g_gear_reqs.size();) {
        GearReq q = g_gear_reqs[i];
        if (q.epoch != g_ls_epoch) { g_gear_reqs.erase(g_gear_reqs.begin() + i); continue; }
        if (q.tick != g_ls_T) { ++i; continue; }
        g_gear_reqs.erase(g_gear_reqs.begin() + i);
        auto it = std::find(g_gear_on.begin(), g_gear_on.end(), q.set);
        if (!q.on) {
            if (it != g_gear_on.end()) g_gear_on.erase(it);
            logf("gear %s: switched off at epoch %u tick %u", q.set.c_str(), g_ls_epoch, g_ls_T);
            continue;
        }
        if (it == g_gear_on.end()) g_gear_on.push_back(q.set);
        gear_load_logged(q.set, "switched on");
    }
}
void gear_epoch_tick() {
    bool model_tick = g_ls_T == static_cast<uint32_t>(g_p2cv2_tick);
    for (auto& set : g_gear_on) {
        bool retry = g_gear_retry.count(set) && g_gear_retry[set] == g_ls_epoch;
        if (!model_tick && !retry) continue;
        if (model_tick) { gear_load_logged(set, "model tick"); continue; }
        std::string r = gear_load(set);
        if (r != "stage loader busy") {
            g_gear_retry.erase(set); g_gear_last[set] = r;
            logf("gear %s (retry) at epoch %u tick %u: %s", set.c_str(), g_ls_epoch, g_ls_T, r.c_str());
        } else if (++g_gear_retry_n[set] >= 300) { g_gear_retry.erase(set); logf("gear %s: still refused after 300 retries (%s)", set.c_str(), r.c_str()); }
    }
}
// ---- holds -----------------------------------------------------------------------------------------
// A tick that cannot run yet (the guest has no clock0, or no tick-20 effect RNG; the peer's input
// or, on the guest, the host's sound sample for T is missing) is not waited for inside the pass:
// hooked_frame returns before anything that writes game memory (camera wraps, prim purge, the
// fixed-time step, autostart, ls_pre_tick, the pass, ls_post_tick, ++g_frames), so both copies
// freeze on the same tick boundary while each keeps reading, answering, serving the bridge and
// timing out. The game's main loop still runs 0x010100 / 0x00F290 / 0x00F970 on held frames:
// they touch only real-time, OS, Steam and sound state and [0x15520F8], which fixed_time_pre_tick
// overwrites before every real tick (stage 2 plan, held-frame investigation). "hold 0" in the
// config keeps the old blocking waits.
bool g_hold_on = true;
int g_holdspin_ms = 4;
ULONGLONG g_hold_since = 0, g_hold_tx = 0, g_reason_since = 0;   // the limits time each reason from its own start
const char* g_hold_reason = "";
uint64_t g_hold_frames = 0, g_hold_count = 0;
bool g_ls_clock0_applied = true, g_clock0_gaveup = false, g_rng2k_gaveup = false;
int g_holdtest_pct = 0, g_holdtest_max = 0, g_holdtest_left = 0;
uint32_t g_holdtest_tick = 0xFFFFFFFF, g_holdtest_epoch = 0, g_holdtest_rng = 0x1F123BB5u;
uint32_t holdtest_rand() { g_holdtest_rng ^= g_holdtest_rng << 13; g_holdtest_rng ^= g_holdtest_rng >> 17; g_holdtest_rng ^= g_holdtest_rng << 5; return g_holdtest_rng; }
// The epoch starts when the player work changes; runs at the hold point every frame. The host
// captures clock0 / frame0 / rng2 here (reads only); the guest applies the host's at its old place
// in ls_pre_tick (ls_guest_apply), once the hold has made sure they are here.
void ls_epoch_begin() {
    if (g_ls_delay < 1) g_ls_delay = 1;   // also when it arrived through the shared settings (the guest's delay; the host's may be 0)
    g_ls_delay_host = host_delay();
    auto* work = at<unsigned char*>(kPlayerWorkRva);
    if (work != g_ls_work) {
        g_ls_work = work;
        if (work) {
            ls_keep_prev();
            g_ls_newest_in = 0; g_ls_flags = 0;
            g_peer_need_epoch = g_peer_need_in = g_peer_need_snd = 0;   // anything stored for the new number is stale
            if (int sv = std::min(dl_sess_value(), g_dl_max); g_ls_role == 1 && dl_adapt_on() && sv > guest_delay()) {   // the session's adapted delay (a raise the epoch end dropped); the guest adopts gd0_1 before its tick 0
                logf("delay: epoch %u starts at this session's adapted guest delay %d (was %d)", g_ls_epoch + 1, sv, guest_delay());
                g_ls_delay = sv;
            }
            ++g_ls_epoch; g_ls_gd0 = guest_delay(); g_dl_carry_have = false; dl_ctl_reset(); g_ls_T = 0; g_ls_active = true; g_ls_dead = false; g_ls_desync = -1; g_ls_match_run = 0; g_ls_relogs = 0; g_ls_remote_max = 0; g_ls_remote_any = false; lat_epoch_reset();
            g_scene_held = false; g_scene_quiet = 1 << 20; g_switch_wait = 0; g_look_req = -1; g_look_inflight = false;
            g_exit_pend.on = false; g_exit_stay = ExitStay{}; g_trap_info.clear(); g_gcl_names = GclNameMaps{}; team_reset(); self_epoch_reset(); g_p2_blocked_seen.clear(); g_entry_held = false; g_p1_free_ticks = 0;
            door_reset();
            squad_reset();
            std::memset(g_nik_mouse, 0, sizeof g_nik_mouse); std::memset(g_nik_moved, 0, sizeof g_nik_moved);
            std::memset(g_ls_local, 0, sizeof g_ls_local); std::memset(g_ls_remote, 0, sizeof g_ls_remote);
            std::memset(g_fp_local, 0, sizeof g_fp_local); std::memset(g_fp_remote, 0, sizeof g_fp_remote);
            std::memset(g_ls_prev_buttons, 0, sizeof g_ls_prev_buttons);
            logf("lockstep: epoch %u starts (%s, delay %d, host delay %d)", g_ls_epoch, g_ls_role == 1 ? "host" : "guest", guest_delay(), host_delay());
            if (g_session) g_session_played = true;
            // The state block clock drifted while loading (a different number of ticks in each
            // copy); the guest takes the host's value before running tick 0.
            g_ls_have_clock0 = false;
            g_ls_world = 0; g_ls_area[0] = 0; g_ls_rng2k_have = false;
            if (g_sync == 4) g_sync = 0;   // the restart from the host's save is done
            g_rng2k_gaveup = false; g_holdtest_left = 0;
            if (g_ls_off) {   // the copies' games differ: no lockstep until the guest loads the host's save
                g_ls_active = false;
                logf("lockstep: epoch %u: co-op still paused (different games)", g_ls_epoch);
            } else if (g_ls_role == 1) {
                g_ls_clock0 = at<unsigned char*>(kStateBlockPtrRva) ? *reinterpret_cast<uint32_t*>(state_block() + 0x138) : 0;
                g_ls_frame0 = at<uint32_t>(0x17DBC78);
                g_ls_rng2 = at<uint32_t>(0x98AE08);
                g_ls_world = ls_world(g_ls_area);
                g_ls_have_clock0 = true;
                ls_build_packet(0); ls_send();
            } else {
                g_ls_clock0_applied = false; g_clock0_gaveup = false;
                if (!g_hold_on) {   // the old blocking wait
                    ULONGLONG t0 = GetTickCount64(), last_send = 0;
                    g_ls_flags |= kFlWantClock0;
                    while (!g_ls_have_clock0 && GetTickCount64() - t0 < 300000) {
                        ls_receive();
                        ULONGLONG nw = GetTickCount64();
                        if (nw - last_send >= 15) { ls_send(); last_send = nw; }
                        Sleep(1);
                    }
                    g_ls_flags &= static_cast<uint8_t>(~kFlWantClock0);
                    if (!g_ls_have_clock0) g_clock0_gaveup = true;
                }
            }
        } else {
            g_ls_active = false;
        }
    }
}
// The guest takes the host's clock0 / frame counter / effect RNG before running tick 0 (once per epoch).
void ls_guest_apply() {
    if (g_ls_clock0_applied || !g_ls_active || g_ls_role != 2) return;
    if (!g_ls_have_clock0 && !g_clock0_gaveup) return;   // a hold makes sure this does not happen
    g_ls_clock0_applied = true;
    if (g_ls_have_clock0) {
        *reinterpret_cast<uint32_t*>(state_block() + 0x138) = g_ls_clock0;
        logf("lockstep: guest frame counter %u -> host's %u", at<uint32_t>(0x17DBC78), g_ls_frame0);
        at<uint32_t>(0x17DBC78) = g_ls_frame0;
        logf("lockstep: guest effect RNG %08X -> host's %08X", at<uint32_t>(0x98AE08), g_ls_rng2);
        at<uint32_t>(0x98AE08) = g_ls_rng2;
        logf("lockstep: guest clock set to the host's %u", g_ls_clock0);
    } else logf("lockstep: no clock from the host; this epoch runs on the guest's own clock");
    g_ls_world = ls_world(g_ls_area);
    logf("lockstep: world %08X (%s), the host's %08X (%s)", g_ls_world, g_ls_area, g_ls_peer_world, g_ls_peer_area);
    if (g_ls_have_clock0 && g_ls_peer_world && g_ls_peer_world != g_ls_world) {
        char a[16]; std::memcpy(a, g_ls_peer_area, 16);
        ls_build_packet(0); ls_send();   // the host learns it from our world id
        ls_refuse(a, g_ls_peer_world);
    }
}
void ls_pre_tick() {
    ls_guest_apply();
    r2_view(false);
    if (g_ls_active && g_kill_who && g_ls_epoch == g_kill_epoch && g_ls_T == g_kill_tick) {
        if (g_kill_who == 1) at<int32_t>(0x16E9950) = -1000;
        else if (auto* q = p2_saved_global(0x16E9950)) { int32_t v = -1000; std::memcpy(q, &v, 4); }
        logf("test: lethal damage to P%d at tick %u", g_kill_who, g_ls_T);
        g_kill_who = 0;
    }
    if (g_ls_active && !g_gear_reqs.empty()) ls_apply_gearloads();
    if (g_ls_active && !g_gives.empty()) ls_apply_gives();
    if (g_ls_active && !g_places.empty()) ls_apply_places();
    if (g_ls_active && g_wp.have && (g_wp.epoch != g_ls_epoch || g_ls_T >= g_wp.tick)) {
        if (g_wp.epoch != g_ls_epoch) logf("warp: '%s' for epoch %u dropped (now epoch %u)", g_wp.area, g_wp.epoch, g_ls_epoch);
        else {
            if (g_ls_T != g_wp.tick) logf("warp: late (tick %u, wanted %u)", g_ls_T, g_wp.tick);
            warp_apply(g_wp.area, g_wp.has_pos ? g_wp.pos : nullptr);
        }
        g_wp_done = g_wp.seq; g_wp.have = false;
    }
    if (g_ls_active && g_dl.have && (g_dl.epoch != g_ls_epoch || g_ls_T >= g_dl.tick)) dl_apply();   // before the pad actor: this tick's capture already uses the new delay
    if (g_ls_active && !g_equips.empty()) ls_apply_equips();
    if (g_ls_active && g_ls_T == kRng2Tick) {
        if (g_ls_role == 1) { g_ls_rng2k = at<uint32_t>(0x98AE08); g_ls_rng2k_have = true; }
        else {
            ULONGLONG t0 = GetTickCount64(), last_send = 0;
            g_ls_flags |= kFlWantRng2k;
            while (!g_hold_on && !g_ls_rng2k_have && !g_ls_off && GetTickCount64() - t0 < 5000) {
                ls_receive();
                ULONGLONG nw = GetTickCount64();
                if (nw - last_send >= 15) { ls_send(); last_send = nw; }
                Sleep(1);
            }
            g_ls_flags &= static_cast<uint8_t>(~kFlWantRng2k);
            if (g_ls_rng2k_have) {
                if (at<uint32_t>(0x98AE08) != g_ls_rng2k) logf("lockstep: effect RNG at tick %u: %08X -> host's %08X", kRng2Tick, at<uint32_t>(0x98AE08), g_ls_rng2k);
                at<uint32_t>(0x98AE08) = g_ls_rng2k;
            } else {
                logf("lockstep: no effect RNG from the host at tick %u", kRng2Tick);
                if (g_session && !g_hold_on) { g_end_pending = SE_NOSIGNAL; g_end_pending_bye = true; }   // "hold 0": this copy keeps its own 0x98AE08, so the copies no longer agree; end the session at the next frame start (session_tick)
            }
        }
    }
    // The effect RNG [0x98AE08] drifts between the copies after the tick-20 hand-over: the guest's
    // P2 draw steps it (camview), view-setup leaks; it is not in the fingerprint, and effect spawns
    // that read it then build different actor lists (Tanker alert 2026-12-11: the guest 43 steps
    // ahead by tick 4202; at 4204 gunfire made L8 50 vs 51 actors, then the copies split for good).
    // Both copies reseed it at the start of every later tick from the host's tick-20 value, the
    // epoch and the tick (config / shared setting "rng2reseed", default on), so whatever a draw or a
    // leak stepped is gone before the next tick's game logic.
    if (g_r2_reseed && g_ls_active && g_ls_T > kRng2Tick && g_ls_rng2k_have) {
        uint32_t x = g_ls_rng2k ^ (g_ls_epoch * 0x85EBCA6Bu) ^ (g_ls_T * 0x9E3779B9u);
        x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
        at<uint32_t>(0x98AE08) = x;
    }
    if (g_ls_active && g_p2cv2_hash && g_ls_T == static_cast<uint32_t>(g_p2cv2_tick)) {
        std::string r = p2_cv2_load();
        logf("p2cv2: %06X %s at tick %u: %s", g_p2cv2_hash, g_p2cv2_path.c_str(), g_ls_T, r.c_str());
    }
    if (g_ls_active && !g_p2_model_label.empty() && g_ls_T == static_cast<uint32_t>(g_p2cv2_tick)) {
        std::string r = model_load(g_p2_model_label);
        if (r == "READY" && tanker_now() && wig_look(g_p2_model_label)) logf("wig at tick %u: %s", g_ls_T, wig_load().c_str());
        logf("model %s at tick %u: %s", g_p2_model_label.c_str(), g_ls_T, r.c_str());
    }
    if (g_ls_active && !g_gear_on.empty()) gear_epoch_tick();   // after P2's look (the same order on both copies)
    if (g_ls_active && (g_ls_T != g_p1_free_T || g_ls_epoch != g_p1_free_epoch)) {   // once per tick
        uint64_t st = at<uint64_t>(0x1552098);
        bool free_now = !(st & 0x2000) && !(st & (1ULL << 41)) && !(at<uint32_t>(0x167D734) & 0x103) && at<uint32_t>(0x1540058) == 0;
        g_p1_free_ticks = free_now ? std::min(g_p1_free_ticks + 1, 1 << 20) : 0;
        g_p1_free_T = g_ls_T; g_p1_free_epoch = g_ls_epoch;
    }
    if (g_ls_active && g_ls_T == static_cast<uint32_t>(g_ls_spawn_tick) && !g_p2 && !g_entry_held) {
        if (scene_active()) { g_scene_held = true; logf("scene: scripted input on pad 0: P2's spawn held back at tick %u", g_ls_T); }
        else if (g_spawn_wait && g_p1_free_ticks < 20) {
            g_entry_held = true;
            logf("spawnwait: P1 is not free yet at tick %u (status %llX, pad flags %X): P2's spawn waits", g_ls_T,
                 static_cast<unsigned long long>(at<uint64_t>(0x1552098)), at<uint32_t>(0x167D734));
        }
        else lockstep_spawn_p2("epoch");
    }
    if (g_ls_active && g_entry_held && !g_p2 && !g_scene_held &&
        (g_p1_free_ticks >= 20 || g_ls_T >= static_cast<uint32_t>(g_ls_spawn_tick) + 900)) {
        g_entry_held = false;
        if (scene_active()) { g_scene_held = true; logf("spawnwait: a scripted scene runs at tick %u: P2 is built after it", g_ls_T); }
        else {
            logf("spawnwait: %s at tick %u", g_p1_free_ticks >= 20 ? "P1 is free" : "gave up waiting (900 ticks)", g_ls_T);
            lockstep_spawn_p2(g_p1_free_ticks >= 20 ? "after P1's walk-in" : "walk-in timeout");
        }
    }
    if (g_ls_active) { p2_model_switch_tick(); scene_tick(); }
}

// Can tick g_ls_T run now? (pure: no side effects)
bool ls_ready(const char** why) {
    if (!g_hold_on || !g_ls_active || g_ls_off || g_ls_dead || g_sock == INVALID_SOCKET) return true;
    uint32_t T = g_ls_T;
    if (g_holdtest_left > 0) { *why = "TEST"; return false; }
    if (g_ls_role == 2 && !g_ls_have_clock0 && !g_clock0_gaveup) { *why = "CLOCK0"; return false; }
    if (g_ls_role == 2 && T == kRng2Tick && !g_ls_rng2k_have && !g_rng2k_gaveup) { *why = "RNG2K"; return false; }
    if (T >= static_cast<uint32_t>(peer_first())) {   // the guest with host delay 0: from tick 0 (the host's tick-T input comes with its tick-T sound sample)
        const InSlot& r = g_ls_remote[T % kRing];
        if (!(r.have && r.epoch == g_ls_epoch && r.tick == T)) { *why = "INPUT"; return false; }
    }
    if (g_ls_role == 2 && g_snd_sync) {
        const SndSlot& x = g_snd_remote[T % kRing];
        if (!(x.have && x.epoch == g_ls_epoch && x.tick == T)) { *why = "SOUND"; return false; }
    }
    return true;
}
// A hold ends: count it; after the notice threshold, a toast in sessions and the notice goes off.
void hold_notice_end(uint64_t now, uint64_t held);
void hold_end() {
    if (!g_hold_since) return;
    uint64_t now = GetTickCount64(), held = now - g_hold_since;
    ++g_ls_stalls; g_ls_stall_ms += held; g_hold_since = 0; g_reason_since = 0;
    g_ls_flags &= static_cast<uint8_t>(~(kFlHeld | kFlWantClock0 | kFlWantRng2k));
    hold_notice_end(now, held);
}
// The hold decision for this frame: true = held (return before anything else runs).
bool ls_hold_frame() {
    if (!g_hold_on) return false;
    // test knob: hold a random tick for 1..max frames (the mod's own random numbers)
    if (g_holdtest_pct > 0 && g_ls_active && (g_holdtest_tick != g_ls_T || g_holdtest_epoch != g_ls_epoch)) {
        g_holdtest_tick = g_ls_T; g_holdtest_epoch = g_ls_epoch;
        if (static_cast<int>(holdtest_rand() % 100) < g_holdtest_pct) g_holdtest_left = 1 + static_cast<int>(holdtest_rand() % static_cast<uint32_t>(std::max(1, g_holdtest_max)));
    }
    const char* why = "";
    lat_want();
    if (ls_ready(&why)) { lat_ready(); hold_end(); return false; }
    if (std::strcmp(why, "TEST") != 0) {   // a short spin first: the data is often a millisecond away
        ULONGLONG t0 = GetTickCount64();
        while (GetTickCount64() - t0 < static_cast<ULONGLONG>(g_holdspin_ms)) {
            ls_receive();
            if (ls_ready(&why)) { lat_ready(); hold_end(); return false; }
            Sleep(1);
        }
    }
    ULONGLONG now = GetTickCount64();
    if (!g_hold_since) { g_hold_since = now; ++g_hold_count; ++g_holds_by[hold_reason_idx(why)]; }
    // adaptive guest delay: an INPUT hold with the peer silent for 150 ms, or one longer than 750 ms, is an
    // outage (or a stalled peer), not latency a bigger delay would cover
    if (std::strcmp(why, "INPUT") == 0 && ((g_peer_last_rx && now > g_peer_last_rx && now - g_peer_last_rx > 150) || now - g_hold_since > 750)) g_dl_outage_ms = now;
    if (!g_reason_since || std::strcmp(why, g_hold_reason) != 0) g_reason_since = now;   // a new reason gets its own budget
    g_hold_reason = why;
    ++g_hold_frames; ++g_hold_frames_by[hold_reason_idx(why)];
    if (std::strcmp(why, "TEST") == 0) { if (--g_holdtest_left <= 0) { g_holdtest_left = 0; g_reason_since = 0; } return true; }
    g_ls_flags |= kFlHeld;
    if (std::strcmp(why, "CLOCK0") == 0) g_ls_flags |= kFlWantClock0;
    if (std::strcmp(why, "RNG2K") == 0) g_ls_flags |= kFlWantRng2k;
    if (now - g_hold_tx >= 15) { ls_send(); g_hold_tx = now; }
    // Config-mode limits as before. Lobby sessions have none of them: a hold lasts until the data
    // arrives or the session ends (session_tick: 20 s without a packet, 120 s without progress).
    ULONGLONG held = now - g_reason_since;
    if (g_session) {}
    else if (std::strcmp(why, "CLOCK0") == 0 && held > 300000) { g_clock0_gaveup = true; logf("lockstep: no clock from the host after 300 s"); }
    else if (std::strcmp(why, "RNG2K") == 0 && held > 5000) { g_rng2k_gaveup = true; logf("lockstep: no effect RNG from the host at tick %u", kRng2Tick); }
    else if ((std::strcmp(why, "INPUT") == 0 || std::strcmp(why, "SOUND") == 0) && held > (!g_ls_remote_any ? 300000u : 10000u)) {
        g_ls_dead = true;
        logf("lockstep: no %s from the peer for %llu s at tick %u; continuing alone", why[0] == 'I' ? "input" : "sound state", held / 1000, g_ls_T);
    }
    if (at<uint32_t>(0x8526DC) == 0) Sleep(1);   // the frame limiter is off: do not spin
    return true;
}
// ---- lobby sessions: heartbeat, timeouts, the clean end, the hold notice ----------------------------
// Everything here acts only while g_session (a lobby session). Config-mode lockstep ("lockstep
// host|guest" in mgs2coop_net.txt) never sets it and keeps the limits in ls_hold_frame; it only gets
// the notice data (ls.state, log lines).
// Heartbeat: in game (lobby state 0 or 4, in an epoch or between epochs, held frames included) each
// copy sends LP_STATUS every 250 ms from hooked_frame: seq = epoch, proc = session nonce, arg[0] =
// flags (1 in an epoch, 2 held), arg[1] = hold reason, arg[2] = lobby state, blk6 = tick, blk158a =
// frame counter (g_frames), text = area. In game, lobby packets reach lobby_handle through the one
// reader (ls_receive), and while a game is starting through lobby_pump (host) and idle_follow (guest).
// Timeouts, checked at the start of every frame in game (held frames too):
// - no valid packet from the peer for 20 s: NO SIGNAL;
// - no progress for 120 s: NO PROGRESS. Progress is the peer's frame counter (STATUS) or its live
//   lockstep tick moving. A peer that reports itself held is waiting for this copy, so then this
//   copy's own frames count as well: a long cutscene, load or codec call on one copy between epochs
//   keeps the session (the waiting copy sees the other's frames move, the other sees a peer that
//   waits for it while its own frames move); two copies waiting for each other, or a peer that runs
//   frames but never gets past a held tick, do not. Idle players, the pause / item / weapon menus
//   and codec calls run ticks, so they are progress (this is not an idle timer);
// - "connection refused" with no valid packet for 3 s: CLOSED.
// On the title the lobby keeps its own rules (lobby_pump: 10 s silence, 3 s refused).
// Every end goes through session_end at a frame start (a BYE that arrives inside the pass, e.g. read
// by ls_pads, is only noted), so lockstep never stops in the middle of a tick on this copy.
uint64_t g_status_last = 0, g_bye_last = 0;
bool g_quit_seen = false;
bool g_p2_remove_pending = false, g_ft_restore = false;
std::string g_end_msg, g_end_msg2, g_end_reason; uint64_t g_end_until = 0, g_end_ms = 0, g_session_ends = 0;
uint64_t g_stall_until = 0, g_stall_arm = 0, g_stall_frames = 0;   // test knob ls.stall
uint32_t session_new_nonce() {
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    uint32_t n = fnv(&q, sizeof q) ^ (GetCurrentProcessId() * 0x9E3779B1u) ^ static_cast<uint32_t>(GetTickCount64());
    return n ? n : 1;
}
uint16_t hold_reason_code(const char* r) {
    static const char* const k[] = {"CLOCK0", "RNG2K", "INPUT", "SOUND", "TEST"};
    for (int i = 0; i < 5; ++i) if (std::strcmp(r, k[i]) == 0) return static_cast<uint16_t>(i + 1);
    return 0;
}
void session_send_status() {
    if (g_sock == INVALID_SOCKET) return;
    LobbyPacket p{}; p.magic = kLobbyMagic; p.type = LP_STATUS; p.proto = kLobbyProto; p.build = lobby_build();
    p.seq = static_cast<int32_t>(g_ls_epoch); p.proc = static_cast<int32_t>(g_session_nonce);
    p.arg[0] = static_cast<int16_t>((g_ls_active ? 1 : 0) | (g_hold_since ? 2 : 0));
    p.arg[1] = static_cast<int16_t>(g_hold_since ? hold_reason_code(g_hold_reason) : 0);
    p.arg[2] = static_cast<int16_t>(g_lobby_state);
    p.blk6 = g_ls_T; p.blk158a = static_cast<uint32_t>(g_frames);
    if (auto* blk = state_block()) std::memcpy(p.text, blk + 0x2C, 15);
    net_tx(&p, sizeof p);
    ++g_status_tx;
}
void session_send_bye() { lobby_send(LP_BYE); ++g_bye_tx; }
// STATUS and BYE (lobby_handle, after the sync messages): only the peer's, only with this session's nonce.
bool session_handle(const LobbyPacket& p, bool from_peer) {
    if (p.type != LP_STATUS && p.type != LP_BYE) return false;
    if (!g_session) return p.type == LP_STATUS;   // a BYE outside a session: the lobby's own handling
    if (!from_peer) return true;
    // a guest that left before our WELCOME reached it sends nonce 0 (lobby_start); the host still on the title accepts it
    if (static_cast<uint32_t>(p.proc) != g_session_nonce && !(p.type == LP_BYE && p.proc == 0 && g_lobby_state == 3 && g_ls_role == 1)) {
        if (g_session_stale_rx++ < 5) logf("session: ignored a %s of another session (nonce %08X, this one %08X)", p.type == LP_BYE ? "BYE" : "STATUS", static_cast<uint32_t>(p.proc), g_session_nonce);
        return true;
    }
    uint64_t now = GetTickCount64();
    if (p.type == LP_STATUS) {
        PeerStatus& st = g_peer_status;
        uint32_t frames = p.blk158a;
        if (!st.have || static_cast<int32_t>(frames - st.frames) > 0) { g_peer_progress_ms = now; st.frames = frames; }
        st.epoch = static_cast<uint32_t>(p.seq); st.tick = p.blk6;
        st.flags = static_cast<uint16_t>(p.arg[0]); st.reason = static_cast<uint16_t>(p.arg[1]); st.lobby = static_cast<uint16_t>(p.arg[2]);
        std::memcpy(st.area, p.text, 15); st.area[15] = 0;
        st.ms = now; st.have = true; ++g_status_rx;
        return true;
    }
    ++g_bye_rx;
    if (g_lobby_state >= 1 && g_lobby_state <= 3) return false;   // on the title: lobby_leave (lobby_handle's LP_BYE)
    if (!g_end_pending && g_rj.flight && g_ls_role == 2) {   // the host ended a rejoin before lockstep resumed (its flight failed)
        g_rjs.last_fail = "THE HOST ENDED THE REJOIN"; ++g_rjs.fails;
        g_end_pending = SE_REJOIN; g_end_pending_bye = false; logf("rejoin: failed (BYE from the host while loading)");
    }
    if (!g_end_pending) { g_end_pending = SE_LEFT; g_end_pending_bye = false; logf("session: BYE from the peer (epoch %u tick %u)", g_ls_epoch, g_ls_T); }
    return true;
}
// Time without progress (see above).
uint64_t session_stuck_ms(uint64_t now) {
    uint64_t peer = now > g_peer_progress_ms ? now - g_peer_progress_ms : 0, self = now > g_self_progress_ms ? now - g_self_progress_ms : 0;   // stamps can be a little later than now (set from another clock read this frame)
    bool peer_waits = g_peer_status.have && now - g_peer_status.ms < 1500 && (g_peer_status.flags & 2);
    return peer_waits ? std::min(peer, self) : peer;
}
// The game is closing: the quit flag byte [[[0x722118]]+0xC] that 0x00F970 returns (0xF970-0xF97E);
// the main loop exits right after it (0xC4D6-0xC4DD), so there is no time for a BYE burst.
bool quit_requested() {
    auto* ctx = at<unsigned char*>(0x722118);
    auto* os = ctx ? *reinterpret_cast<unsigned char**>(ctx) : nullptr;
    return os && os[0xC] != 0;
}
// The game window: HWND at [[[0x722118]]+0x50] (stored at 0x41CB1-0x41CBB after CreateWindowExA 0x41CAB).
HWND game_hwnd() {
    auto* ctx = at<unsigned char*>(0x722118);
    auto* os = ctx ? *reinterpret_cast<unsigned char**>(ctx) : nullptr;
    return os ? *reinterpret_cast<HWND*>(os + 0x50) : nullptr;
}

// Notice v1 (nothing drawn on held frames; see the stage 2 plan): from 750 ms of hold, the reason
// and (in sessions) the seconds left go to ls.state and the log (a line when it starts, when the
// reason changes and when it ends) and, in sessions, to the window title. The window belongs to the
// WinMain thread, which keeps pumping messages (0xC570-0xC5C0); SendMessageTimeout with
// SMTO_ABORTIFHUNG keeps this thread from waiting more than 50 ms in any case, and its strings are
// static (a message that times out may still be read later). After the hold a toast says how long it was.
bool g_notice_on = false; std::string g_notice; const char* g_notice_reason = ""; int g_notice_countdown = -1;
uint64_t g_notice_since = 0, g_title_tx = 0, g_notices = 0; bool g_title_saved = false, g_title_dirty = false, g_title_changed = false;
wchar_t g_title_orig[256], g_title_buf[256];
void title_send(const wchar_t* t) {
    HWND h = game_hwnd();
    if (!h) return;
    DWORD_PTR r = 0;
    SendMessageTimeoutW(h, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(t), SMTO_ABORTIFHUNG, 50, &r);
}
void title_restore() {
    if (!g_title_changed) return;
    g_title_changed = false; g_title_dirty = false;
    title_send(g_title_orig);
}
void title_push(uint64_t now) {
    if (!g_title_dirty || now - g_title_tx < 250) return;
    HWND h = game_hwnd();
    if (!h) { g_title_dirty = false; return; }
    if (!g_title_saved) {
        DWORD_PTR r = 0;
        if (!SendMessageTimeoutW(h, WM_GETTEXT, 256, reinterpret_cast<LPARAM>(g_title_orig), SMTO_ABORTIFHUNG, 50, &r) || r == 0) { g_title_dirty = false; return; }   // no title to put back: leave it alone
        g_title_orig[255] = 0; g_title_saved = true;
    }
    std::swprintf(g_title_buf, 256, L"%ls - %hs", g_title_orig, g_notice.c_str());
    title_send(g_title_buf);
    g_title_tx = now; g_title_dirty = false; g_title_changed = true;
}
const char* notice_reason(uint64_t now) {
    if (now > g_peer_last_rx && now - g_peer_last_rx >= 750) return "NO SIGNAL";
    const PeerStatus& st = g_peer_status;
    if (st.have && now - st.ms <= 1000 && (!(st.flags & 1) || st.epoch < g_ls_epoch)) return "PEER LOADING";
    return "PEER STUCK";
}
void notice_off(uint64_t now) {
    if (!g_notice_on) return;
    logf("notice: off after %llu ms", static_cast<unsigned long long>(now - g_notice_since));
    g_notice_on = false; g_notice.clear(); g_notice_reason = ""; g_notice_countdown = -1;
    title_restore();
}
void notice_update(uint64_t now) {
    if (!(g_hold_since && now - g_hold_since >= static_cast<uint64_t>(g_notice_ms))) { notice_off(now); return; }
    const char* why = notice_reason(now);
    int cd = -1;
    if (g_session) {   // the countdown of the rule that matches the reason (loading is not timed)
        int64_t left = -1;
        if (std::strcmp(why, "NO SIGNAL") == 0) left = static_cast<int64_t>(g_to_silence) - static_cast<int64_t>(now - g_peer_last_rx);
        else if (std::strcmp(why, "PEER STUCK") == 0) left = static_cast<int64_t>(g_to_stuck) - static_cast<int64_t>(session_stuck_ms(now));
        if (left >= 0) cd = static_cast<int>((left + 999) / 1000);
    }
    char b[96];
    int n = std::snprintf(b, sizeof b, "%s - %s", g_ls_role == 2 ? "WAITING FOR THE HOST" : "WAITING FOR PLAYER 2", why);
    if (cd >= 0 && n > 0) std::snprintf(b + n, sizeof b - n, " - %d S", cd);
    if (!g_notice_on) {
        g_notice_on = true; g_notice_since = g_hold_since; ++g_notices;
        logf("notice: %s (held for %s, %llu ms, epoch %u tick %u)", b, g_hold_reason, static_cast<unsigned long long>(now - g_hold_since), g_ls_epoch, g_ls_T);
    } else if (std::strcmp(why, g_notice_reason) != 0) logf("notice: reason now %s (held %llu ms)", why, static_cast<unsigned long long>(now - g_hold_since));
    g_notice_reason = why; g_notice_countdown = cd;
    if (g_notice != b) { g_notice = b; g_title_dirty = g_session; }
    title_push(now);
}
void hold_notice_end(uint64_t now, uint64_t held) {
    if (held < static_cast<uint64_t>(g_notice_ms)) return;
    if (g_session) {
        char b[64]; std::snprintf(b, sizeof b, "WAITED %.1f S FOR %s", held / 1000.0, g_ls_role == 2 ? "THE HOST" : "PLAYER 2");
        toast(b);
    }
    notice_off(now);
}

// ---- notice v2: the hold banner (render only, this copy's screen) ----------------------------------
// On held frames nothing is drawn or presented (hooked_frame returns before the pass), so the screen
// keeps its last image. While the notice is on (g_notice_on: held for g_notice_ms, 750 ms by default)
// in a lobby session, the notice text goes on a dark band across the middle of the back buffer and
// is presented about 4 times a second, from the hold point in hooked_frame (MGS2MAIN, the thread
// that presents, between passes). Each copy draws its own; the peer is not told.
// - The swap chain is the game's own: renderer [0x13D5280] (the object 0xE6E2 passes to the Present
//   wrapper 0x42A40), +0x2B0 (loaded at 0x42A83). With [+0x6A8] set the wrapper skips Present
//   (0x42A64): no banner then. No hook: MGSHDFix's mid hook sits on the Present call 0x42A98 (its
//   pattern overlaps 0x42A98..0x42A9D: chk.py), so the banner's Presents do not run its effects; the
//   RE bridge's Present hook (bot_io.cpp hooked_present) does see them, so game.screenshot works
//   during a hold and shows the banner.
// - The first time in a hold the back buffer is copied into g_bn.keep: the last frame the game
//   finished (whether that is the one on screen or the one its next Present would show is
//   UNVERIFIED; under DXVK buffer 0 is one image that keeps its content across Presents, also
//   UNVERIFIED here, and nothing below relies on it). Each refresh copies keep back into the back
//   buffer, copies the band texture over the middle and calls Present(1, 0) like the game (a changed
//   sync interval can make DXVK rebuild its swap chain). On the first frame that is not held, before
//   the pass, keep goes back into the back buffer, so the game's next Present shows its own frame, and
//   every resource is released (nothing is kept across holds, so ResizeBuffers or a new device never
//   meets a reference of ours).
// - Only copies (CopyResource, CopySubresourceRegion, UpdateSubresource) and Present: no render
//   target, viewport, shader, sampler or blend state is set, so the pipeline the game left is
//   untouched.
// - The text is drawn on the CPU with the mod's own 5x7 glyphs, over the frame under the band
//   darkened to 30% (one staging read per hold; a flat dark band if that read fails).
// - Anything unexpected (no swap chain, a multisampled or other-format back buffer, a size or format
//   change, a failed call) stops the banner for the rest of the hold; a removed / reset device stops
//   it for the run. Notice v1 (ls.state, window title, log, the toast after) is the same either way.
// No game memory is written (reads: 0x13D5280, +0x2B0, +0x6A8). "holdbanner 0" in mgs2coop_net.txt
// (or the bridge's session.banner {on: false}) turns it off.
bool g_banner_on = true, g_banner_dead = false;
struct Banner {
    bool active = false, failed = false, shown = false, warned = false;   // warned: a passing failure this hold (logged once)
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D* keep = nullptr; ID3D11Texture2D* band = nullptr;
    UINT w = 0, h = 0, y0 = 0, bh = 0, scale = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    std::vector<uint32_t> under, px;   // the darkened frame under the band; the band with the text
    std::string text; uint64_t last = 0, retry = 0, presents = 0;   // retry: after a passing failure, not before this tick count
};
Banner g_bn;
uint64_t g_banner_presents = 0, g_banner_holds = 0, g_banner_fails = 0; double g_banner_us = 0; std::string g_banner_state = "idle";
// The mod's own glyphs: 7 rows of 5 ('#' lit). Letters, digits and the punctuation the notices,
// toasts and chat use; anything else is a blank.
struct Glyph { char c; const char* rows; };
const Glyph kGlyphs[] = {
    {'A', ".###." "#...#" "#...#" "#####" "#...#" "#...#" "#...#"}, {'B', "####." "#...#" "#...#" "####." "#...#" "#...#" "####."},
    {'C', ".###." "#...#" "#...." "#...." "#...." "#...#" ".###."}, {'D', "####." "#...#" "#...#" "#...#" "#...#" "#...#" "####."},
    {'E', "#####" "#...." "#...." "####." "#...." "#...." "#####"}, {'F', "#####" "#...." "#...." "####." "#...." "#...." "#...."},
    {'G', ".###." "#...#" "#...." "#.###" "#...#" "#...#" ".####"}, {'H', "#...#" "#...#" "#...#" "#####" "#...#" "#...#" "#...#"},
    {'I', ".###." "..#.." "..#.." "..#.." "..#.." "..#.." ".###."}, {'J', "..###" "...#." "...#." "...#." "...#." "#..#." ".##.."},
    {'K', "#...#" "#..#." "#.#.." "##..." "#.#.." "#..#." "#...#"}, {'L', "#...." "#...." "#...." "#...." "#...." "#...." "#####"},
    {'M', "#...#" "##.##" "#.#.#" "#.#.#" "#...#" "#...#" "#...#"}, {'N', "#...#" "#...#" "##..#" "#.#.#" "#..##" "#...#" "#...#"},
    {'O', ".###." "#...#" "#...#" "#...#" "#...#" "#...#" ".###."}, {'P', "####." "#...#" "#...#" "####." "#...." "#...." "#...."},
    {'Q', ".###." "#...#" "#...#" "#...#" "#.#.#" "#..#." ".##.#"}, {'R', "####." "#...#" "#...#" "####." "#.#.." "#..#." "#...#"},
    {'S', ".####" "#...." "#...." ".###." "....#" "....#" "####."}, {'T', "#####" "..#.." "..#.." "..#.." "..#.." "..#.." "..#.."},
    {'U', "#...#" "#...#" "#...#" "#...#" "#...#" "#...#" ".###."}, {'V', "#...#" "#...#" "#...#" "#...#" "#...#" ".#.#." "..#.."},
    {'W', "#...#" "#...#" "#...#" "#.#.#" "#.#.#" "#.#.#" ".#.#."}, {'X', "#...#" "#...#" ".#.#." "..#.." ".#.#." "#...#" "#...#"},
    {'Y', "#...#" "#...#" ".#.#." "..#.." "..#.." "..#.." "..#.."}, {'Z', "#####" "....#" "...#." "..#.." ".#..." "#...." "#####"},
    {'0', ".###." "#...#" "#..##" "#.#.#" "##..#" "#...#" ".###."}, {'1', "..#.." ".##.." "..#.." "..#.." "..#.." "..#.." ".###."},
    {'2', ".###." "#...#" "....#" "...#." "..#.." ".#..." "#####"}, {'3', "#####" "...#." "..#.." "...#." "....#" "#...#" ".###."},
    {'4', "...#." "..##." ".#.#." "#..#." "#####" "...#." "...#."}, {'5', "#####" "#...." "####." "....#" "....#" "#...#" ".###."},
    {'6', "..##." ".#..." "#...." "####." "#...#" "#...#" ".###."}, {'7', "#####" "....#" "...#." "..#.." ".#..." ".#..." ".#..."},
    {'8', ".###." "#...#" "#...#" ".###." "#...#" "#...#" ".###."}, {'9', ".###." "#...#" "#...#" ".####" "....#" "...#." ".##.."},
    {'-', "....." "....." "....." ".###." "....." "....." "....."}, {'.', "....." "....." "....." "....." "....." ".##.." ".##.."},
    {':', "....." ".##.." ".##.." "....." ".##.." ".##.." "....."}, {',', "....." "....." "....." "....." ".##.." "..#.." ".#..."},
    {'!', "..#.." "..#.." "..#.." "..#.." "..#.." "....." "..#.."}, {'?', ".###." "#...#" "....#" "...#." "..#.." "....." "..#.."},
    {'\'', "..#.." "..#.." ".#..." "....." "....." "....." "....."}, {'/', "....#" "....#" "...#." "..#.." ".#..." "#...." "#...."},
    {'(', "...#." "..#.." ".#..." ".#..." ".#..." "..#.." "...#."}, {')', ".#..." "..#.." "...#." "...#." "...#." "..#.." ".#..."},
    {'+', "....." "..#.." "..#.." "#####" "..#.." "..#.." "....."},
};
const char* glyph_rows(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    for (const Glyph& g : kGlyphs) if (g.c == c) return g.rows;
    return nullptr;
}
// Back-buffer formats the band is made in (the bot_io.cpp screenshot set, without the 64-bit ones).
bool banner_format_ok(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_UNORM || f == DXGI_FORMAT_R10G10B10A2_UNORM;
}
uint32_t banner_pack(DXGI_FORMAT f, uint32_t r, uint32_t g, uint32_t b) {
    if (f == DXGI_FORMAT_R10G10B10A2_UNORM) return (r * 1023 / 255) | (g * 1023 / 255) << 10 | (b * 1023 / 255) << 20 | 3u << 30;
    if (f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) return r | g << 8 | b << 16 | 0xFFu << 24;
    return b | g << 8 | r << 16 | 0xFFu << 24;
}
uint32_t banner_dim(DXGI_FORMAT f, uint32_t v) {   // 30% of each colour channel, alpha opaque (channel order does not matter)
    if (f == DXGI_FORMAT_R10G10B10A2_UNORM) {
        uint32_t o = 3u << 30;
        for (int s = 0; s < 30; s += 10) o |= (((v >> s) & 0x3FF) * 3 / 10) << s;
        return o;
    }
    uint32_t o = 0xFFu << 24;
    for (int s = 0; s < 24; s += 8) o |= (((v >> s) & 0xFF) * 3 / 10) << s;
    return o;
}
// The game's swap chain, or null (no renderer yet, or the wrapper would skip Present). No reference.
IDXGISwapChain* banner_swapchain() {
    auto* r = at<unsigned char*>(0x13D5280);
    if (!r || r[0x6A8]) return nullptr;
    return *reinterpret_cast<IDXGISwapChain**>(r + 0x2B0);
}
ID3D11Texture2D* banner_backbuffer(IDXGISwapChain* sc) {   // one reference: release it in the same frame
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb)))) return nullptr;
    return bb;
}
void banner_free() {
    if (g_bn.band) g_bn.band->Release();
    if (g_bn.keep) g_bn.keep->Release();
    if (g_bn.ctx) g_bn.ctx->Release();
    if (g_bn.dev) g_bn.dev->Release();
    g_bn = Banner{};
}
// First refresh of a hold: keep the frame, size the band (scale: 4 at 720p, 6 at 1080p), make its
// texture and read the frame under it once.
bool banner_begin(IDXGISwapChain* sc, const char*& why) {
    ID3D11Texture2D* bb = banner_backbuffer(sc);
    if (!bb) { why = "no back buffer"; return false; }
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    bool ok = false;
    if (d.SampleDesc.Count > 1) why = "multisampled back buffer";
    else if (!banner_format_ok(d.Format)) why = "back buffer format";
    else if (d.Width < 64 || d.Height < 64) why = "back buffer too small";
    else {
        Banner& b = g_bn;
        bb->GetDevice(&b.dev);
        b.dev->GetImmediateContext(&b.ctx);
        b.w = d.Width; b.h = d.Height; b.fmt = d.Format;
        b.scale = std::max<UINT>(2, d.Height / 180);
        b.bh = 23 * b.scale;   // 2s margin, two 10s lines (7 rows + 3 gap), 1s margin
        b.y0 = (d.Height - b.bh) / 2;
        D3D11_TEXTURE2D_DESC k = d;
        k.MipLevels = 1; k.ArraySize = 1; k.Usage = D3D11_USAGE_DEFAULT; k.BindFlags = 0; k.CPUAccessFlags = 0; k.MiscFlags = 0;
        D3D11_TEXTURE2D_DESC n = k; n.Height = b.bh;
        if (FAILED(b.dev->CreateTexture2D(&k, nullptr, &b.keep)) || FAILED(b.dev->CreateTexture2D(&n, nullptr, &b.band))) why = "texture";
        else {
            b.ctx->CopyResource(b.keep, bb);
            b.under.assign(static_cast<size_t>(b.w) * b.bh, banner_pack(b.fmt, 10, 10, 12));
            D3D11_TEXTURE2D_DESC sd = n; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* st = nullptr;
            if (SUCCEEDED(b.dev->CreateTexture2D(&sd, nullptr, &st))) {
                D3D11_BOX box{0, b.y0, 0, b.w, b.y0 + b.bh, 1};
                b.ctx->CopySubresourceRegion(st, 0, 0, 0, 0, b.keep, 0, &box);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(b.ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
                    for (UINT y = 0; y < b.bh; ++y) {
                        const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const unsigned char*>(m.pData) + static_cast<size_t>(y) * m.RowPitch);
                        for (UINT x = 0; x < b.w; ++x) b.under[static_cast<size_t>(y) * b.w + x] = banner_dim(b.fmt, row[x]);
                    }
                    b.ctx->Unmap(st, 0);
                }
                st->Release();
            }
            ok = true;
        }
    }
    bb->Release();
    return ok;
}
// One line, centred, at band row y; a long line gets a smaller scale (centred in its row).
void banner_line(const std::string& t, UINT y, uint32_t c) {
    Banner& b = g_bn;
    UINT n = static_cast<UINT>(t.size());
    if (!n) return;
    UINT s = std::min<UINT>(b.scale, (b.w - 16) / (6 * n));
    if (!s) return;
    UINT x0 = (b.w - (6 * n - 1) * s) / 2, yy = y + (b.scale - s) * 7 / 2;
    for (UINT i = 0; i < n; ++i) {
        const char* rows = glyph_rows(t[i]);
        if (!rows) continue;
        for (UINT ry = 0; ry < 7; ++ry)
            for (UINT rx = 0; rx < 5; ++rx) {
                if (rows[ry * 5 + rx] != '#') continue;
                UINT px = x0 + (i * 6 + rx) * s, py = yy + ry * s;
                for (UINT dy = 0; dy < s; ++dy)
                    for (UINT dx = 0; dx < s; ++dx) b.px[static_cast<size_t>(py + dy) * b.w + px + dx] = c;
            }
    }
}
// The band for a notice: "WAITING FOR PLAYER 2 - NO SIGNAL - 17 S" -> "WAITING FOR PLAYER 2" over
// "NO SIGNAL - 17 S" (split at the first " - "), a thin amber edge above and below.
void banner_draw(const std::string& text) {
    Banner& b = g_bn;
    b.px = b.under;
    UINT edge = std::max<UINT>(1, b.scale / 2);
    uint32_t ec = banner_pack(b.fmt, 150, 115, 40);
    for (UINT y = 0; y < edge; ++y)
        for (UINT x = 0; x < b.w; ++x) { b.px[static_cast<size_t>(y) * b.w + x] = ec; b.px[static_cast<size_t>(b.bh - 1 - y) * b.w + x] = ec; }
    size_t k = text.find(" - ");
    std::string l1 = k == std::string::npos ? text : text.substr(0, k), l2 = k == std::string::npos ? "" : text.substr(k + 3);
    banner_line(l1, 2 * b.scale, banner_pack(b.fmt, 235, 235, 225));
    banner_line(l2, 12 * b.scale, banner_pack(b.fmt, 255, 190, 60));
}
void banner_release();   // below
// Held frames (hooked_frame, after ls_hold_frame said held): refresh every 250 ms or when the text changes.
// - Switched off mid-hold (session.banner {on:false}) or device lost: the clean frame back on screen once, free all.
// - A passing failure (no swap chain / back buffer, back buffer changed, Present failed): retry after 250 ms, so
//   a band already on screen gets its countdown back (or the clean frame at the hold end); logged once per hold.
// - A lasting one (format, multisampled, too small, texture, device lost): skip the rest of the hold.
void banner_held() {
    if (!g_banner_on || g_banner_dead) {
        if (g_bn.active || g_bn.failed || g_bn.warned) {
            bool show = g_bn.shown && !g_banner_dead;
            banner_release();   // copies the kept frame back (size / format checked), frees
            if (show) if (IDXGISwapChain* sc = banner_swapchain()) { sc->Present(1, 0); ++g_banner_presents; }
        }
        return;
    }
    if (!g_session || !g_notice_on || g_notice.empty() || g_bn.failed) return;
    uint64_t now = GetTickCount64();
    if (now < g_bn.retry) return;
    if (g_bn.active && g_notice == g_bn.text && now - g_bn.last < 250) return;
    LARGE_INTEGER q0, q1, qf; QueryPerformanceCounter(&q0);
    Banner& b = g_bn;
    const char* why = nullptr;
    bool lasting = false;
    IDXGISwapChain* sc = banner_swapchain();
    if (!sc) why = "no swap chain";
    else if (!b.active) {
        if (banner_begin(sc, why)) {
            b.active = true; ++g_banner_holds;
            logf("banner: on (%ux%u format %d, scale %u, band y %u..%u)", b.w, b.h, static_cast<int>(b.fmt), b.scale, b.y0, b.y0 + b.bh);
        } else lasting = std::strcmp(why, "no back buffer") != 0;
    }
    if (!why) {
        ID3D11Texture2D* bb = banner_backbuffer(sc);
        D3D11_TEXTURE2D_DESC d{};
        if (bb) bb->GetDesc(&d);
        if (!bb) why = "no back buffer";
        else if (d.Width != b.w || d.Height != b.h || d.Format != b.fmt || d.SampleDesc.Count > 1) why = "back buffer changed";
        else {
            if (g_notice != b.text) {
                banner_draw(g_notice);
                b.ctx->UpdateSubresource(b.band, 0, nullptr, b.px.data(), b.w * 4, 0);
                b.text = g_notice;
            }
            b.ctx->CopyResource(bb, b.keep);
            b.ctx->CopySubresourceRegion(bb, 0, 0, b.y0, 0, b.band, 0, nullptr);
            b.shown = true;
        }
        if (bb) bb->Release();
        if (!why) {
            HRESULT hr = sc->Present(1, 0);
            ++b.presents; ++g_banner_presents;
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) { g_banner_dead = true; lasting = true; why = "device lost"; }
            else if (FAILED(hr)) why = "present failed";
        }
    }
    b.last = now;
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
    g_banner_us = static_cast<double>(q1.QuadPart - q0.QuadPart) * 1e6 / static_cast<double>(qf.QuadPart);
    if (why) {
        ++g_banner_fails; g_banner_state = why;
        if (lasting) {
            b.failed = true;
            logf("banner: skipped for this hold (%s)%s", why, g_banner_dead ? "; off for the run" : "");
        } else {
            b.retry = now + 250;
            if (!b.warned) logf("banner: %s, retrying every 250 ms this hold", why);
            b.warned = true;
        }
    } else g_banner_state = "shown";
}
// Every frame that is not held (hooked_frame, before the pass): give the game its frame back, free all.
void banner_release() {
    if (!g_bn.active && !g_bn.failed && !g_bn.warned) return;
    Banner& b = g_bn;
    if (b.shown && !g_banner_dead) {
        IDXGISwapChain* sc = banner_swapchain();
        if (ID3D11Texture2D* bb = sc ? banner_backbuffer(sc) : nullptr) {
            D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
            if (d.Width == b.w && d.Height == b.h && d.Format == b.fmt) b.ctx->CopyResource(bb, b.keep);   // else the game redraws a resized buffer anyway
            bb->Release();
        }
    }
    if (b.active) logf("banner: off after %llu presents", static_cast<unsigned long long>(b.presents));
    if (g_banner_state == "shown") g_banner_state = "idle";   // a failure reason stays readable after the hold
    banner_free();
}

// ---- rejoin after a dropped session -----------------------------------------------------------------
// The owner's decision: after a session times out the guest keeps playing solo in the host's world
// (saving off) and can rejoin once the host is reachable again; the rejoin reloads the host's save
// through the in-game resync and lockstep resumes. Nothing here runs inside a tick: rejoin_tick is
// called by session_tick (frame start), the keys only set a flag (rejoin_input, pad post hook), and
// the bridge methods run from the Pump at the top of hooked_frame.
// - session_end arms both copies with the ended session's nonce (the credential: the guest's address
//   may change). Nothing else reads the socket out of a session, so rejoin_pump does (every frame
//   while armed; also drains the old session's late packets).
// - Guest: RJPROBE every 2 s (1 s while the host answers, 250 ms while asking), with nothing on screen
//   until the host answers READY ("HOST IS BACK", 10 s). The keys then ask (RJPROBE request id > 0,
//   carrying the guest-owned settings); the request expires after 30 s.
// - Host: answers only probes with the old nonce (or nonce_prev, below), once its BYE burst is over
//   and the socket is no longer connected to the old address (a reply would go there). A request
//   shows a prompt; meanwhile the host PINGs the guest for fresh round-trip samples. The keys accept:
//   input delay, new nonce, RJGO (resent until the guest's first STATUS) and rejoin_begin_session.
// - rejoin_begin_session puts both copies in the state a refused world check leaves (co-op paused,
//   g_ls_off) with a new session around it; the guest asks for the save at once (g_sync 1) and the
//   verified resync runs: BLOB, LOADGO (epoch base and delay), the guest restarts, ACK, the host
//   restarts from the same body. P2 spawns at the next epoch on both, and the world check runs there.
// - Any failure before lockstep resumes ends the new session (SE_REJOIN, "REJOIN FAILED") and both
//   are armed again (the host also with the old nonce if the guest never answered the accept).
// Config-mode lockstep never sets g_session, so it is never armed; every path also checks !g_net.
bool rj_seen(uint64_t now) { return g_rj.state_rx_ms && (now <= g_rj.state_rx_ms || now - g_rj.state_rx_ms < 5000); }
void rj_msg(const char* a, const char* b, uint64_t ms) { g_rj.msg1 = a; g_rj.msg2 = b ? b : ""; g_rj.msg_until = GetTickCount64() + ms; }
bool rj_from_peer(const sockaddr_in* from) { return from && from->sin_addr.s_addr == g_peer.sin_addr.s_addr && from->sin_port == g_peer.sin_port; }
// "Is it OK to start or restart from a save on this copy now?" (reads memory only)
bool rejoin_safe(bool host, const char** why) {
    const char* w = nullptr;
    if (main_menu_idle()) w = "ON THE TITLE";
    else if (!at<unsigned char*>(kPlayerWorkRva) || !state_block() || !at<uint64_t>(0x1675340)) w = "LOADING";
    else if (g_frames - g_rj_work_frame < 60) w = "LOADING";             // the player work changed less than 1 s ago (a load, a cut)
    else if (gameover_running()) w = "GAME OVER";
    else if (g_p2 || g_p2_remove_pending) w = "PLAYER 2 IS STILL LEAVING";   // a role set before P2 is gone stops session_p2_tick / fill_p2_pad
    else if (g_frames - g_rj_inject_frame < 40) w = "SCRIPTED SCENE";     // pad 0 took injected input (g_pad0_injected)
    else if (g_frames - g_sv_poll_frame < 30 || (g_sv_busy && g_frames - g_sv_busy_frame < 600)) w = "SAVING";   // the card manager polls a save op (save_handler)
    else if (host && g_sv_host.have) w = "SAVING";                        // a held save result: save_handler hands it over first
    else if (at<uint32_t>(0x17DBC7C) & ~0x20u) w = "PAUSED OR IN A MENU";  // the game's pause mask (NOTES: WarpWorld pack "pause"); bit 0x20 is left out (NOTES: actor-system pause mask, 0x20 adds bit 1)
    else if (at<uint32_t>(0x167D734) & 0x103) w = "CODEC OR MENU";        // pad 0 input locked (a codec call is flags 2, "mission failed" 0x100)
    // pause level and pad 0 flags in normal play are expected 0 (net_auto_spawn relies on the flags);
    // ls.state rejoin.pauseLevel / pad0Flags show both
    if (why) *why = w ? w : "";
    return !w;
}
int rejoin_host_status(const char** why) {
    if (main_menu_idle()) { *why = "THE HOST IS ON THE TITLE SCREEN"; return RJ_TITLE; }
    if (g_last_save.size() != kSaveBody) { *why = g_save_keep ? "THE HOST MUST SAVE OR LOAD A GAME" : "THE HOST MUST LOAD A SAVE"; return RJ_NOSAVE; }   // a NEW GAME with no save since: no body to send
    if (!rejoin_safe(true, why)) return RJ_BUSY;
    *why = ""; return RJ_READY;
}
void rejoin_arm(bool host, uint32_t nonce, uint32_t prev, uint64_t now) {
    g_rj = Rejoin{};
    g_rj.role = host ? 1 : 2; g_rj.nonce = nonce; g_rj.nonce_prev = prev; g_rj.armed_ms = now;
    if (host) logf("rejoin: listening for the guest of session %08X%s", nonce, prev ? " (and of the one before)" : "");
    else logf("rejoin: probing the host of session %08X", nonce);
}
void rejoin_off(const char* why) {
    if (g_rj.role || g_rj.flight) logf("rejoin: off (%s)", why);
    g_rj = Rejoin{};
}
LobbyPacket rj_packet(uint8_t type) {
    LobbyPacket p{}; p.magic = kLobbyMagic; p.type = type; p.proto = kLobbyProto; p.build = lobby_build(); p.region = lobby_region(); p.swap = lobby_swap();
    return p;   // arg[3] stays 0 (never kSyncTag)
}
void rj_tx(const LobbyPacket& p, const std::string& extra = std::string()) {
    if (g_sock == INVALID_SOCKET) return;
    std::string out(reinterpret_cast<const char*>(&p), sizeof p);
    out += extra;
    net_tx(out.data(), static_cast<int>(out.size()));
}
void rj_send_go() { rj_tx(g_rj.go, g_rj.go_extra); g_rj.go_tx_ms = GetTickCount64(); }
// One BYE with an explicit nonce (as session.testbye): the guest turns down an accept it cannot take,
// which ends the host's new session at once (PEER LEFT) instead of after its 15 s wait.
void rj_send_bye(uint32_t nonce) { uint32_t keep = g_session_nonce; g_session_nonce = nonce; session_send_bye(); g_session_nonce = keep; }
void rj_send_probe(uint64_t now) {
    g_name[1] = g_my_name;   // the guest's name and hook mask ride with its settings
    g_guest_hooks = sim_hook_mask();
    LobbyPacket p = rj_packet(LP_RJPROBE);
    p.proc = static_cast<int32_t>(g_rj.nonce); p.seq = ++g_rj.probe_seq;
    p.arg[0] = g_rj.asking ? g_rj.req_id : 0;
    p.arg[1] = static_cast<int16_t>((rejoin_safe(false, nullptr) ? 1 : 0) | (g_nosave ? 2 : 0));
    p.blk6 = g_ls_epoch;   // the host's epoch base goes above it
    if (auto* blk = state_block()) std::memcpy(p.text, blk + 0x2C, 15);
    rj_tx(p, g_rj.asking ? sim_settings_text(true) : std::string());   // asking: the guest-owned settings, as in HELLO
    g_rj.probe_tx_ms = now; ++g_rjs.probes_tx;
}
// A session that a rejoin starts, at a frame start only (rejoin_pump / bridge Pump), never in a pass.
// The result is the "co-op paused" state the verified resync runs from (ls_refuse), except that
// g_ls_dead stays false; the role is set last.
void rejoin_begin_session(int role, uint32_t nonce, uint64_t now) {
    g_session_nonce = nonce;
    g_bye_left = 0; g_end_pending = SE_NONE; g_refused_since = 0;
    session_connect();   // the socket is disconnected here (host: it answers only then; guest: after its BYE burst)
    g_peer_last_rx = g_peer_progress_ms = g_self_progress_ms = g_lobby_last_rx = now;
    g_peer_status = PeerStatus{}; g_peer_ls_epoch = g_peer_ls_T = 0; g_status_last = 0;
    chat_reset(); g_end_until = 0;
    // fixedtime on for both, rebased at the next player work (the restart's): the same logical point
    // on both copies. Without g_ft_work = nullptr a stale work pointer would skip the rebase.
    g_fixed_time = true; g_ft_restore = false; g_ft_work = nullptr;
    if (role == 1) g_sv_host = SaveRes{};
    else { g_sv_guest = SaveRes{}; g_nosave = false; }   // a role-2 guest refuses saves while !g_ls_active; by the first epoch both must return the same
    g_p2_ckpt_pending = false;
    dl_reset();   // no guest delay change of the dropped session carries over (g_ls_delay is the one RJGO carried)
    g_ls_active = false; g_snd_active = false; g_ls_dead = false; g_ls_flags = 0; g_hold_since = 0; g_reason_since = 0; g_idle_was = false;
    g_ls_work = at<unsigned char*>(kPlayerWorkRva);   // non-null (rejoin_safe): ls_epoch_begin starts no epoch this frame
    g_ls_epoch = std::max(g_ls_epoch, 1u);              // hooked_frame's ls_receive keeps reading while the area loads
    g_ls_off = true; g_sync = role == 2 ? 1 : 0; g_sync_tx = 0; g_sync_go_seq = -1; g_sync_base = 1000; g_sync_prevkey = 3;
    g_lobby_blob_id = 0; g_lobby_blob_have = 0; g_lobby_blob_sending = false;   // no stale chunk bitmap when the host's seq repeats
    g_ls_peer_world = 0; g_ls_peer_area[0] = 0;
    if (role == 2) { g_sync_msg = "LOADING THE HOST'S SAVE"; g_sync_hint = "YOUR SOLO PROGRESS IS REPLACED"; }
    g_lobby_state = 0; g_lobby_open = false; g_lobby_pending_newgame = g_lobby_pending_load = false;
    g_session = true; g_session_played = true;   // back on the title ends it (no LOADGO may run there)
    g_rj.flight = true; g_rj.flight_ms = now; g_rj.defer_ms = 0; g_rj.asking = false;
    g_ls_role = role;   // last
    logf("rejoin: session %08X begins as %s (delay %d, host delay %d); co-op paused until the host's save is loaded", nonce, role == 1 ? "host" : "guest", g_ls_delay, host_delay());
}
void rejoin_fail(const std::string& why) {
    if (!g_session || !g_rj.flight || g_end_pending) return;
    g_rjs.last_fail = why; ++g_rjs.fails;
    g_end_pending = SE_REJOIN; g_end_pending_bye = true;   // at the next frame start; session_end arms again
    logf("rejoin: failed (%s)", why.c_str());
}
// Guest: ask the host (key at the next frame start, or the bridge). nullptr on success, else why.
const char* rejoin_guest_ask(uint64_t now) {
    static std::string why;
    const char* w = "";
    if (g_rj.role != 2 || g_session) why = "NO ENDED SESSION";
    else if (g_rj.asking) why = "ALREADY ASKING";
    else if (!rj_seen(now)) why = "THE HOST IS NOT REACHABLE";
    else if (g_rj.host_status != RJ_READY) why = g_rj.host_why.empty() ? "THE HOST CANNOT TAKE YOU NOW" : g_rj.host_why;
    else if (!rejoin_safe(false, &w)) why = std::string("CANNOT REJOIN NOW: ") + w;
    else {
        g_rj.asking = true; g_rj.req_id = static_cast<int16_t>(g_rj.req_id % 32767 + 1); g_rj.ask_ms = now; g_rj.ask_left_s = 0;
        g_rj.probe_tx_ms = 0; g_rj.msg_until = 0; ++g_rjs.asks;
        logf("rejoin: asking the host (request %d)", g_rj.req_id);
        return nullptr;
    }
    if (g_rj.role == 2) toast(why.c_str());
    logf("rejoin: cannot ask: %s", why.c_str());
    return why.c_str();
}
// Host: accept the waiting request (key at the next frame start, or the bridge). nullptr on success.
const char* rejoin_host_accept(uint64_t now) {
    static std::string why;
    if (g_rj.role != 1 || g_session || g_rj.req_state != 1) { why = "NO REQUEST"; return why.c_str(); }   // quiet: a stray F8
    const char* w = "";
    if (rejoin_host_status(&w) != RJ_READY) { why = std::string("CANNOT ACCEPT NOW: ") + w; toast(why.c_str()); logf("rejoin: %s", why.c_str()); return why.c_str(); }
    g_guest_hooks = -1;
    if (!g_rj.guest_settings.empty()) sim_settings_apply(g_rj.guest_settings.data(), g_rj.guest_settings.size(), true);
    sim_hooks_agree();   // before RJGO carries the host's values
    LobbyPacket go = rj_packet(LP_RJGO);
    go.proc = static_cast<int32_t>(g_rj.req_nonce); go.arg[2] = g_rj.host_req;   // the guest's own nonce (it may be nonce_prev)
    size_t samples = g_rtt.size();
    if (samples >= 4) host_pick_delay(go); else go.pad_[0] = static_cast<uint8_t>(g_ls_delay);   // too few fresh samples: the last session's delay
    uint32_t n = session_new_nonce(); go.blk6 = n;
    g_name[0] = g_my_name;
    g_rj.go = go; g_rj.go_extra = sim_settings_text(false);   // after the delay: the text carries it
    rejoin_begin_session(1, n, now);
    rj_send_go(); g_rj.req_state = 3; ++g_rjs.accepts;
    g_sync_msg = "PLAYER 2 IS REJOINING"; g_sync_hint = g_saved_since_load ? "YOU RESTART FROM AN OLDER SAVE" : "YOU RESTART FROM YOUR LATEST SAVE";
    logf("rejoin: accepted request %d: session %08X, delay %d, host delay %d (%zu RTT samples)", g_rj.host_req, n, g_ls_delay, host_delay(), samples);
    return nullptr;
}
bool g_rj_in_pump = false;   // rejoin_pump is reading (a frame start): only then may an RJGO begin a session
// RJPROBE / RJSTATE / RJGO, and PING / PONG while armed out of a session (lobby_handle, before
// peer_alive). True when consumed.
bool rejoin_handle(const LobbyPacket& p, const char* extra, size_t extra_n, const sockaddr_in* from) {
    bool rj = p.type == LP_RJPROBE || p.type == LP_RJSTATE || p.type == LP_RJGO;
    if (p.type == LP_PING || p.type == LP_PONG) {
        if (g_session || !g_rj.role || !rj_from_peer(from)) return false;
        if (g_rj.role == 2 && p.type == LP_PING) { g_pong_echo = p.seq; lobby_send(LP_PONG); return true; }
        if (g_rj.role == 1 && p.type == LP_PONG && g_rj.req_state == 1) { rtt_take_pong(p.seq); return true; }
        return false;
    }
    if (!rj) return false;
    if (p.proto != kLobbyProto || p.build != lobby_build() || g_net) return true;
    uint64_t now = GetTickCount64();
    uint32_t pn = static_cast<uint32_t>(p.proc);
    switch (p.type) {
    case LP_RJPROBE:
        if (g_session) {
            if (pn == g_session_nonce && !g_end_pending) {   // the guest has ended this very session and we have not: end it now (a half-open link)
                g_end_pending = SE_NOSIGNAL; g_end_pending_bye = true;
                logf("rejoin: player 2 probes for this session (%08X): it has ended on its side", pn);
            } else if (g_rj.flight && g_ls_role == 1 && pn == g_rj.req_nonce && p.arg[0] == g_rj.host_req) rj_send_go();   // our RJGO was lost
            return true;
        }
        if (g_rj.role != 1 || !(pn == g_rj.nonce || (g_rj.nonce_prev && pn == g_rj.nonce_prev))) { ++g_rjs.foreign_rx; return true; }
        if (g_sock_connected || g_bye_left > 0 || !from) return true;   // still in the old BYE burst: a reply would go to the old address
        g_peer = *from;   // by nonce, not by address (a NAT port may have changed)
        ++g_rjs.probes_rx; g_rj.peer_epoch = p.blk6;
        std::memcpy(g_rj.guest_area, p.text, 15); g_rj.guest_area[15] = 0;
        if (p.arg[0] > 0 && p.arg[0] != g_rj.host_req) {
            g_rj.host_req = p.arg[0]; g_rj.req_state = 1; g_rj.req_ms = g_rj.req_last_ms = now; g_rj.req_nonce = pn;
            g_rj.guest_settings.assign(extra, extra_n); g_rtt.clear(); g_rj.ping_tx_ms = 0;
            logf("rejoin: player 2 asks to rejoin (request %d, area %s)", g_rj.host_req, g_rj.guest_area);
        } else if (p.arg[0] > 0 && p.arg[0] == g_rj.host_req && g_rj.req_state == 1) g_rj.req_last_ms = now;
        {
            const char* why = "";
            LobbyPacket r = rj_packet(LP_RJSTATE);
            r.proc = p.proc; r.seq = p.seq;
            r.arg[0] = static_cast<int16_t>(rejoin_host_status(&why));
            int rs = p.arg[0] > 0 && p.arg[0] == g_rj.host_req ? g_rj.req_state : 0;
            r.arg[1] = static_cast<int16_t>(rs); r.arg[2] = p.arg[0];
            int64_t left = static_cast<int64_t>(g_rj_ask_ms) - static_cast<int64_t>(now - g_rj.req_ms);
            r.blk6 = rs == 1 && left > 0 ? static_cast<uint32_t>((left + 999) / 1000) : 0;
            std::snprintf(r.text, sizeof r.text, "%s", why);
            rj_tx(r); ++g_rjs.states_tx;
        }
        return true;
    case LP_RJSTATE: {
        if (g_rj.role != 2 || g_session || pn != g_rj.nonce || !rj_from_peer(from)) return true;
        ++g_rjs.states_rx; g_rj.state_rx_ms = now;
        int st = p.arg[0];
        char t[48]; std::memcpy(t, p.text, 47); t[47] = 0;
        g_rj.host_status = st; g_rj.host_why = t;
        if (st != g_rj.shown_status) {
            logf("rejoin: the host answers: %s%s%s", st == RJ_READY ? "ready" : st == RJ_NOSAVE ? "no save" : st == RJ_BUSY ? "busy" : st == RJ_TITLE ? "on the title" : "?", t[0] ? " - " : "", t);
            if (!g_rj.asking) {
                if (st == RJ_READY) rj_msg("HOST IS BACK - PRESS F8 (OR L1+R1+SELECT) TO REJOIN", nullptr, 10000);
                else if (st == RJ_NOSAVE) rj_msg("THE HOST IS BACK BUT HAS NO SAVE TO SHARE", "THE HOST MUST SAVE OR LOAD A GAME", 8000);
                else if (st == RJ_TITLE) rj_msg("THE HOST IS ON THE TITLE SCREEN", nullptr, 8000);
            }
            g_rj.shown_status = st;
        }
        if (g_rj.asking && p.arg[2] == g_rj.req_id) {
            if (p.arg[1] == 2) {
                g_rj.asking = false; ++g_rjs.expired;
                rj_msg("THE HOST DID NOT ACCEPT", "PRESS F8 (OR L1+R1+SELECT) TO ASK AGAIN", 6000);
                logf("rejoin: request %d expired on the host", g_rj.req_id);
            } else g_rj.ask_left_s = static_cast<int>(p.blk6);
        }
        return true;
    }
    case LP_RJGO: {
        if (g_rj.role != 2 || pn != g_rj.nonce || g_session) return true;   // in a session: a resend
        if (!g_rj_in_pump) return true;   // only at a frame start (rejoin_pump); the host resends
        static uint64_t last_log = 0;
        if (!g_rj.asking || p.arg[2] != g_rj.req_id || !g_nosave) {   // not ours to take (our request expired, or we left the host's world)
            rj_send_bye(p.blk6);   // the host's new session ends at once (PEER LEFT) and it listens again (nonce_prev)
            if (now - last_log > 2000) { last_log = now; logf("rejoin: turned down the host's accept of request %d (%s)", p.arg[2], g_nosave ? "not asking" : "not in the host's world"); }
            return true;
        }
        if (const char* why = ""; !rejoin_safe(false, &why)) {   // a moment that passes (a load, a scene): the host resends RJGO (200 ms for 10 s, and on each asking probe)
            if (now - last_log > 2000) { last_log = now; logf("rejoin: the host accepted, waiting to begin (%s)", why); }
            return true;
        }
        sim_settings_apply(extra, extra_n, false);
        if (p.pad_[0] >= 1 && p.pad_[0] <= 30) g_ls_delay = p.pad_[0];
        logf("rejoin: the host accepted (session %08X, delay %d, host delay %d)", p.blk6, g_ls_delay, host_delay());
        rejoin_begin_session(2, p.blk6, now);
        return true;
    }
    }
    return true;
}
// The one reader out of a session while armed (ls_receive, sync_pump and lobby_pump all need a role
// or a lobby state). Lobby packets go through lobby_handle (RJ* / PING / PONG to rejoin_handle, the
// old session's late STATUS / BYE / CHAT dropped by its gates); lockstep and pad-follow are dropped.
// It stops once an RJGO has begun a session: ls_receive and sync_pump read from then on.
void rejoin_pump() {
    char buf[2048];
    g_rj_in_pump = true;
    for (int i = 0; i < 64 && !g_session; ++i) {
        sockaddr_in from{}; int fl = sizeof from;
        int n = recvfrom(g_sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n <= 0) { if (n < 0) net_note_err("rejoin recv"); break; }
        lobby_handle(buf, n, &from);
    }
    g_rj_in_pump = false;
}
void rejoin_flight_tick(uint64_t now) {
    if (g_ls_role == 1 && !g_peer_status.have) {   // no STATUS from the guest with the new nonce yet
        if (now - g_rj.flight_ms < 10000 && now - g_rj.go_tx_ms >= 200) rj_send_go();
        if (now - g_rj.flight_ms > 15000) { rejoin_fail("PLAYER 2 DID NOT ANSWER"); return; }
    }
    // Rejoined once both copies run this epoch: ours has begun and the peer's lockstep packets say it is
    // in it too; the guest also has the host's clock0 for it. The guest's own epoch begins as soon as
    // its restart's area is loaded, which can be long before the host restarts (the host defers the
    // ACK while it is not safe, up to 60 s, or its restart fails): until then this stays a flight, so
    // a failure there still ends as REJOIN FAILED on both and is counted.
    if (g_ls_active && !g_ls_off && g_sync == 0 && g_peer_ls_epoch >= g_ls_epoch && (g_ls_role == 1 || g_ls_have_clock0)) {
        ++g_rjs.rejoins;
        toast(g_ls_role == 1 ? "PLAYER 2 REJOINED" : "REJOINED THE HOST");
        logf("rejoin: lockstep resumed at epoch %u", g_ls_epoch);
        rejoin_off("rejoined");   // a normal session from here; a later drop arms again (session_end)
        return;
    }
    if (g_rj.defer_ms && now - g_rj.defer_ms > 60000) { rejoin_fail("THE RESTART WAS NOT POSSIBLE"); return; }
    if (now - g_rj.flight_ms > 180000) rejoin_fail("REJOIN TOOK TOO LONG");
}
void rejoin_guest_tick(uint64_t now) {
    if (!g_nosave) { rejoin_off("the guest left the host's world"); return; }   // the title (lobby_tick) or a new game (hooked_ngdie)
    if (main_menu_idle()) return;
    if (!rj_seen(now)) g_rj.shown_status = -2;   // the next answer shows its message again
    if (g_rj.asking && now - g_rj.ask_ms > static_cast<uint64_t>(g_rj_ask_ms)) {
        g_rj.asking = false; ++g_rjs.expired;
        rj_msg("THE HOST DID NOT ACCEPT", "PRESS F8 (OR L1+R1+SELECT) TO ASK AGAIN", 6000);
        logf("rejoin: request %d expired", g_rj.req_id);
    }
    if (g_rj.want) { g_rj.want = false; rejoin_guest_ask(now); }
    uint64_t interval = g_rj.asking ? 250 : rj_seen(now) ? 1000 : static_cast<uint64_t>(g_rj_probe_ms);
    if (now - g_rj.probe_tx_ms >= interval) rj_send_probe(now);
}
void rejoin_host_tick(uint64_t now) {
    if (g_rj.req_state == 1 && (now - g_rj.req_ms > static_cast<uint64_t>(g_rj_ask_ms) || now - g_rj.req_last_ms > 3000)) {
        g_rj.req_state = 2; toast("PLAYER 2'S REJOIN REQUEST EXPIRED");
        logf("rejoin: request %d expired", g_rj.host_req);
    }
    if (g_rj.req_state == 1 && !g_sock_connected && now - g_rj.ping_tx_ms >= 250) { g_rj.ping_tx_ms = now; lobby_send(LP_PING); }   // fresh round-trip samples for the delay
    if (g_rj.want) { g_rj.want = false; rejoin_host_accept(now); }
}
// Start of every frame (session_tick, after a pending end ran: a just-ended session is armed already).
void rejoin_tick(uint64_t now) {
    if (!g_rejoin_on || g_net) return;
    auto* w = at<unsigned char*>(kPlayerWorkRva);
    if (w != g_rj_work) { g_rj_work = w; g_rj_work_frame = g_frames; }
    if (g_pad0_injected) g_rj_inject_frame = g_frames;
    if (g_session) { if (g_rj.flight) rejoin_flight_tick(now); return; }
    if (!g_rj.role || g_ls_role || g_lobby_state != 0) return;   // a config role or the title panel owns the socket
    if (g_sock == INVALID_SOCKET) {   // a disconnect failed at the end and closed it: reopen (the probe carries the nonce, the port may differ)
        static uint64_t last = 0;
        if (now - last < 5000) return;
        last = now;
        int port = std::atoi(g_lobby_port.c_str());
        bool loop = g_rj.role == 2 && g_lobby_ip == "127.0.0.1";
        bool ok = port > 0 && port < 65535 && lobby_open_socket(g_rj.role == 1 ? port : (loop ? port + 1 : 0), g_rj.role == 1 || !loop);
        logf("rejoin: socket reopened: %s", ok ? "yes" : "no");
        return;
    }
    rejoin_pump();
    if (g_session) return;
    now = GetTickCount64();   // the pump stamps what it receives with its own (later) clock reads
    if (g_rj.role == 2) rejoin_guest_tick(now); else rejoin_host_tick(now);
}
// Pad post hook, every frame (mid-pass: only a flag here; rejoin_tick acts at the next frame start).
// Select stripped for the combination stays stripped until it is released (g_rj_select_held), whatever
// happens meanwhile (the accept sets g_ls_role at the next frame start): the game's press edge is
// ~old & new against the stripped +4, so stopping while it is held would hand it a fresh Select (the
// codec) just before the restart. In lockstep the direct pad is stripped before ls_pads captures it,
// so both copies see the same input.
bool g_rj_select_held = false;
void rejoin_input() {
    auto* keys = reinterpret_cast<int*>(g_base + 0x167D8D0);
    uint32_t held = at<uint32_t>(0x167D7B0 + 4);
    int k = (keys[0x77] ? 1 : 0) | ((held & 0x10C) == 0x10C ? 2 : 0);
    if (!(held & 0x100)) g_rj_select_held = false;
    if (!g_ls_role && g_rj.role && !g_session && g_rejoin_on && !g_net) {
        uint64_t now = GetTickCount64();
        bool offer = (g_rj.role == 2 && (rj_seen(now) || g_rj.asking)) || (g_rj.role == 1 && g_rj.req_state == 1);
        if (offer && (held & 0x10C) == 0x10C) g_rj_select_held = true;   // L1+R1 held: Select is ours, not the game's (as lobby_input clears the pads for the panel)
        // F8 always (a toast says why it cannot work); the pad combination only while it is offered
        if (((k & ~g_rj.prevkey) & (offer ? 3 : 1)) && !main_menu_idle()) {
            g_rj.want = true;
            logf("rejoin: key (pad 0 flags %08X, pause level %X)", at<uint32_t>(0x167D734), at<uint32_t>(0x17DBC7C));   // for the codec / pause guard
        }
    }
    if (g_rj_select_held)
        for (unsigned char* pd : {g_base + 0x167D7B0, g_base + 0x167D710})
            for (int o : {4, 8, 12}) *reinterpret_cast<uint32_t*>(pd + o) &= ~0x100u;
    g_rj.prevkey = k;
}
// The lines lobby_draw shows out of a session (y 170 / 186).
bool rejoin_text(uint64_t now, const char** l1, const char** l2) {
    if (g_session || !g_rj.role || !g_rejoin_on) return false;
    static char b1[96], b2[96];
    if (g_rj.role == 2 && g_rj.asking) {
        int64_t left = static_cast<int64_t>(g_rj_ask_ms) - static_cast<int64_t>(now - g_rj.ask_ms);
        std::snprintf(b1, sizeof b1, "WAITING FOR THE HOST TO ACCEPT - %d S", static_cast<int>(std::max<int64_t>(0, (left + 999) / 1000)));
        *l1 = b1; *l2 = "YOU RESTART FROM THE HOST'S SAVE";
        return true;
    }
    if (g_rj.role == 1 && g_rj.req_state == 1) {
        int64_t left = static_cast<int64_t>(g_rj_ask_ms) - static_cast<int64_t>(now - g_rj.req_ms);
        int s = static_cast<int>(std::max<int64_t>(0, (left + 999) / 1000));
        const char* why = "";
        std::snprintf(b1, sizeof b1, "PLAYER 2 WANTS TO REJOIN - F8 OR L1+R1+SELECT: ACCEPT");
        if (rejoin_host_status(&why) != RJ_READY) std::snprintf(b2, sizeof b2, "(NOT NOW: %s) - %d S", why, s);
        else std::snprintf(b2, sizeof b2, g_saved_since_load ? "(FROM AN OLDER SAVE, NOT YOUR LATEST) - %d S" : "(YOU RESTART FROM YOUR LATEST SAVE) - %d S", s);
        *l1 = b1; *l2 = b2;
        return true;
    }
    if (now < g_rj.msg_until && !g_rj.msg1.empty()) { *l1 = g_rj.msg1.c_str(); *l2 = g_rj.msg2.empty() ? nullptr : g_rj.msg2.c_str(); return true; }
    return false;
}
const char* rejoin_phase(uint64_t now) {
    if (g_rj.role == 0) return "off";
    if (g_session && g_rj.flight) return "loading";
    if (g_rj.role == 1) return g_rj.req_state == 1 ? "prompt" : "listening";
    if (g_rj.asking) return "asking";
    if (!rj_seen(now)) return "probing";
    switch (g_rj.host_status) { case RJ_READY: return "available"; case RJ_NOSAVE: return "nosave"; case RJ_TITLE: return "title"; default: return "hostbusy"; }
}
// ls.state rejoin (tests)
Value rejoin_state() {
    uint64_t now = GetTickCount64();
    Value r = Value::object();
    char b[16];
    r.set("phase", rejoin_phase(now)); r.set("role", g_rj.role == 1 ? "host" : g_rj.role == 2 ? "guest" : "off"); r.set("on", g_rejoin_on);
    std::snprintf(b, sizeof b, "%08X", g_rj.nonce); r.set("nonce", b);
    std::snprintf(b, sizeof b, "%08X", g_rj.nonce_prev); r.set("noncePrev", b);
    r.set("armedAgoMs", static_cast<double>(g_rj.role ? now - g_rj.armed_ms : 0));
    r.set("hostStatus", static_cast<double>(g_rj.host_status)); r.set("hostWhy", g_rj.host_why);
    r.set("seenAgoMs", static_cast<double>(g_rj.state_rx_ms ? now - g_rj.state_rx_ms : -1.0));
    r.set("asking", g_rj.asking); r.set("reqId", static_cast<double>(g_rj.req_id));
    r.set("reqLeftMs", static_cast<double>(g_rj.asking ? std::max<int64_t>(0, static_cast<int64_t>(g_rj_ask_ms) - static_cast<int64_t>(now - g_rj.ask_ms)) : 0));
    r.set("hostReq", static_cast<double>(g_rj.host_req)); r.set("reqState", static_cast<double>(g_rj.req_state)); r.set("rttSamples", static_cast<double>(g_rtt.size()));
    r.set("flight", g_rj.flight); r.set("flightMs", static_cast<double>(g_rj.flight ? now - g_rj.flight_ms : 0)); r.set("deferMs", static_cast<double>(g_rj.defer_ms ? now - g_rj.defer_ms : 0));
    const char* why = ""; r.set("safe", rejoin_safe(g_rj.role == 1, &why)); r.set("safeWhy", std::string(why));
    const char *l1 = nullptr, *l2 = nullptr;
    r.set("msg", std::string(rejoin_text(now, &l1, &l2) && l1 ? l1 : "")); r.set("msg2", std::string(l2 ? l2 : ""));
    r.set("probesTx", static_cast<double>(g_rjs.probes_tx)); r.set("probesRx", static_cast<double>(g_rjs.probes_rx));
    r.set("statesTx", static_cast<double>(g_rjs.states_tx)); r.set("statesRx", static_cast<double>(g_rjs.states_rx));
    r.set("foreignRx", static_cast<double>(g_rjs.foreign_rx)); r.set("asks", static_cast<double>(g_rjs.asks)); r.set("accepts", static_cast<double>(g_rjs.accepts));
    r.set("rejoins", static_cast<double>(g_rjs.rejoins)); r.set("fails", static_cast<double>(g_rjs.fails)); r.set("expired", static_cast<double>(g_rjs.expired)); r.set("lastFail", g_rjs.last_fail);
    r.set("saveSource", g_last_save.size() != kSaveBody ? "none" : g_last_save_src == 1 ? "loaded" : g_last_save_src == 2 ? "saved" : "other"); r.set("savedSinceLoad", g_saved_since_load);
    r.set("pad0Flags", static_cast<double>(at<uint32_t>(0x167D734))); r.set("pauseLevel", static_cast<double>(at<uint32_t>(0x17DBC7C)));
    r.set("savePollAgo", static_cast<double>(g_frames - g_sv_poll_frame)); r.set("saveBusy", g_sv_busy);
    std::snprintf(b, sizeof b, "%08X", g_rj.req_nonce); r.set("reqNonce", b);
    return r;
}

// The clean end of a session on this copy (the peer ends on our BYE, or on its own timeout).
// - BYE (send_bye): one now, then one every 100 ms (10 in all), tagged with the nonce; then the socket
//   is disconnected from the peer (the host keeps its port and can take a new HELLO later).
// - Lockstep stops: g_ls_active / g_snd_active off (the sound hooks give the real state again, 3868 /
//   3872 area), the epoch is kept in g_prev, role 0, lobby state 0, pending starts and the save blob
//   dropped, co-op pause / resync cleared (sync_reset). With role 0 nothing of lockstep runs again
//   (ls_epoch_begin, the holds, ls_pre_tick, ls_pads, idle_follow, sync_pump, ls_post_tick), so the
//   rest of this game and a later solo game have no lockstep; fixedtime goes back to the config's
//   value at the next player work change.
// - Pads: with role 0 and no g_net (the lobby never sets it), hooked_frame's solo branch fills pad 1
//   with a neutral report (fill_p2_pad) while P2 exists, and pad 0 is this copy's own controller:
//   the host keeps P1, the guest takes over P1 in the host's world.
// - P2 is removed the way scenes and model switches remove it (session_p2_tick), with their guards.
// - Saving: the guest's game is the host's world, so it does not save (g_nosave, save_handler) until
//   it loads or starts a game of its own. A save result the host was holding back is delivered by
//   save_handler without calling the real handler again.
// - A message on screen for 8 s (lobby_draw) and the reason on the co-op panel (g_lobby_msg).
// - Rejoin: both copies are armed with this session's nonce (rejoin_arm), except when the game is
//   closing or crashed (test), or the guest is back on its title (its own game from here).
// The copies no longer agree from here, by design; nothing here runs inside a tick.
void session_end(int why, bool send_bye) {
    if (!g_session) return;
    uint64_t now = GetTickCount64();
    bool was_guest = g_ls_role == 2, was_host = g_ls_role == 1;
    uint32_t old_nonce = g_session_nonce;
    // the guest of an accepted rejoin never answered: it still probes with the nonce its request came
    // with (g_rj.nonce, or nonce_prev after an earlier failed flight), so that one stays accepted
    uint32_t prev_nonce = g_rj.flight && was_host && !g_peer_status.have ? g_rj.req_nonce : 0;
    logf("session: ended (%s) at epoch %u tick %u, lobby state %d%s; this copy continues solo%s", kEndName[why], g_ls_epoch, g_ls_T, g_lobby_state,
         send_bye ? ", sending BYE" : "", was_guest ? " in the host's world, saving off" : "");
    if (send_bye) { session_send_bye(); g_bye_left = 9; g_bye_last = now; }
    if (g_ls_active) ls_keep_prev();
    g_ls_active = false; g_snd_active = false; g_ls_dead = false; g_idle_was = false; g_ls_flags = 0;
    if (g_hold_since) { ++g_ls_stalls; g_ls_stall_ms += now - g_hold_since; }
    g_hold_since = 0; g_reason_since = 0; g_holdtest_left = 0; g_stall_until = 0; g_stall_arm = 0;
    notice_off(now);
    g_ls_role = 0; g_session = false; g_session_played = false; g_end_pending = SE_NONE;
    g_lobby_state = 0; g_lobby_open = false;
    g_lobby_pending_newgame = g_lobby_pending_load = g_lobby_blob_sending = false;
    sync_reset("session ended");
    g_ls_work = nullptr;
    g_sv_guest.have = false;
    g_ft_restore = g_fixed_time != g_fixed_time_cfg;
    g_switch_wait = 0; g_scene_held = false; g_look_req = -1; g_look_inflight = false;
    g_exit_pend.on = false; g_exit_stay = ExitStay{}; g_entry_held = false;
    door_reset();
    g_p2_remove_pending = g_p2 != nullptr;
    g_nosave = was_guest;
    if (was_guest && g_p1_model_label != g_p1_own_label) {   // the host's P1 look (WELCOME) was for the session: this copy's own from the next P1 build
        logf("session: P1 look (test) back to this copy's own: %s", g_p1_own_label.empty() ? "area default" : g_p1_own_label.c_str());
        g_p1_model_label = g_p1_own_label;
    }
    g_rj.flight = false;
    if (g_rejoin_on && !g_net && why != SE_QUIT && why != SE_CRASH && (was_host || (was_guest && why != SE_TITLE))) rejoin_arm(was_host, old_nonce, prev_nonce, now);
    else rejoin_off("the session ended for good");
    const char* who = was_guest ? "THE HOST" : "PLAYER 2";
    char a[96], m[64];
    switch (why) {
    case SE_LEFT: std::snprintf(a, sizeof a, "%s LEFT - CONTINUING SOLO", who); std::snprintf(m, sizeof m, "%s LEFT", who); break;
    case SE_NOSIGNAL: std::snprintf(a, sizeof a, "LOST %s (NO SIGNAL) - CONTINUING SOLO", who); std::snprintf(m, sizeof m, "CONNECTION LOST (NO SIGNAL)"); break;
    case SE_NOPROGRESS: std::snprintf(a, sizeof a, "%s STOPPED RESPONDING - CONTINUING SOLO", who); std::snprintf(m, sizeof m, "%s STOPPED RESPONDING", who); break;
    case SE_CLOSED: std::snprintf(a, sizeof a, "%s CLOSED THE GAME - CONTINUING SOLO", who); std::snprintf(m, sizeof m, "%s CLOSED THE GAME", who); break;
    case SE_REJOIN: std::snprintf(a, sizeof a, "REJOIN FAILED: %.36s - CONTINUING SOLO", g_rjs.last_fail.c_str()); std::snprintf(m, sizeof m, "REJOIN FAILED"); break;
    default: std::snprintf(a, sizeof a, "YOU LEFT THE CO-OP SESSION - CONTINUING SOLO"); std::snprintf(m, sizeof m, "LEFT THE SESSION"); break;
    }
    g_end_msg = a; g_end_msg2 = was_guest ? "SAVING IS OFF IN THE HOST'S WORLD" : "";
    g_end_until = now + 8000;
    g_lobby_msg = m; g_end_reason = kEndName[why]; g_end_ms = now; ++g_session_ends;
    if (!send_bye) session_disconnect();
}
// After the end: remove P2 once it is safe, with the guards scene_tick uses (4965 area): not during a
// game over (removing P2 there hangs it, NOTES.md "Game over"; its teardown removes P2 instead), not
// while P2 is dying, not right after a spawn, not while P2 holds a menu (with the neutral pad 1 the
// menu closes and returns to P1). Nothing builds P2 again: every spawn path needs lockstep or g_net.
void session_p2_tick() {
    if (!g_p2_remove_pending) return;
    if (!g_p2) { g_p2_remove_pending = false; logf("session: P2 is gone"); return; }
    if (*reinterpret_cast<uint64_t*>(g_p2 + 8) == reinterpret_cast<uint64_t>(g_base + 0x0A8800)) return;   // already marked (scene, model switch): the pass removes it
    if (gameover_running() || p2_dying() || p2_age() < 30 || g_menu_owner[0] || g_menu_owner[1]) return;
    int nh = p2_remove();
    logf("session: P2 and %d helpers marked for removal", nh);
}
void session_quit_check() {
    if (!g_session || g_quit_seen || !quit_requested()) return;
    g_quit_seen = true;
    session_end(SE_QUIT, true);
    session_send_bye(); session_send_bye();   // three at once: the loop exits now
}
// Test knob ls.stall {ms, atEpoch}: this copy runs no pass for ms (as if its game stopped making
// progress) while it keeps reading, answering and sending STATUS; with atEpoch the stall starts when
// the next player work appears, before that epoch begins (as if the copy were still loading). Held
// frames of this kind report "not held", like a game that hangs.
bool stall_frame() {
    uint64_t now = GetTickCount64();
    if (g_stall_arm) {
        auto* w = at<unsigned char*>(kPlayerWorkRva);
        if (w && w != g_ls_work) { g_stall_until = now + g_stall_arm; logf("test: stall for %llu ms before epoch %u begins", static_cast<unsigned long long>(g_stall_arm), g_ls_epoch + 1); g_stall_arm = 0; }
    }
    if (!g_stall_until) return false;
    if (now >= g_stall_until) { g_stall_until = 0; logf("test: stall over"); return false; }
    ++g_stall_frames;
    if (at<uint32_t>(0x8526DC) == 0) Sleep(1);
    return true;
}
// Start of every frame (hooked_frame, before the hold point; held frames too).
void session_tick() {
    uint64_t now = GetTickCount64();
    if (g_bye_left > 0 && now - g_bye_last >= 100) {
        session_send_bye(); g_bye_last = now;
        if (--g_bye_left == 0 && !g_session) session_disconnect();
    }
    if (g_end_pending) {
        int w = g_end_pending; bool bye = g_end_pending_bye;
        g_end_pending = SE_NONE;
        session_end(w, bye);
        if (w == SE_CRASH && g_sock != INVALID_SOCKET) { closesocket(g_sock); g_sock = INVALID_SOCKET; logf("test: socket closed (as if this game had crashed)"); }
    }
    session_quit_check();
    rejoin_tick(now);   // after the pending end (a just-ended session is armed already), in and out of a session
    now = GetTickCount64();   // a session the rejoin began just now set g_peer_last_rx from a later clock read: the checks below must not see it in the future
    notice_update(now);
    if (!g_session) return;
    { void chat_pump(uint64_t); void chat_type(uint64_t); chat_pump(now); chat_type(now); }   // resends until acknowledged; typing into the box (held frames too)
    if (now - g_status_last >= 250) {   // in every lobby state: a guest still on its title (state 3, until lobby_apply_* finds the main menu idle) shows its running frames to a host that has started
        g_status_last = now; session_send_status();
        static uint64_t ping_last = 0;
        if ((g_lobby_state == 0 || g_lobby_state == 4) && now - ping_last >= 1000) { ping_last = now; lobby_send(LP_PING); }   // the round trip keeps updating in game (PONG: lobby_handle); lobby_pump pings on the title
    }
    if (!(g_lobby_state == 0 || g_lobby_state == 4)) { g_peer_progress_ms = now; return; }   // the title has its own rules; progress counts from the start
    if (g_session_played && main_menu_idle()) { session_end(SE_TITLE, true); return; }
    if (g_ls_dead && !g_ls_off) { session_end(SE_NOSIGNAL, true); return; }   // "hold 0": an in-pass wait gave up (ls_pads) on this copy only; the copies no longer agree, so end the session (its BYE ends the peer). ls_refuse's co-op pause (g_ls_off) is not an end
    if (now > g_peer_last_rx && now - g_peer_last_rx >= static_cast<uint64_t>(g_to_silence)) { session_end(SE_NOSIGNAL, true); return; }   // unsigned: a stamp later than now is no silence
    if (session_stuck_ms(now) >= static_cast<uint64_t>(g_to_stuck)) { session_end(SE_NOPROGRESS, true); return; }
    if (g_refused_since && now - g_refused_since >= static_cast<uint64_t>(g_to_refused)) { session_end(SE_CLOSED, true); return; }
}
// ls.state / lobby.state fields for tests.
void session_state(Value& v) {
    uint64_t now = GetTickCount64();
    v.set("sessionPhase", g_session ? (g_lobby_state == 3 ? "lobby" : g_lobby_state == 4 ? "starting" : "game") : g_session_ends ? "ended" : "off");
    v.set("nonce", static_cast<double>(g_session_nonce));
    v.set("endReason", g_end_reason); v.set("endAgoMs", static_cast<double>(g_end_ms ? now - g_end_ms : 0)); v.set("ends", static_cast<double>(g_session_ends));
    v.set("notice", g_notice); v.set("noticeReason", std::string(g_notice_reason)); v.set("countdownS", static_cast<double>(g_notice_countdown)); v.set("notices", static_cast<double>(g_notices));
    Value bn = Value::object();   // notice v2: state "idle" / "shown" / why the last one was skipped
    bn.set("on", g_banner_on); bn.set("dead", g_banner_dead); bn.set("active", g_bn.active); bn.set("state", g_banner_state);
    bn.set("presents", static_cast<double>(g_banner_presents)); bn.set("holds", static_cast<double>(g_banner_holds)); bn.set("fails", static_cast<double>(g_banner_fails)); bn.set("lastUs", g_banner_us);
    v.set("banner", bn);
    v.set("peerProgressMs", static_cast<double>(g_peer_progress_ms ? now - g_peer_progress_ms : 0));
    v.set("selfProgressMs", static_cast<double>(g_self_progress_ms ? now - g_self_progress_ms : 0));
    v.set("stuckMs", static_cast<double>(g_session ? session_stuck_ms(now) : 0));
    Value ps = Value::object();
    const PeerStatus& st = g_peer_status;
    ps.set("have", st.have); ps.set("ageMs", static_cast<double>(st.have ? now - st.ms : 0));
    ps.set("epoch", static_cast<double>(st.epoch)); ps.set("tick", static_cast<double>(st.tick)); ps.set("frames", static_cast<double>(st.frames));
    ps.set("inEpoch", (st.flags & 1) != 0); ps.set("held", (st.flags & 2) != 0); ps.set("reason", static_cast<double>(st.reason)); ps.set("lobby", static_cast<double>(st.lobby)); ps.set("area", std::string(st.area));
    v.set("peerStatus", ps);
    v.set("statusTx", static_cast<double>(g_status_tx)); v.set("statusRx", static_cast<double>(g_status_rx));
    v.set("byeTx", static_cast<double>(g_bye_tx)); v.set("byeRx", static_cast<double>(g_bye_rx)); v.set("staleRx", static_cast<double>(g_session_stale_rx));
    { const char* mn = menu_notice_text(); v.set("menuNotice", std::string(mn ? mn : "")); }
    v.set("endMsg", now < g_end_until ? g_end_msg : std::string());
    v.set("noSave", g_nosave); v.set("p2RemovePending", g_p2_remove_pending); v.set("sockConnected", g_sock_connected); v.set("sockOpen", g_sock != INVALID_SOCKET);
    v.set("stallLeftMs", static_cast<double>(g_stall_until > now ? g_stall_until - now : 0)); v.set("stallFrames", static_cast<double>(g_stall_frames));
    Value to = Value::object();
    to.set("silence", static_cast<double>(g_to_silence)); to.set("stuck", static_cast<double>(g_to_stuck)); to.set("refused", static_cast<double>(g_to_refused)); to.set("lobby", static_cast<double>(g_to_lobby)); to.set("notice", static_cast<double>(g_notice_ms));
    to.set("rejoinAsk", static_cast<double>(g_rj_ask_ms)); to.set("probe", static_cast<double>(g_rj_probe_ms));
    v.set("timeouts", to);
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
extern int g_ff_trace;
extern std::wstring g_plugin_dir;

// Diagnostic (config "rng2probe 1"): which actor updates advance the effect RNG [0x98AE08], per
// lockstep tick. A mid hook on the actor pass's loop head (0x0A8E30, rcx = the next actor) charges
// any change since the previous head to the previous actor's update.
bool g_r2_probe = false;
SafetyHookMid g_r2_mid;
uint32_t g_r2_last = 0, g_r2_prev_rva = 0;
struct R2Tick { uint32_t epoch = 0, tick = 0xFFFFFFFF; std::vector<std::pair<uint32_t, uint32_t>> ch; uint32_t view_pre = 0, view_post = 0; float cam[8] = {}; };
R2Tick g_r2_ring[128];
void r2_mid(SafetyHookContext& ctx) {
    uint32_t v = at<uint32_t>(0x98AE08);
    R2Tick& r = g_r2_ring[g_ls_T % 128];
    if (r.tick != g_ls_T || r.epoch != g_ls_epoch) { r.tick = g_ls_T; r.epoch = g_ls_epoch; r.ch.clear(); r.view_pre = r.view_post = 0; }
    if (v != g_r2_last && r.ch.size() < 64) r.ch.emplace_back(g_r2_prev_rva, v);
    g_r2_last = v;
    auto* a = reinterpret_cast<unsigned char*>(ctx.rcx);
    g_r2_prev_rva = a ? static_cast<uint32_t>(*reinterpret_cast<uint64_t*>(a + 8) - reinterpret_cast<uint64_t>(g_base)) : 0;
}
void r2_view(bool post) {   // rng2probe: the main view block (0x1552280, 0x340) at the start / end of each tick
    if (!g_r2_probe || !g_ls_active) return;
    R2Tick& r = g_r2_ring[g_ls_T % 128];
    if (r.tick != g_ls_T || r.epoch != g_ls_epoch) { r.tick = g_ls_T; r.epoch = g_ls_epoch; r.ch.clear(); r.view_pre = r.view_post = 0; }
    uint32_t h = fnv(g_base + 0x1552280, 0x340);
    if (post) r.view_post = h; else { r.view_pre = h; std::memcpy(r.cam, g_base + 0x1552350, 16); std::memcpy(r.cam + 4, g_base + 0x17DF1A8, 16); }
}
void ls_post_tick() {
    r2_view(true);
    if (!g_ls_active) { g_snd_active = false; return; }
    if (g_ff_trace > 0) {
        --g_ff_trace;
        if (g_ff_trace >= 34) {   // dump both players' work for the first ticks after the hit
            unsigned char* p1w = at<unsigned char*>(kPlayerWorkRva);
            for (int k = 0; k < 2; ++k) {
                unsigned char* w = k == 0 ? p1w : g_p2;
                if (!w) continue;
                wchar_t name[64]; std::swprintf(name, 64, L"\\ffdump_%u_p%d.bin", g_ls_T, k + 1);
                if (FILE* f = _wfopen((g_plugin_dir + name).c_str(), L"wb")) { std::fwrite(w, 1, 0x1800, f); std::fclose(f); }
            }
        }
        auto* blk = state_block();
        logf("fftrace: tick %u refresh %u delta %u prev %u clock %u blk+E4 %04X E8 %04X F0 %04X pause %X flags %X",
             g_ls_T, at<uint32_t>(0x15520F8), at<uint32_t>(0x15520FC), at<uint32_t>(0x1552108), blk ? *reinterpret_cast<uint32_t*>(blk + 0x138) : 0,
             blk ? *reinterpret_cast<uint16_t*>(blk + 0xE4) : 0, blk ? *reinterpret_cast<uint16_t*>(blk + 0xE8) : 0, blk ? *reinterpret_cast<uint16_t*>(blk + 0xF0) : 0,
             at<uint32_t>(0x17DBC7C), at<uint32_t>(0x1540048));
    }
    snd_write_through();
    // Desync fingerprint: simulation state only (raw actor memory also holds rendered text and
    // glyph buffers that legitimately differ between copies): which actors exist per level, both
    // RNG seeds, the state block's first 0x200 bytes, and the positions of both players and of
    // every actor running one of the nine guard updates (kGuardTypes, position at +0x60), plus P2's
    // squad record (guardsquad) while it exists. The guards also make the logged part "guard", as do
    // the sensors' seen bits (sensornear). The Nikita and Stinger missiles' positions too (a throttle
    // desync showed nowhere else).
    uint32_t h = 2166136261u;
    auto mix = [&h](const void* p, size_t n) { auto* b = static_cast<const unsigned char*>(p); for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; } };
    uint32_t gh = 2166136261u;
    auto mixg = [&mix, &gh](const void* p, size_t n) { mix(p, n); auto* b = static_cast<const unsigned char*>(p); for (size_t i = 0; i < n; ++i) { gh ^= b[i]; gh *= 16777619u; } };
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
            } else if (upd == reinterpret_cast<uint64_t>(&p2h_thunk)) {
                auto it = g_p2h_orig.find(p); if (it != g_p2h_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&dir_thunk)) {
                auto it = g_dir_orig.find(p); if (it != g_dir_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&l8_thunk)) {
                auto it = g_l8_orig.find(p); if (it != g_l8_orig.end()) upd = it->second;
            } else if (upd == reinterpret_cast<uint64_t>(&c7_thunk)) {
                auto it = g_c7_orig.find(p); if (it != g_c7_orig.end()) upd = it->second;            } else if (upd == reinterpret_cast<uint64_t>(&inert_update)) {
                upd = reinterpret_cast<uint64_t>(g_base) + 0x57C440;   // P2's inert hands (model switch): a mod address differs per copy
            }
            uint32_t u = upd ? static_cast<uint32_t>(upd - reinterpret_cast<uint64_t>(g_base)) : 0;
            bool clock = (lvl == 0 && u == 0x084C30) || (lvl == 11 && u == 0x084C90);
            if (upd && !clock) {
                mix(&lvl, 4); mix(&u, 4);
                for (int b = 0; b < 4; ++b) { lvh[lvl] ^= (u >> (8 * b)) & 0xFF; lvh[lvl] *= 16777619u; }
                ++lvc[lvl];
                parts.list[lvl].push_back(u);
                if (int t = lvl == 6 ? guard_type(u) : -1; t >= 0) {
                    mixg(p + 0x60, 12);
                    // the hold-up owner (guardhold) of a held guard; a record left by a freed actor is never
                    // mixed: a new actor at its address is not held (W+0x334 = 0x200 only from 0x19EC10 / 0x19ECC0)
                    if (g_guard_hold && (*reinterpret_cast<uint32_t*>(p + kGuardTypes[t].woff + 0x334) & 0x200)) {
                        auto it = g_hold_owner.find(p);
                        uint8_t o = it == g_hold_owner.end() ? 0 : it->second;
                        mixg(&o, 1);
                    }
                    // the missile-watch owner (guardmissile) of a guard watching a missile (W+0x3F4 7 / W+0x3F8 0x56)
                    if (g_guard_missile && missile_watching(p + kGuardTypes[t].woff)) {
                        auto it = g_missile_owner.find(p);
                        uint8_t o = it == g_missile_owner.end() ? 0 : it->second;
                        mixg(&o, 1);
                    }
                }
                // missiles: the Nikita's position (+0x40, as diag.nikita) and throttle word +0x6A (INFERRED),
                // the Stinger's position (+0x60; INFERRED: 0x4A89AA lea rsi,[rcx+0x60])
                if (u == 0x4EA050) { mix(p + 0x40, 12); mix(p + 0x6A, 2); }
                else if (u == 0x4A88E0) mix(p + 0x60, 12);
                // sensors (sensornear): the cone's seen bits without bit 4 (from the main view, may differ
                // per copy) and the camera's state byte +0x9F5; a sensor that chose differently shows here
                if (int t = g_sensor_near ? sensor_type(u) : -1; t >= 0) {
                    uint32_t seen = *reinterpret_cast<uint32_t*>(p + kSensorTypes[t].cone + 0x4C) & ~0x4u;
                    mixg(&seen, 4);
                    if (u == 0x3A8720) mixg(p + 0x9F5, 1);
                }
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
    parts.rng0 = at<uint32_t>(0x85278C); parts.rng1 = at<uint32_t>(0x16CB9C4); parts.rng2 = at<uint32_t>(0x98AE08);
    parts.block = state_block() ? fnv(state_block(), 0x200) : 0;
    if (state_block()) std::memcpy(parts.head, state_block(), 0x200); else std::memset(parts.head, 0, 0x200);
    parts.p1 = at<unsigned char*>(kPlayerWorkRva) ? fnv(at<unsigned char*>(kPlayerWorkRva) + 0x60, 12) : 0;
    parts.p2 = g_p2 ? fnv(g_p2 + 0x60, 12) : 0;
    if (g_squad.on) mixg(g_squad.f, sizeof g_squad.f);   // P2's squad record: sim state, made the same way on both copies
    parts.guard = gh;
    mix(g_base + 0x85278C, 4); mix(g_base + 0x16CB9C4, 4);   // the effect RNG [0x98AE08] is a logged part only (see sync_restart)
    mix(g_base + 0x1540048, 8);   // game-status word (the camera director writes bit 0x40)
    if (auto* blk = state_block()) mix(blk, 0x200);
    if (auto* w = at<unsigned char*>(kPlayerWorkRva)) mix(w + 0x60, 12);
    if (g_p2) mix(g_p2 + 0x60, 12);
    if (g_fp_sound) mix(&parts.snd, 4);   // config "fpsound 1" (diagnostic): flag real-time sound state differences too
    FpSlot& f = g_fp_local[g_ls_T % kRing];
    f.epoch = g_ls_epoch; f.tick = g_ls_T; f.have = true; f.fp = h;
    ls_check_fp(g_ls_T);
    ++g_ls_T;
    dl_control();   // host: adapt the guest delay (announces a change for a later tick)
}

extern unsigned char* g_menu_drv; extern uint64_t g_menu_drv_frame; extern int g_lobby_state, g_lobby_row, g_lobby_mode; extern bool g_lobby_open, g_lobby_suppress;
extern std::string g_lobby_ip, g_lobby_port, g_lobby_msg; bool main_menu_idle(); extern uint64_t g_lobby_draws;
void register_ls_methods(coopbridge::Server& s) {
    // Sound audition: play effect `id` on both copies (through this copy's next lockstep input; a
    // session with lockstep running). `label`: a toast on this copy.
    s.Register("snd.play", [](const Value& p) {
        extern uint16_t g_snd_req; extern uint64_t g_snd_played; extern uint32_t g_snd_last;
        int id = static_cast<int>(p.get("id").asNumber(0));
        if (!g_session || !g_ls_active) throw coopbridge::Error(-32000, "needs a co-op session with lockstep running");
        if (id < 1 || id > 0x7FF) throw coopbridge::Error(-32602, "id 1..0x7FF");
        g_snd_req = static_cast<uint16_t>(id);
        static std::string lb; lb = p.get("label").asString(""); if (!lb.empty()) toast(lb.c_str());
        Value v = Value::object(); v.set("queued", true); v.set("played", static_cast<double>(g_snd_played)); v.set("last", static_cast<double>(g_snd_last)); return v;
    });
    s.Register("ui.toast", [](const Value& p) {
        static std::string tb; tb = p.get("text").asString(""); toast(tb.c_str());
        return Value::object();
    });
    // Test: set this player's name as the panel's NAME row does (kept in mgs2coop_lobby.txt).
    s.Register("lobby.name", [](const Value& p) {
        if (g_lobby_state != 0) throw coopbridge::Error(-32000, "only on the panel, before hosting or joining");
        g_my_name = name_clean(p.get("name").asString("")); lobby_prefs_save(0);
        Value v = Value::object(); v.set("name", g_my_name); return v;
    });
    // Test / diagnostic: the life bars (gauge list [0x16E9B20], next at +0x40): label, width, owner.
    s.Register("hud.gauges", [](const Value&) {
        Value v = Value::object(), list = Value::array();
        auto* p1w = at<unsigned char*>(kPlayerWorkRva);
        auto* g = at<unsigned char*>(0x16E9B20);
        int n = std::min(at<int>(0x16E9B18), 32);
        for (int i = 0; g && i < n; ++i) {
            if (readable_span(g, 0x70) < 0x70) break;
            Value e = Value::object(); char b[24];
            std::snprintf(b, sizeof b, "%p", static_cast<void*>(g)); e.set("at", std::string(b));
            e.set("owner", std::string(p1w && g == p1w + 0x390 ? "p1" : g_p2 && g == g_p2 + 0x390 ? "p2" : "other"));
            char nm[16]; std::memcpy(nm, g, 16); nm[15] = 0; e.set("name", std::string(nm));
            e.set("kind", static_cast<double>(*reinterpret_cast<uint16_t*>(g + 0x24))); e.set("flags", static_cast<double>(*reinterpret_cast<uint16_t*>(g + 0x26)));
            e.set("width", static_cast<double>(*reinterpret_cast<int*>(g + 0x5C)));
            e.set("widthExpected", static_cast<double>(reinterpret_cast<int (*)(const char*)>(g_base + 0x577630)(nm)));
            list.push(e);
            g = *reinterpret_cast<unsigned char**>(g + 0x40);
        }
        v.set("gauges", list); v.set("p1name", g_name[0]); v.set("p2name", g_name[1]); v.set("name", g_my_name); v.set("session", g_session);
        v.set("writes", static_cast<double>(g_name_writes));
        return v;
    });
    s.Register("lobby.state", [](const Value&) {
        Value v = Value::object();
        char b[32];
        std::snprintf(b, sizeof b, "%p", static_cast<void*>(g_menu_drv)); v.set("drv", std::string(b));
        v.set("drvAge", static_cast<double>(g_frames - g_menu_drv_frame));
        if (g_menu_drv) { v.set("drv78", static_cast<double>(*reinterpret_cast<int*>(g_menu_drv + 0x78))); v.set("drv7C", static_cast<double>(*reinterpret_cast<int*>(g_menu_drv + 0x7C))); }
        v.set("idle", main_menu_idle()); v.set("open", g_lobby_open); v.set("suppress", g_lobby_suppress);
        v.set("state", static_cast<double>(g_lobby_state)); v.set("row", static_cast<double>(g_lobby_row)); v.set("mode", static_cast<double>(g_lobby_mode));
        v.set("name", g_my_name); v.set("nameEdit", g_name_edit); v.set("p1name", g_name[0]); v.set("p2name", g_name[1]);
        v.set("ip", g_lobby_ip); v.set("port", g_lobby_port); v.set("msg", g_lobby_msg); v.set("p2look", g_p2_random && g_lobby_state != 3 && g_lobby_state != 4 ? std::string("random") : g_p2_model_label); v.set("p2lookNow", g_p2_model_label); v.set("pingMs", static_cast<double>(rtt_pct(50))); v.set("ping90", static_cast<double>(rtt_pct(90))); v.set("delay", static_cast<double>(g_ls_delay)); v.set("hostDelay", static_cast<double>(host_delay())); v.set("session", g_session);
        v.set("role", static_cast<double>(g_ls_role)); v.set("active", g_ls_active); v.set("draws", static_cast<double>(g_lobby_draws));
        v.set("nonce", static_cast<double>(g_session_nonce)); v.set("sockConnected", g_sock_connected); v.set("sockOpen", g_sock != INVALID_SOCKET);
        { extern std::string g_end_reason; v.set("endReason", g_end_reason); }
        std::snprintf(b, sizeof b, "%llX", static_cast<unsigned long long>(at<uint64_t>(0x1541068) - reinterpret_cast<uint64_t>(g_base))); v.set("fontUpd", std::string(b));
        std::snprintf(b, sizeof b, "%llX/%llX", static_cast<unsigned long long>(at<uint64_t>(0x15410C8)), static_cast<unsigned long long>(at<uint64_t>(0x15410D8))); v.set("fontBuf", std::string(b));
        v.set("keyF8", static_cast<double>(reinterpret_cast<int*>(g_base + 0x167D8D0)[0x77]));
        {   // the open look list (the guest's in game, else the panel's): cursor line, first line shown, the cursor's look ("random" / label)
            const LookPicker& lp = g_lp_game.open ? g_lp_game : g_lp_panel;
            Value pk = Value::object();
            pk.set("open", lp.open); pk.set("ingame", g_lp_game.open); pk.set("p1", lp.open && lp.p1); pk.set("cur", static_cast<double>(lp.cur)); pk.set("top", static_cast<double>(lp.top));
            pk.set("window", static_cast<double>(lp.window)); pk.set("label", lp.open ? picker_label(lp) : std::string());
            pk.set("release", g_look_release); pk.set("picks", static_cast<double>(g_look_picks)); pk.set("applied", static_cast<double>(g_look_applied)); pk.set("refused", static_cast<double>(g_look_refused));
            if (lp.open) {   // the lines in order: "random", a label ("" = P1's look), "-GROUP" for a header
                Value lines = Value::array();
                for (auto& e : look_lines(lp)) lines.push(Value(e.kind == 0 ? std::string("-") + kGroupName[e.look] : e.kind == 1 ? std::string("random") : std::string(kLooks[e.look].label)));
                pk.set("lines", lines);
            }
            v.set("lookPicker", pk); v.set("modelswitch", static_cast<double>(g_model_switch));
        }
        // P1's look (experimental): the setting ("" area default), this copy's own pick, and what P1 was
        // last built with ("" none; p1lookTag as in the lockstep packets)
        v.set("p1look", g_p1_model_label); v.set("p1lookOwn", g_p1_own_label);
        v.set("p1lookOn", g_p1_look_on ? g_p1_look_label : std::string()); v.set("p1lookTag", static_cast<double>(g_p1_look_tag));
        return v;
    });
    // Test: the look catalogue (labels, names, groups, flags), so tests need no list of their own.
    s.Register("lobby.looks", [](const Value&) {
        Value list = Value::array();
        for (int i = 0; i < kLookCount; ++i) {
            Value e = Value::object();
            e.set("index", static_cast<double>(i)); e.set("label", std::string(kLooks[i].label)); e.set("name", std::string(kLooks[i].name));
            e.set("group", std::string(kGroupName[kLooks[i].group])); e.set("bar", std::string(kLooks[i].bar));
            e.set("tested", (kLooks[i].flags & LF_TESTED) != 0); e.set("p1", (kLooks[i].flags & LF_P1) != 0);
            e.set("rhair", (kLooks[i].flags & LF_RHAIR) != 0); e.set("wig", (kLooks[i].flags & LF_WIG) != 0); e.set("accessories", static_cast<double>(kLooks[i].nacc));
            list.push(e);
        }
        Value v = Value::object(); v.set("looks", list); return v;
    });
    // Test: pick a look by label as the lists do: on the panel (before hosting or joining; "random" =
    // RANDOM) it sets P2 LOOK; in game (the guest, modelswitch 2) it asks for the change like a pick
    // in the in-game list (the same checks; the tick decides on both copies).
    s.Register("lobby.pickLook", [](const Value& p) {
        std::string lab = p.get("label").asString("");
        Value v = Value::object();
        if (look_menu_allowed()) {
            int i = look_find(lab);
            if (i < 0) throw coopbridge::Error(-32602, "no such look: " + lab);
            const char* why = look_game_pick(i);
            v.set("ingame", true); v.set("queued", !*why); v.set("why", std::string(why));
            return v;
        }
        if (g_ls_active || g_lobby_state != 0) throw coopbridge::Error(-32000, "only on the panel before hosting or joining, or in game as the guest with modelswitch 2");
        if (lab != "random" && look_find(lab) < 0) throw coopbridge::Error(-32602, "no such look: " + lab);
        panel_look_pick(lab);
        v.set("ingame", false); v.set("p2look", g_p2_random ? std::string("random") : g_p2_model_label);
        return v;
    });
    // Test: the host's P1 LOOK (TEST) pick by label ("" or "area": the area's model), as the panel's
    // list does (HOST mode, before hosting); applied at P1's next construction.
    s.Register("lobby.pickP1Look", [](const Value& p) {
        std::string lab = p.get("label").asString("");
        if (lab == "area") lab.clear();
        if (g_ls_active || g_lobby_state != 0 || g_lobby_mode != 0) throw coopbridge::Error(-32000, "only on the panel in HOST mode before hosting");
        if (!lab.empty() && !look_flag(lab, LF_P1)) throw coopbridge::Error(-32602, "not a P1 look: " + lab);
        panel_p1_look_pick(lab);
        Value v = Value::object(); v.set("p1look", g_p1_model_label); return v;
    });
    s.Register("ls.kill", [](const Value& p) {   // test: lethal damage to P1 (who 1) or P2 (who 2) at lockstep tick 'tick' of this epoch
        g_kill_who = static_cast<int>(p.get("who").asNumber(1)); g_kill_tick = static_cast<uint32_t>(p.get("tick").asNumber(0)); g_kill_epoch = g_ls_epoch;
        Value v = Value::object(); v.set("epoch", static_cast<double>(g_kill_epoch)); v.set("tick", static_cast<double>(g_kill_tick)); return v;
    });
    // test: {who 1|2, kind "weapon"|"item", id, count, tick, force}: applied at that tick of this epoch.
    // Reply: queued, or refused with the reason for a bad who / id (the same on both copies). Whether
    // the gear's model is loaded is decided only at the tick (ls_apply_gives, the same point of the
    // tick on both copies): each copy answers at its own wall time, and during a stage load one copy's
    // cache can already hold a model the other's does not yet, so a refusal here could queue the give
    // on one copy only. The reply's 'model' is what this copy's cache holds now, for information;
    // force:1 gives it anyway, the model guard then skips the build.
    s.Register("ls.place", [](const Value& p) {   // test: {who, x, y, z, tick} on both copies
        PlaceReq r{static_cast<int>(p.get("who").asNumber(2)), static_cast<float>(p.get("x").asNumber(0)), static_cast<float>(p.get("y").asNumber(0)),
                   static_cast<float>(p.get("z").asNumber(0)), g_ls_epoch, static_cast<uint32_t>(p.get("tick").asNumber(0))};
        g_places.push_back(r);
        Value v = Value::object(); v.set("queued", true); v.set("epoch", static_cast<double>(r.epoch)); v.set("tick", static_cast<double>(r.tick)); v.set("now", static_cast<double>(g_ls_T)); return v;
    });
    s.Register("ls.give", [](const Value& p) {
        GiveReq g{static_cast<int>(p.get("who").asNumber(1)), p.get("kind").asString("item") == "weapon" ? 0 : 1,
                  static_cast<int>(p.get("id").asNumber(0)), static_cast<int>(p.get("count").asNumber(1)), g_ls_epoch,
                  static_cast<uint32_t>(p.get("tick").asNumber(0)), p.get("force").asNumber(0) != 0};
        Value v = Value::object();
        std::string why, miss;
        if (g.who != 1 && g.who != 2) why = "who must be 1 or 2";
        else if (g.id < 0 || g.id > (g.kind == 0 ? 21 : 40)) why = "id out of range";
        if (why.empty()) miss = gear_missing_model(g.kind, g.id);
        if (!why.empty()) logf("give: refused (who %d, %s %d): %s", g.who, g.kind == 0 ? "weapon" : "item", g.id, why.c_str());
        else g_gives.push_back(g);
        v.set("queued", why.empty()); v.set("refused", !why.empty()); v.set("reason", why);
        v.set("model", miss.empty() ? std::string("ok") : "missing: " + miss + (g.force ? " (forced)" : " (now; decided at the tick)"));
        v.set("epoch", static_cast<double>(g.epoch)); v.set("tick", static_cast<double>(g.tick)); v.set("now", static_cast<double>(g_ls_T)); return v;
    });
    // test: {who 1|2, kind "weapon"|"item", id, tick, force}: equip (id 0: unequip) at that tick of this
    // epoch, as the menus' setters do (ls_apply_equips). Reply: queued, or refused for a bad who / id;
    // ownership and the model are checked only at the tick (the same point on both copies).
    s.Register("ls.equip", [](const Value& p) {
        EquipReq q{static_cast<int>(p.get("who").asNumber(1)), p.get("kind").asString("item") == "weapon" ? 0 : 1,
                   static_cast<int>(p.get("id").asNumber(0)), g_ls_epoch, static_cast<uint32_t>(p.get("tick").asNumber(0)), p.get("force").asNumber(0) != 0};
        std::string why;
        if (q.who != 1 && q.who != 2) why = "who must be 1 or 2";
        else if (q.id < 0 || q.id > (q.kind == 0 ? 21 : 40)) why = "id out of range";
        if (!why.empty()) logf("equip: refused (who %d, %s %d): %s", q.who, q.kind == 0 ? "weapon" : "item", q.id, why.c_str());
        else g_equips.push_back(q);
        Value v = Value::object();
        v.set("queued", why.empty()); v.set("refused", !why.empty()); v.set("reason", why);
        v.set("epoch", static_cast<double>(q.epoch)); v.set("tick", static_cast<double>(q.tick)); v.set("now", static_cast<double>(g_ls_T)); return v;
    });
    // test: {set "hfb", on 1|0, tick, dry}: switch a gear set on (loaded at that tick and again after
    // every area change) or off, at that lockstep tick of this epoch on both copies (ls_apply_gearloads).
    // Reply: queued, or refused for an unknown set (the same on both copies); 'prepared' says whether
    // this copy could read the set's files (read now: no game state changes). dry:1 only reads the
    // files and queues nothing: a copy that cannot read them would load nothing at the tick, so the
    // test asks both copies first and switches the set on only when both have them.
    s.Register("ls.gearload", [](const Value& p) {
        GearReq q{p.get("set").asString("hfb"), p.get("on").asNumber(1) != 0, g_ls_epoch, static_cast<uint32_t>(p.get("tick").asNumber(0))};
        bool dry = p.get("dry").asNumber(0) != 0;
        Value v = Value::object();
        std::string why;
        if (!gear_src(q.set)) why = "unknown set";
        if (!why.empty()) logf("gear: ls.gearload refused (set %s): %s", q.set.c_str(), why.c_str());
        else {
            auto& P = gear_prepare(q.set);
            v.set("prepared", P.ok); v.set("prepareError", P.error);
            if (!dry) g_gear_reqs.push_back(q);
        }
        v.set("queued", why.empty() && !dry); v.set("refused", !why.empty()); v.set("reason", why);
        v.set("epoch", static_cast<double>(q.epoch)); v.set("tick", static_cast<double>(q.tick)); v.set("now", static_cast<double>(g_ls_T)); return v;
    });
    // diagnostic (read-only): each gear set: switched on, its last load result, whether its files were
    // read, and which of its models (kms key 0x0A000000|hash) this copy's cache holds now.
    s.Register("diag.gear", [](const Value&) {
        Value v = Value::object();
        for (auto& c : kGearCatalogue) {
            Value o = Value::object(), pres = Value::object();
            o.set("on", gear_is_on(c.label));
            auto lt = g_gear_last.find(c.label); o.set("last", lt == g_gear_last.end() ? std::string("") : lt->second);
            auto gt = g_gear.find(c.label); o.set("prepared", gt != g_gear.end() && gt->second.ok);
            int n = 0, have = 0;
            for (uint32_t k : c.keys) {
                if (!k) continue;
                char b[16]; std::snprintf(b, sizeof b, "%06X", k);
                bool h = cache_find(0x0A000000u | k) != nullptr;
                pres.set(b, h); ++n; have += h ? 1 : 0;
            }
            o.set("present", pres); o.set("all", have == n);
            v.set(c.label, o);
        }
        // the blade plugin's state (gear loader comment): weapon table entry 13's ctor [0x97E798]
        // (0 until NewPluginBlade 0x519D30 runs), BladeMngAlive [0x16E8F9C] and the attack hook
        // [0x17DF6D8] of the player context live now (rva, 0 when unset)
        auto rva = [](uint64_t a) { return a ? static_cast<double>(a - reinterpret_cast<uintptr_t>(g_base)) : 0.0; };
        Value b = Value::object();
        b.set("ctor", rva(at<uint64_t>(0x97E798)));
        b.set("mngAlive", static_cast<double>(at<uint32_t>(0x16E8F9C)));
        b.set("attackHook", rva(at<uint64_t>(0x17DF6D8)));
        v.set("blade", b);
        return v;
    });
    // diagnostic (read-only): each player's item screen prims (item_prims: goggle filter, goggle / Stinger
    // / Nikita HUD line buffers, PSG-1 scope overlay) with their flags, whether a thermal filter exists, the
    // thermal render word [0x15521CC] as the game left it, and P2's HUDs whose layouts are relabelled.
    s.Register("diag.itemprims", [](const Value&) {
        Value v = Value::object();
        for (int who = 1; who <= 2; ++who) {
            Value arr = Value::array();
            std::vector<unsigned char*> prims; bool therm = false;
            if (who == 1 || g_p2) item_prims(who, prims, therm);
            for (auto* p : prims) { char b[40]; std::snprintf(b, sizeof b, "%p:%08X", static_cast<void*>(p), p ? *reinterpret_cast<uint32_t*>(p) : 0u); arr.push(Value(std::string(b))); }
            v.set(who == 1 ? "p1" : "p2", arr); v.set(who == 1 ? "p1Thermal" : "p2Thermal", therm);
        }
        char b[16]; std::snprintf(b, sizeof b, "%08X", at<uint32_t>(0x15521CC)); v.set("thermWord", std::string(b));
        v.set("p2Huds", static_cast<double>(p2_layout_huds().size()));
        return v;
    });
    // test (read-only): each player's Nikita missile ([0x16E8950] in P1's live / P2's saved globals):
    // pointer, adopted, index +0x5A0, pad (+0x598 as an rva), state +0x5AC, angles +0x60/+0x62,
    // position +0x40, its camera's slot (+0xA4) and on word (+0x2C), whether a slot chose it; the
    // per-player state slot [0x17DF7E4], fuel words, status bits [0x17DF7D0] & 0x104.
    s.Register("diag.nikita", [](const Value&) {
        Value v = Value::object();
        auto* dir = at<unsigned char*>(0x1540C40);
        auto chosen = [&](int slot) { return dir ? *reinterpret_cast<unsigned char**>(dir + 0x40 + slot * 0xBD0 + 0xBB0) : nullptr; };
        for (int who = 1; who <= 2; ++who) {
            if (who == 2 && !g_p2) continue;
            Value o = Value::object();
            unsigned char* m = who == 1 ? at<unsigned char*>(0x16E8950) : p2_missile();
            uint32_t slot7e4 = 0, wbits = 0; uint16_t fuel[2] = {};
            if (who == 1) { slot7e4 = at<uint32_t>(0x17DF7E4); std::memcpy(fuel, g_base + 0x17DF7E0, 4); wbits = at<uint32_t>(0x17DF7D0) & kWeaponBitsPerPlayer; }
            else {
                if (auto* q = p2_saved_global(0x17DF7E4)) std::memcpy(&slot7e4, q, 4);
                std::memcpy(fuel, g_base + 0x17DF7E0, 2);
                if (auto* q = p2_saved_global(0x17DF7E2)) std::memcpy(fuel + 1, q, 2);
                wbits = g_wb_p2;
            }
            char b[64];
            std::snprintf(b, sizeof b, "%p", static_cast<void*>(m)); o.set("missile", std::string(b));
            o.set("state7E4", static_cast<double>(slot7e4)); o.set("fuelMax", static_cast<double>(fuel[0])); o.set("fuelLeft", static_cast<double>(fuel[1]));
            std::snprintf(b, sizeof b, "%X", wbits); o.set("bits7D0", std::string(b));
            // the player index [0x17DF7E8] (P2's must stay 1), the Nikita action state work+0xCA0
            // (6 steering) and the launcher event word work+0xB94 (1 hold, 2 fire)
            int32_t pidx = at<int32_t>(0x17DF7E8);
            if (who == 2) if (auto* q = p2_saved_global(0x17DF7E8)) std::memcpy(&pidx, q, 4);
            o.set("playerIndex", static_cast<double>(pidx));
            if (unsigned char* w = who == 1 ? at<unsigned char*>(kPlayerWorkRva) : g_p2) {
                o.set("nikState", static_cast<double>(*reinterpret_cast<int32_t*>(w + 0xCA0)));
                o.set("event", static_cast<double>(*reinterpret_cast<int32_t*>(w + 0xB94)));
            }
            if (m && is_upd(m, 0x4EA050)) {
                o.set("adopted", g_p2h_orig.count(m) != 0);
                o.set("index", static_cast<double>(*reinterpret_cast<int32_t*>(m + 0x5A0)));
                uint64_t padp = *reinterpret_cast<uint64_t*>(m + 0x598);
                std::snprintf(b, sizeof b, "%X", static_cast<uint32_t>(padp - reinterpret_cast<uint64_t>(g_base))); o.set("pad", std::string(b));
                std::snprintf(b, sizeof b, "%X", *reinterpret_cast<uint32_t*>(m + 0x5AC)); o.set("flags", std::string(b));
                o.set("yaw", static_cast<double>(*reinterpret_cast<int16_t*>(m + 0x60))); o.set("pitch", static_cast<double>(*reinterpret_cast<int16_t*>(m + 0x62)));
                Value pos = Value::array(); for (int k = 0; k < 3; ++k) pos.push(Value(static_cast<double>(*reinterpret_cast<float*>(m + 0x40 + k * 4)))); o.set("pos", pos);
                std::snprintf(b, sizeof b, "%X", *reinterpret_cast<uint32_t*>(m + 0x100)); o.set("rooms", std::string(b));
                o.set("speed", static_cast<double>(*reinterpret_cast<int16_t*>(m + 0x6A)));   // INFERRED: the throttle word (0x4EBFE7)
                if (auto* cam = *reinterpret_cast<unsigned char**>(m + 0x5C8)) {
                    o.set("camSlot", static_cast<double>(*reinterpret_cast<int32_t*>(cam + 0xA4)));
                    o.set("camOn", static_cast<double>(*reinterpret_cast<int32_t*>(cam + 0x2C)));
                    o.set("chosenBySlot0", chosen(0) == cam); o.set("chosenBySlot1", chosen(1) == cam);
                }
            }
            v.set(who == 1 ? "p1" : "p2", o);
        }
        // the mouse throttle (nikmouse): this tick's agreed terms and the ticks with a moved flag, per player
        v.set("nikmouse", g_nik_mouse_on); v.set("mouseActive", nik_mouse());
        Value mo = Value::array(), mt = Value::array(), mm = Value::array();
        for (int k = 0; k < 2; ++k) {
            mo.push(Value(static_cast<double>(g_nik_mouse[k]))); mt.push(Value(static_cast<double>(g_nik_mouse_ticks[k]))); mm.push(Value(static_cast<double>(g_nik_moved[k])));
        }
        v.set("mouse", mo); v.set("mouseTicks", mt); v.set("moved", mm);
        v.set("pokeFrames", static_cast<double>(g_mpoke_frames));
        v.set("termHooked", static_cast<bool>(g_nik_term_mid));
        return v;
    });
    // test aid, this copy only (deliberately not agreed between the copies): {act 2|3, value, frames,
    // table 0|1}: for the next 'frames' lockstep captures this copy reads mouse action 'act' as 'value'.
    // table 0: only the captured Nikita throttle (the lockstep path); table 1: the PC action slot itself,
    // so the game's own readers (first-person mouse look, the throttle with nikmouse 0) see it too.
    s.Register("ls.mousepoke", [](const Value& p) {
        int act = static_cast<int>(p.get("act").asNumber(3));
        if (act != 2 && act != 3) throw coopbridge::Error(-32602, "act must be 2 or 3");
        g_mpoke_act = act; g_mpoke_val = static_cast<uint32_t>(static_cast<int32_t>(p.get("value").asNumber(40)));
        g_mpoke_table = p.get("table").asNumber(0) != 0; g_mpoke_frames = std::max(0, static_cast<int>(p.get("frames").asNumber(20)));
        Value v = Value::object(); v.set("queued", true); v.set("tick", static_cast<double>(g_ls_T)); v.set("delay", static_cast<double>(my_delay()));   // this copy's captures run 'delay' ticks later
        v.set("slot", pc_action_held(static_cast<uint32_t>(act)) != nullptr); v.set("active", nik_mouse());
        return v;
    });
    // diagnostic (read-only): the Stinger per player (see "Stinger per player"): lock [0x17DF6D0], the
    // HUD's candidate [0x1675400] and stage [0x1675414], bits [0x17DF7D0] & 0x201, gate / count
    // [0x16E83F0] / [0x16E83F4] (live for P1, P2's saved copy for P2), and the missiles (real update
    // 0x4A88E0) with their adopted flag and position +0x60.
    s.Register("diag.stinger", [](const Value&) {
        Value v = Value::object();
        char b[64];
        auto g64 = [](int who, uint32_t rva) { uint64_t x = 0; if (who == 1) std::memcpy(&x, g_base + rva, 8); else if (auto* q = p2_saved_global(rva)) std::memcpy(&x, q, 8); return x; };
        auto g32 = [](int who, uint32_t rva) { uint32_t x = 0; if (who == 1) std::memcpy(&x, g_base + rva, 4); else if (auto* q = p2_saved_global(rva)) std::memcpy(&x, q, 4); return x; };
        for (int who = 1; who <= 2; ++who) {
            if (who == 2 && !g_p2) continue;
            Value o = Value::object();
            std::snprintf(b, sizeof b, "%llX", static_cast<unsigned long long>(g64(who, 0x17DF6D0))); o.set("lock", std::string(b));
            std::snprintf(b, sizeof b, "%llX", static_cast<unsigned long long>(g64(who, 0x1675400))); o.set("candidate", std::string(b));
            o.set("stage", static_cast<double>(static_cast<int32_t>(g32(who, 0x1675414))));
            uint32_t bits = who == 1 ? at<uint32_t>(0x17DF7D0) & 0x201 : g_wb_p2 & 0x201;
            std::snprintf(b, sizeof b, "%X", bits); o.set("bits", std::string(b));
            o.set("gate", static_cast<double>(g32(who, 0x16E83F0))); o.set("count", static_cast<double>(g32(who, 0x16E83F4)));
            int32_t pidx = static_cast<int32_t>(g32(who, 0x17DF7E8)); o.set("playerIndex", static_cast<double>(pidx));
            v.set(who == 1 ? "p1" : "p2", o);
        }
        Value ms = Value::array();
        auto* hdr = g_base + 0x1674DA0 + 8 * 0x78;
        auto* p = *reinterpret_cast<unsigned char**>(hdr);
        for (int k = 0; p && p != hdr && k < 2000; ++k, p = *reinterpret_cast<unsigned char**>(p)) {
            if (!is_upd(p, 0x4A88E0)) continue;
            Value m = Value::object();
            std::snprintf(b, sizeof b, "%p", static_cast<void*>(p)); m.set("actor", std::string(b));
            m.set("adopted", g_p2h_orig.count(p) != 0);
            Value pos = Value::array(); for (int i = 0; i < 3; ++i) pos.push(Value(static_cast<double>(*reinterpret_cast<float*>(p + 0x60 + i * 4)))); m.set("pos", pos);
            ms.push(m);
        }
        v.set("missiles", ms);
        v.set("adopts", static_cast<double>(g_stg_adopts)); v.set("lockHits", static_cast<double>(g_stglock_hits));
        v.set("adoptHooked", static_cast<bool>(g_stgmsl_mid)); v.set("lockHooked", static_cast<bool>(g_stglock_mid));
        return v;
    });
    // test (read-only): {kind "weapon"|"item", id}: the active character's count of that id for P1
    // (live block) and P2 (its swapped-out copy), and both players' equipped weapon / item ids
    // (+0x104 / +0x106).
    s.Register("ls.inv", [](const Value& p) {
        Value v = Value::object();
        unsigned char* live = state_block();
        if (!live) throw coopbridge::Error(-32000, "no state block");
        bool snake = (*reinterpret_cast<uint16_t*>(live + 6) & 0x1000) != 0;
        int kind = p.get("kind").asString("item") == "weapon" ? 0 : 1, id = static_cast<int>(p.get("id").asNumber(0));
        if (id < 0 || id > (kind == 0 ? 21 : 40)) throw coopbridge::Error(-32602, "id out of range");
        uint32_t off = (kind == 0 ? (snake ? 0x15C : 0x2AC) : (snake ? 0x1EC : 0x33C)) + id * 2;
        auto i16 = [](const unsigned char* b, uint32_t o) { int16_t x; std::memcpy(&x, b + o, 2); return static_cast<double>(x); };
        v.set("set", snake ? "Snake" : "Raiden");
        v.set("p1", i16(live, off)); v.set("p1Weapon", i16(live, 0x104)); v.set("p1Item", i16(live, 0x106));
        v.set("p2Exists", g_p2 != nullptr);
        if (g_p2) { v.set("p2", i16(g_p2_saved.block, off)); v.set("p2Weapon", i16(g_p2_saved.block, 0x104)); v.set("p2Item", i16(g_p2_saved.block, 0x106)); }
        return v;
    });
    s.Register("ls.warp", [](const Value& p) {   // test warp (host): {area}
        int32_t xyz[3] = {static_cast<int32_t>(p.get("x").asNumber(0)), static_cast<int32_t>(p.get("y").asNumber(0)), static_cast<int32_t>(p.get("z").asNumber(0))};
        bool pos = p.get("pos").asNumber(0) != 0;
        const char* why = warp_request(p.get("area").asString(""), pos ? xyz : nullptr);
        Value v = Value::object(); v.set("ok", !*why); v.set("why", why); v.set("tick", static_cast<double>(g_wp.tick)); return v;
    });
    s.Register("ls.delay", [](const Value& p) {   // test (host): {value[, inTicks]}: announce a guest delay change (inTicks: not before T + inTicks)
        int value = static_cast<int>(p.get("value").asNumber(0));
        uint32_t in = static_cast<uint32_t>(std::clamp(static_cast<int>(p.get("inTicks").asNumber(0)), 0, 100000));
        const char* why = dl_announce(value, "bridge ls.delay", in);
        Value v = Value::object(); v.set("ok", !*why); v.set("why", why); v.set("seq", static_cast<double>(g_dl.seq)); v.set("tick", static_cast<double>(g_dl.tick));
        v.set("value", static_cast<double>(g_dl.value)); v.set("now", static_cast<double>(g_ls_T)); v.set("delay", static_cast<double>(guest_delay()));
        return v;
    });
    s.Register("ls.adapt", [](const Value& p) {   // {on: true|false|null (null: back to the config), min, max, lo}: the host's controller; returns ls.state's "adapt"
        if (p.find("on")) g_dl_override = p.get("on").isNull() ? -1 : p.get("on").asBool(false) ? 1 : 0;
        if (!p.get("min").isNull()) g_dl_min = std::clamp(static_cast<int>(p.get("min").asNumber(1)), 1, 15);
        if (!p.get("max").isNull()) g_dl_max = std::clamp(static_cast<int>(p.get("max").asNumber(15)), 1, 15);
        if (!p.get("lo").isNull()) g_dl_lo_ms = std::clamp(static_cast<int>(p.get("lo").asNumber(25)), 0, 200);
        if (p.get("unfreeze").asBool(false)) g_dl_frozen_until = 0;
        return dl_value();
    });
    s.Register("sync.force", [](const Value&) {   // test: pause co-op as if the games differed (the next F8 restarts both)
        ls_refuse("TEST", 1);
        Value v = Value::object(); v.set("off", g_ls_off); return v;
    });
    s.Register("camview.ranges", [](const Value&) {   // the .data ranges the guest's view setup is known to write
        Value arr = Value::array();
        for (auto& r : g_rv_ranges) { char b[40]; std::snprintf(b, sizeof b, "%06X+%X", kDataRva + r.first, r.second); arr.push(Value(std::string(b))); }
        Value v = Value::object(); v.set("ranges", arr); v.set("learning", static_cast<double>(g_rv_learn)); v.set("frames", static_cast<double>(g_rv_frames)); return v;
    });
    s.Register("diag.rng2", [](const Value& p) {   // effect-RNG changes per tick: [[update rva, value after], ...]
        uint32_t t = static_cast<uint32_t>(p.get("tick").asNumber(0));
        const R2Tick& r = g_r2_ring[t % 128];
        Value v = Value::object(); v.set("epoch", static_cast<double>(r.epoch)); v.set("tick", static_cast<double>(r.tick));
        Value arr = Value::array();
        for (auto& [rva, val] : r.ch) { char b[32]; std::snprintf(b, sizeof b, "%06X:%08X", rva, val); arr.push(Value(std::string(b))); }
        v.set("changes", arr);
        char b[24]; std::snprintf(b, sizeof b, "%08X", r.view_pre); v.set("viewPre", b); std::snprintf(b, sizeof b, "%08X", r.view_post); v.set("viewPost", b);
        Value cam = Value::array(); for (float f : r.cam) cam.push(Value(static_cast<double>(f))); v.set("cam", cam);
        return v;
    });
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
        v.set("remoteMaxTick", static_cast<double>(g_ls_remote_max)); v.set("remoteAny", g_ls_remote_any);
        v.set("delay", static_cast<double>(guest_delay())); v.set("hostDelay", static_cast<double>(host_delay()));
        v.set("myDelay", static_cast<double>(my_delay())); v.set("peerDelay", static_cast<double>(peer_delay()));
        v.set("adapt", dl_value());   // adaptive guest delay: settings, pending change, counters, history, the host's window
        v.set("passMs", g_lat_pass.value()); v.set("slackInMs", g_lat_slack_in.value()); v.set("slackSndMs", g_lat_slack_snd.value());
        v.set("holdsBy", lat_holds_value(g_holds_by)); v.set("holdFramesBy", lat_holds_value(g_hold_frames_by));
        v.set("stalls", static_cast<double>(g_ls_stalls)); v.set("stallMs", static_cast<double>(g_ls_stall_ms));
        v.set("fpChecked", static_cast<double>(g_ls_fp_checked)); v.set("desyncTick", static_cast<double>(g_ls_desync)); v.set("mismatches", static_cast<double>(g_ls_mismatches)); { ULONGLONG nw = GetTickCount64(); v.set("session", g_session); v.set("peerSilenceMs", static_cast<double>(g_peer_last_rx ? nw - g_peer_last_rx : 0)); v.set("refusedMs", static_cast<double>(g_refused_since ? nw - g_refused_since : 0)); v.set("refusedCount", static_cast<double>(g_refused_count)); v.set("lastNetErr", static_cast<double>(g_last_net_err)); v.set("needReplies", static_cast<double>(g_need_replies)); { extern ULONGLONG g_hold_since; extern const char* g_hold_reason; extern uint64_t g_hold_frames, g_hold_count; v.set("held", g_hold_since != 0); v.set("holdReason", std::string(g_hold_since ? g_hold_reason : "")); v.set("holdMs", static_cast<double>(g_hold_since ? nw - g_hold_since : 0)); v.set("holdFrames", static_cast<double>(g_hold_frames)); v.set("holds", static_cast<double>(g_hold_count)); } v.set("prevReplies", static_cast<double>(g_prev_replies)); }
        v.set("rx", static_cast<double>(g_ls_rx)); v.set("tx", static_cast<double>(g_ls_tx));
        v.set("p1", pos_value(at<unsigned char*>(kPlayerWorkRva))); v.set("p2", pos_value(g_p2));
        v.set("dualPasses", static_cast<double>(g_dual_passes)); v.set("dualKilled", static_cast<double>(g_dual_killed));
        v.set("dualDataQwords", static_cast<double>(g_dual_p2data.size()));
        v.set("savesBlocked", static_cast<double>(g_saves_blocked)); v.set("saveSeq", static_cast<double>(g_sv_seq));
        v.set("off", g_ls_off); v.set("sync", static_cast<double>(g_sync)); v.set("syncMsg", g_sync_msg);
        v.set("syncRestarts", static_cast<double>(g_sync_restarts)); v.set("syncBase", static_cast<double>(g_sync_base)); v.set("frames", static_cast<double>(g_frames));
        v.set("rejoin", rejoin_state());
        { char b[16]; std::snprintf(b, sizeof b, "%08X", g_ls_world); v.set("world", b); std::snprintf(b, sizeof b, "%08X", g_ls_peer_world); v.set("peerWorld", b); }
        v.set("area", g_ls_area); v.set("peerArea", g_ls_peer_area); v.set("lobbyDraws", static_cast<double>(g_lobby_draws));
        v.set("renderRng2", static_cast<double>(g_render_rng2_changed)); v.set("rng2", static_cast<double>(at<uint32_t>(0x98AE08)));
        v.set("sceneQuiet", static_cast<double>(g_scene_quiet)); v.set("sceneHeld", g_scene_held); v.set("exitPending", g_exit_pend.on); v.set("exitWaits", static_cast<double>(g_exit_waits)); v.set("exitRuns", static_cast<double>(g_exit_runs)); v.set("exitP2Waiting", g_exit_p2_waiting); v.set("entryHeld", g_entry_held); v.set("p1FreeTicks", static_cast<double>(g_p1_free_ticks)); v.set("p2CharaChecked", static_cast<double>(g_p2_chara_checked)); v.set("p2Blocked", static_cast<double>(g_p2_blocked)); v.set("scenes", static_cast<double>(g_scene_count));
        v.set("teamRelays", static_cast<double>(g_team_relays)); v.set("teamKept", static_cast<double>(g_team_kept)); v.set("teamOpen", static_cast<double>(team_open_count()));
        v.set("teamSkips", static_cast<double>(g_team_skips)); v.set("teamDenied", static_cast<double>(g_relay_denied));
        v.set("doorBrake", g_door_brake); v.set("doorHeld", static_cast<double>((g_door_hold[0].trap && !g_door_hold[0].skip ? 1 : 0) | (g_door_hold[1].trap && !g_door_hold[1].skip ? 2 : 0)));
        v.set("doorHolds1", static_cast<double>(g_door_holds[0])); v.set("doorHolds2", static_cast<double>(g_door_holds[1])); v.set("doorClamps1", static_cast<double>(g_door_clamps[0])); v.set("doorClamps2", static_cast<double>(g_door_clamps[1]));
        v.set("selfRuns", static_cast<double>(g_self_runs)); v.set("selfCallbacks", static_cast<double>(g_self_cbs)); v.set("selfHelperRuns", static_cast<double>(g_self_helper_runs));
        v.set("selfHelpers", static_cast<double>(g_p2_self_helpers.size())); v.set("selfVars", static_cast<double>(g_p2_vars.size())); v.set("selfDropped", static_cast<double>(g_self_dropped));
        v.set("selfCandidates", static_cast<double>(g_self_cands)); v.set("selfCamBlocks", static_cast<double>(g_cam_blocks)); v.set("selfSparksP2", static_cast<double>(g_sparks_p2));
        v.set("selfCbPending", g_p2_self_cb.sc != nullptr);
        v.set("cam6Shown", static_cast<double>(g_c6_shown)); v.set("cam6Changed", static_cast<double>(g_c6_changed.size()));
        v.set("guards", guards_value());   // guardnear / guardsquad counters per guard update type, sensornear per sensor type
        v.set("claymore", claymore_value());   // claymorep2: the other player's claymore contacts
        v.set("radar", radar_value());     // radarscreens / radarfollow
        v.set("lockers", lockers_value()); // p2lockers: counters, each player's locker, the stage's lockers
        session_state(v);
        return v;
    });
    // diagnostic (read-only for the game): latency instrumentation (see "latency instrumentation").
    // {since: seq} returns only events after that number; {reset: true} first clears the pass and
    // slack figures (the hold counters are running totals: diff them). Times are QPC in ms.
    s.Register("ls.lat", [](const Value& p) {
        if (p.get("reset").asBool(false)) { g_lat_pass.reset(); g_lat_slack_in.reset(); g_lat_slack_snd.reset(); }
        uint32_t since = static_cast<uint32_t>(p.get("since").asNumber(0));
        Value v = Value::object();
        v.set("qpcFreq", static_cast<double>(qpc_freq())); v.set("nowMs", qpc_ms(qpc_now())); v.set("seq", static_cast<double>(g_lat_seq));
        v.set("role", g_ls_role == 1 ? "host" : g_ls_role == 2 ? "guest" : "off");
        v.set("active", g_ls_active); v.set("dead", g_ls_dead); v.set("epoch", static_cast<double>(g_ls_epoch)); v.set("tick", static_cast<double>(g_ls_T));
        v.set("delay", static_cast<double>(guest_delay())); v.set("hostDelay", static_cast<double>(host_delay()));
        v.set("myDelay", static_cast<double>(my_delay())); v.set("peerDelay", static_cast<double>(peer_delay()));
        v.set("holdspin", static_cast<double>(g_holdspin_ms)); v.set("soundSync", g_snd_sync);
        v.set("adapt", dl_value());
        v.set("frames", static_cast<double>(g_frames)); v.set("holdFrames", static_cast<double>(g_hold_frames)); v.set("holds", static_cast<double>(g_hold_count));
        v.set("stalls", static_cast<double>(g_ls_stalls)); v.set("stallMs", static_cast<double>(g_ls_stall_ms));
        v.set("mismatches", static_cast<double>(g_ls_mismatches)); v.set("fpChecked", static_cast<double>(g_ls_fp_checked)); v.set("desyncTick", static_cast<double>(g_ls_desync));
        v.set("passMs", g_lat_pass.value()); v.set("slackInMs", g_lat_slack_in.value()); v.set("slackSndMs", g_lat_slack_snd.value());
        v.set("holdsBy", lat_holds_value(g_holds_by)); v.set("holdFramesBy", lat_holds_value(g_hold_frames_by));
        for (auto [name, ring] : {std::pair<const char*, const LatEv*>{"local", g_lat_local}, {"remote", g_lat_remote}}) {
            std::vector<const LatEv*> ev;
            for (int i = 0; i < kLatN; ++i) if (ring[i].seq && ring[i].seq > since) ev.push_back(&ring[i]);
            std::sort(ev.begin(), ev.end(), [](const LatEv* a, const LatEv* b) { return a->seq < b->seq; });
            Value a = Value::array();
            for (auto* e : ev) a.push(lat_ev_value(*e));
            v.set(name, a);
        }
        return v;
    });
    // Session test knobs (lobby sessions; see "lobby sessions"). Ends asked here run at the next frame start.
    s.Register("session.leave", [](const Value& p) {   // {bye: true}: this player leaves the session in game (BYE unless bye false)
        Value v = Value::object(); v.set("session", g_session);
        if (g_session) { g_end_pending = SE_LOCAL; g_end_pending_bye = p.get("bye").asBool(true); }
        return v;
    });
    s.Register("session.crash", [](const Value&) {   // end without a BYE and close the socket, as if this game had crashed
        Value v = Value::object(); v.set("session", g_session);
        if (g_session) { g_end_pending = SE_CRASH; g_end_pending_bye = false; }
        return v;
    });
    s.Register("session.testbye", [](const Value& p) {   // {nonce}: send one BYE with this nonce (the peer must ignore a wrong one); this copy's session goes on
        uint32_t keep = g_session_nonce;
        g_session_nonce = static_cast<uint32_t>(p.get("nonce").asNumber(0));
        session_send_bye();
        g_session_nonce = keep;
        Value v = Value::object(); v.set("sent", g_sock != INVALID_SOCKET); return v;
    });
    s.Register("ls.stall", [](const Value& p) {   // {ms, atEpoch}: run no pass for ms while still sending (no progress)
        uint64_t ms = static_cast<uint64_t>(std::max(0.0, p.get("ms").asNumber(0)));
        if (p.get("atEpoch").asBool(false)) { g_stall_arm = ms; g_stall_until = 0; }
        else { g_stall_arm = 0; g_stall_until = ms ? GetTickCount64() + ms : 0; }
        logf("test: ls.stall %llu ms%s", static_cast<unsigned long long>(ms), g_stall_arm ? " at the next epoch start" : "");
        Value v = Value::object(); v.set("ms", static_cast<double>(ms)); v.set("armed", g_stall_arm != 0); return v;
    });
    s.Register("session.banner", [](const Value& p) {   // {on?}: the hold banner on / off on this copy (tests); returns its state
        if (!p.get("on").isNull()) g_banner_on = p.get("on").asBool(g_banner_on);
        Value v = Value::object(); session_state(v); return v.get("banner");
    });
    s.Register("session.timeouts", [](const Value& p) {   // {silence, stuck, refused, lobby, notice, rejoinAsk, probe} in ms (tests; set both copies)
        auto take = [&](const char* k, int& dst, int lo) { if (!p.get(k).isNull()) dst = std::max(lo, static_cast<int>(p.get(k).asNumber(dst))); };
        take("silence", g_to_silence, 1000); take("stuck", g_to_stuck, 1000); take("refused", g_to_refused, 100); take("lobby", g_to_lobby, 1000); take("notice", g_notice_ms, 0);
        take("rejoinAsk", g_rj_ask_ms, 1000); take("probe", g_rj_probe_ms, 100);
        Value v = Value::object(); session_state(v); return v.get("timeouts");
    });
    // Rejoin after a drop (see "rejoin after a dropped session"). The Pump runs at the top of
    // hooked_frame, outside a tick, so these may begin a session directly (as the keys do at a frame start).
    s.Register("session.rejoin", [](const Value&) {   // guest: ask the host (as F8 / L1+R1+Select)
        const char* why = rejoin_guest_ask(GetTickCount64());
        Value v = Value::object(); v.set("started", why == nullptr); v.set("why", std::string(why ? why : "")); v.set("phase", rejoin_phase(GetTickCount64()));
        return v;
    });
    s.Register("session.accept", [](const Value&) {   // host: accept the waiting request (as F8 / L1+R1+Select)
        const char* why = rejoin_host_accept(GetTickCount64());
        char b[16]; std::snprintf(b, sizeof b, "%08X", g_session_nonce);
        Value v = Value::object(); v.set("accepted", why == nullptr); v.set("why", std::string(why ? why : "")); v.set("nonce", b);
        return v;
    });
    // Chat (see "chat"). chat.send {text} or {preset 0..3}: this player sends as if typed / quick
    // chat (sessions only). chat.state: read-only.
    s.Register("chat.send", [](const Value& p) {
        int preset = p.get("preset").isNull() ? -1 : static_cast<int>(p.get("preset").asNumber(-1));
        Value v = Value::object();
        if (preset > 3) preset = -1;
        std::string t = preset >= 0 ? g_chat_presets[preset].text : chat_clean(p.get("text").asString(""));
        while (!t.empty() && t.back() == ' ') t.pop_back();
        bool ok = chat_send(t, preset >= 0 ? 1 : 0, preset, preset >= 0 ? g_chat_presets[preset].sound : kNoSound);
        if (ok && preset >= 0) ++g_chat_quick;
        v.set("sent", ok); v.set("text", t); v.set("seq", static_cast<double>(g_chat_tx_seq));
        if (!ok) v.set("why", std::string(!g_session ? "no session" : t.empty() ? "empty text" : "no socket / role"));
        return v;
    });
    s.Register("chat.state", [](const Value&) {
        Value v = Value::object();
        uint64_t now = GetTickCount64();
        v.set("session", g_session); v.set("player", static_cast<double>(g_session ? g_ls_role : 0));
        v.set("open", g_chat_open); v.set("release", g_chat_release); v.set("draft", g_chat_draft);
        v.set("key", static_cast<double>(g_chat_key)); v.set("keyNote", g_chat_key_note); v.set("bindings", g_chat_bind_text);
        v.set("mod", static_cast<double>(g_chat_mod));
        v.set("tx", static_cast<double>(g_chat_tx)); v.set("rx", static_cast<double>(g_chat_rx)); v.set("acked", static_cast<double>(g_chat_acked));
        v.set("resends", static_cast<double>(g_chat_resends)); v.set("lost", static_cast<double>(g_chat_lost)); v.set("dups", static_cast<double>(g_chat_dups));
        v.set("outbox", static_cast<double>(g_chat_out.size()));
        v.set("neutralTicks", static_cast<double>(g_chat_neutral_ticks)); v.set("stripTicks", static_cast<double>(g_chat_strip_ticks)); v.set("quickSent", static_cast<double>(g_chat_quick));
        Value log = Value::array();
        for (auto& l : g_chat_log) {
            Value e = Value::object();
            e.set("who", static_cast<double>(l.who)); e.set("text", l.text); e.set("ageMs", static_cast<double>(now - l.at));
            e.set("kind", std::string(l.kind ? "quick" : "typed")); e.set("preset", static_cast<double>(l.preset));
            e.set("sound", l.sound == kNoSound ? -1.0 : static_cast<double>(l.sound));
            log.push(e);
        }
        v.set("log", log);
        Value pr = Value::array();
        for (auto& c : g_chat_presets) {
            Value e = Value::object(); e.set("dir", std::string(c.dir)); e.set("text", c.text); e.set("sound", c.sound == kNoSound ? -1.0 : static_cast<double>(c.sound));
            pr.push(e);
        }
        v.set("presets", pr);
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
    // One reader every frame once lockstep has run (between epochs too): answers a peer still
    // finishing an epoch and takes the host's pad-follow packets. Also while a lobby game is
    // starting (lobby state 4, epoch 0): lobby_pump only peeks there and stops at the first packet
    // that is not a lobby one, so with followhost 0 the guest's STATUS / BYE from the host could
    // wait behind the host's lockstep packets until its own first epoch.
    if (g_sock != INVALID_SOCKET && g_ls_role && (g_ls_epoch || g_lobby_state == 4)) ls_receive();
    session_tick();   // lobby sessions: heartbeat, timeouts, BYE; may end the session (role 0 from here)
    last_slot_guard();   // a copy that did not write the save the game thinks it made (guest, savedry)
    if (g_bginput) {   // same-PC testing: menus and movies also check [[0x13D5280]+0x94C] (window active)
        if (auto* app = at<unsigned char*>(0x13D5280)) app[0x94C] = 1;
    }
    if (g_ls_role) {
        if (stall_frame()) { session_quit_check(); return; }   // test knob ls.stall
        ls_epoch_begin();
        if (ls_hold_frame()) { banner_held(); session_quit_check(); return; }   // this tick cannot run yet: nothing below runs this frame; the hold banner (render only; its Present can block a vblank) first, then the quit flag again (BYE) last, as the loop's quit check 0xF970 runs right after
    }
    int64_t lat_t0 = g_ls_role && g_ls_active ? qpc_now() : 0;   // pass cost (see "latency instrumentation")
    banner_release();   // not held (or the session just ended): the game's own frame back in the back buffer before the pass presents it
    cw_pre_tick();
    if (g_p2_prim_purge > 0) { p2_prims_purge(); if (--g_p2_prim_purge == 0) g_p2_prims.clear(); }
    cam_twin_tick();
    fixed_time_pre_tick();
    autostart_pre_tick();
    if (g_ls_role) {
        ls_pre_tick();
    } else {
        session_p2_tick();   // after a session ended: P2 is removed once it is safe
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
    if (lat_t0) g_lat_pass.add(static_cast<float>(qpc_ms(qpc_now() - lat_t0)));
    ++g_frames;
    ULONGLONG now = GetTickCount64();
    g_self_progress_ms = now;
    session_quit_check();   // the loop exits right after its quit check: BYE now
    bool second = now - g_last_ms >= 1000;
    if (second) { g_last_ms = now; lat_minute(); }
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

// Leaf functions have no unwind entry: check the bytes only (and that they end in ret where expected).
template <class F>
const char* hook_leaf(SafetyHookInline& h, uint32_t rva, const unsigned char* bytes, size_t n, uint32_t ret_off, F fn) {
    if (std::memcmp(g_base + rva, bytes, n) != 0 || g_base[rva + ret_off] != 0xC3) return "bytes differ; not hooked";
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
    inv_read_flags();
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
    { void lobby_prefs_load(const std::wstring&); lobby_prefs_load(dir); }
    if (g_ls_role) g_fixed_time = true;   // lockstep needs one clock step per tick
    logf("net: %s; lockstep %s, delay %d, host delay %d, P2 spawn tick %d", g_net_info.c_str(), g_ls_role == 1 ? "host" : g_ls_role == 2 ? "guest" : "off", g_ls_delay, host_delay(), g_ls_spawn_tick);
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
    {
        static const unsigned char mb_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x49, 0x8B, 0xD9, 0xE8};
        if (std::memcmp(g_base + 0x08AD90, mb_bytes, sizeof mb_bytes) == 0)
            g_modelbuild_hook = safetyhook::create_inline(g_base + 0x08AD90, reinterpret_cast<void*>(&hooked_modelbuild));
        const char* rmb = g_modelbuild_hook ? "ok" : "not hooked";
        // 0x67DF8E: mov ecx,eax; call 0xAEAE0 (rel32 checked)
        static const unsigned char mk_bytes[] = {0x8B, 0xC8, 0xE8};
        int32_t rel; std::memcpy(&rel, g_base + 0x67DF91, 4);
        bool okk = std::memcmp(g_base + 0x67DF8E, mk_bytes, sizeof mk_bytes) == 0 && 0x67DF95 + rel == 0x0AEAE0;
        if (okk) g_modelkey_mid = safetyhook::create_mid(g_base + 0x67DF90, modelkey_mid);
        logf("modelguard: model build hook (0x08AD90) %s, key note (0x67DF90) %s; guard %s", rmb, okk && g_modelkey_mid ? "ok" : "not hooked", g_model_guard ? "on" : "off");
    }
    {
        // 0x747B0 (leaf, ret at 0x74883): mov rcx,[0x949340]; mov rdx,[0x1540C30]. 0x74280: mov [rsp+20h],rbx;
        // push rbp/rsi/rdi/r12/r13.
        static const unsigned char conf_bytes[] = {0x48, 0x8B, 0x0D, 0x89, 0x4B, 0x8D, 0x00, 0x48, 0x8B, 0x15, 0x72, 0xC4, 0x4C, 0x01};
        static const unsigned char ret_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55};
        const char* rc = hook_leaf(g_confisc_hook, 0x0747B0, conf_bytes, sizeof conf_bytes, 0xD3, &hooked_confiscate);
        const char* rr = hook(g_confret_hook, 0x074280, ret_bytes, sizeof ret_bytes, &hooked_confreturn);
        if (!g_confisc_hook || !g_confret_hook) { g_confisc_hook = {}; g_confret_hook = {}; }   // both or neither
        logf("inventory: confiscation hook (0x0747B0) %s, return hook (0x074280) %s%s", rc, rr,
             g_confisc_hook ? "" : "; P2 follows P1's confiscation through the inventory rule only");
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
    install_should_pause_hook();
    {
        static const unsigned char md_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
        logf("lobby: main menu driver hook (0x0DBD20) %s", hook(g_menudrv_hook, 0x0DBD20, md_bytes, sizeof md_bytes, &hooked_menudrv));
        static const unsigned char ng_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
        logf("lobby: NEW GAME submenu die hook (0x0DE1D0) %s", hook(g_ngdie_hook, 0x0DE1D0, ng_bytes, sizeof ng_bytes, &hooked_ngdie));
        static const unsigned char sd_bytes[] = {0x40, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x48, 0x83, 0xEC, 0x28};
        logf("lobby: save decode hook (0x0DA8B0) %s", hook(g_savedec_hook, 0x0DA8B0, sd_bytes, sizeof sd_bytes, &hooked_savedec));
        static const unsigned char ls_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
        logf("lobby: load start hook (0x0DB1F0) %s", hook(g_loadstart_hook, 0x0DB1F0, ls_bytes, sizeof ls_bytes, &hooked_loadstart));
        static const unsigned char sva[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x63, 0x81, 0x40, 0x01, 0x00};
        static const unsigned char svb[] = {0x48, 0x89, 0x6C, 0x24, 0x20, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x63, 0x81, 0x40, 0x01, 0x00};
        static const unsigned char st_bytes[] = {0x33, 0xC9, 0x48, 0x39, 0x0D};
        {
        struct { uint32_t rva; unsigned char b[8]; size_t n; } zs[3] = {{0x4EE18D, {0x48, 0x8D, 0x8B, 0xC8, 0x00, 0x00, 0x00}, 7},
            {0x713542, {0xC7, 0x44, 0x24, 0x38, 0x34, 0xE6, 0xE4, 0x00}, 8}, {0x717690, {0xC7, 0x44, 0x24, 0x38, 0xC9, 0xBB, 0x51, 0x00}, 8}};
        for (int i = 0; i < 3; ++i) {
            bool ok = std::memcmp(g_base + zs[i].rva, zs[i].b, zs[i].n) == 0;
            if (ok) g_zoomcam_mid[i] = safetyhook::create_mid(g_base + zs[i].rva, zoomcam_mid);
            logf("camera: zoom camera slot hook (0x%06X) %s", zs[i].rva, ok && g_zoomcam_mid[i] ? "ok" : "bytes differ; not hooked");
        }
    }
    {
        static const unsigned char vf[] = {0x33, 0xC9, 0xE8};
        bool ok = std::memcmp(g_base + 0x4A3F1D, vf, sizeof vf) == 0;
        if (ok) g_vfslot_mid = safetyhook::create_mid(g_base + 0x4A3F1F, vfslot_mid);
        logf("camera: viewfinder slot hook (0x4A3F1F) %s", ok && g_vfslot_mid ? "ok" : "bytes differ; not hooked");
        const uint32_t more[7] = {0x4A4A99, 0x4A4AA7, 0x4A4BCB, 0x4A51B9, 0x4A52CD, 0x4A59CF, 0x4A5B7A};
        int n = 0;
        for (int i = 0; i < 7; ++i)
            if (std::memcmp(g_base + more[i] - 2, vf, sizeof vf) == 0 && (g_vfslot_more[i] = safetyhook::create_mid(g_base + more[i], vfslot_mid))) ++n;
        static const unsigned char fp[] = {0xF7, 0x40, 0x58, 0x00, 0x10, 0x00, 0x00};
        bool okfp = std::memcmp(g_base + 0x4EDA63, fp, sizeof fp) == 0 && (g_camfp_mid = safetyhook::create_mid(g_base + 0x4EDA63, camfp_mid));
        static const unsigned char sh1[] = {0x44, 0x0F, 0x29, 0x6C, 0x24, 0x30}, sh2[] = {0xF3, 0x0F, 0x10, 0x35};
        bool oks = std::memcmp(g_base + 0x4A3FE3, sh1, sizeof sh1) == 0 && std::memcmp(g_base + 0x4A401F, sh2, sizeof sh2) == 0;
        if (oks) { g_shutter_mid[0] = safetyhook::create_mid(g_base + 0x4A3FE3, shutter_mid); g_shutter_mid[1] = safetyhook::create_mid(g_base + 0x4A401F, shutter_mid); }
        logf("camera: viewfinder slot hooks %d/7, P2 first-person test %s, shutter pad %s", n, okfp ? "ok" : "not hooked", oks && g_shutter_mid[1] ? "ok" : "not hooked");
        // item HUDs / scopes: slot 1 for P2 (each site must be a call to 0x80E90)
        int nh = 0;
        for (size_t i = 0; i < sizeof kHudSlotCalls / sizeof kHudSlotCalls[0]; ++i) {
            uint32_t rva = kHudSlotCalls[i];
            int32_t rel; std::memcpy(&rel, g_base + rva + 1, 4);
            bool ok = g_base[rva] == 0xE8 && rva + 5 + static_cast<uint32_t>(rel) == 0x80E90;
            if (ok && (g_hudslot_mid[i] = safetyhook::create_mid(g_base + rva, hudslot_mid))) ++nh;
            else logf("camera: item HUD slot hook 0x%06X not installed (bytes differ)", rva);
        }
        int ne = 0;   // Stinger HUD eye lookups: each site must be a call to 0x80E60
        for (size_t i = 0; i < sizeof kHudEyeCalls / sizeof kHudEyeCalls[0]; ++i) {
            uint32_t rva = kHudEyeCalls[i];
            int32_t rel; std::memcpy(&rel, g_base + rva + 1, 4);
            bool ok = g_base[rva] == 0xE8 && rva + 5 + static_cast<uint32_t>(rel) == 0x80E60;
            if (ok && (g_hudeye_mid[i] = safetyhook::create_mid(g_base + rva, hudslot_mid))) ++ne;
            else logf("camera: item HUD eye hook 0x%06X not installed (bytes differ)", rva);
        }
        static const unsigned char stgcam[] = {0x48, 0x8B, 0x04, 0xC1, 0x8B, 0x8B, 0x04, 0x01, 0x00, 0x00};   // mov rax,[rcx+rax*8]; mov ecx,[rbx+0x104]
        bool okc = std::memcmp(g_base + 0x71597C, stgcam, sizeof stgcam) == 0 && (g_stgcam_mid = safetyhook::create_mid(g_base + 0x71597C, stgcam_mid));
        static const unsigned char stgp1[] = {0x4D, 0x8B, 0x86, 0xA0, 0x00, 0x00, 0x00}, stgp2[] = {0x41, 0x0F, 0xB6, 0x86, 0x40, 0x01, 0x00, 0x00};
        bool okp = std::memcmp(g_base + 0x715394, stgp1, sizeof stgp1) == 0 && std::memcmp(g_base + 0x715569, stgp2, sizeof stgp2) == 0;
        if (okp) { g_stgpad_mid[0] = safetyhook::create_mid(g_base + 0x715394, stgpad_mid); g_stgpad_mid[1] = safetyhook::create_mid(g_base + 0x715569, stgpad_mid); }
        bool okg = std::memcmp(g_base + 0x717ADE, fp, sizeof fp) == 0 && (g_gogfp_mid = safetyhook::create_mid(g_base + 0x717ADE, camfp_mid));
        static const unsigned char stgfp[] = {0xF7, 0x40, 0x58, 0x00, 0x10, 0x00, 0x00, 0x74, 0x18};   // test [rax+0x58],0x1000; je 0x51F1C5
        bool oksf = std::memcmp(g_base + 0x51F1A4, stgfp, sizeof stgfp) == 0 && (g_stgfp_mid = safetyhook::create_mid(g_base + 0x51F1A4, camfp_mid));
        logf("camera: item HUD slot hooks %d/%zu, eye hooks %d/%zu, Stinger camera %s, Stinger pad %s, goggles first-person test %s, Stinger fire first-person test %s",
             nh, sizeof kHudSlotCalls / sizeof kHudSlotCalls[0], ne, sizeof kHudEyeCalls / sizeof kHudEyeCalls[0],
             okc ? "ok" : "not hooked", okp && g_stgpad_mid[1] ? "ok" : "not hooked", okg ? "ok" : "not hooked", oksf ? "ok" : "not hooked");
    }
    {
        // Nikita for P2 (see the Nikita section): every site is checked first; all or none are hooked.
        auto rel_ok = [](uint32_t rva, std::initializer_list<unsigned char> pre, uint32_t target) {
            if (std::memcmp(g_base + rva, pre.begin(), pre.size()) != 0) return false;
            int32_t rel; std::memcpy(&rel, g_base + rva + pre.size(), 4);
            return rva + static_cast<uint32_t>(pre.size()) + 4 + static_cast<uint32_t>(rel) == target;
        };
        auto call_ok = [&](uint32_t rva, unsigned char op, uint32_t target) { return rel_ok(rva, {op}, target); };
        auto bytes_ok = [](uint32_t rva, std::initializer_list<unsigned char> b) { return std::memcmp(g_base + rva, b.begin(), b.size()) == 0; };
        const std::initializer_list<unsigned char> idx_load = {0x8B, 0x8F, 0xA0, 0x05, 0x00, 0x00};   // mov ecx,[rdi+0x5A0]
        std::vector<std::string> bad;
        auto need = [&](bool ok, const char* what) { if (!ok) bad.emplace_back(what); };
        need(rel_ok(0x4B8ED9, {0x48, 0x8B, 0x05}, 0x17DF6A0) && bytes_ok(0x4B8EEE, {0x48, 0x8D, 0x4C, 0x24, 0x30}), "4B8ED9");
        need(bytes_ok(0x4EB1EE, {0x4C, 0x63, 0xBC, 0x24, 0xD0, 0x00, 0x00, 0x00}), "4EB1EE");
        need(rel_ok(0x4EB442, {0x8B, 0x15}, 0x17DF7E8), "4EB442");
        need(bytes_ok(0x4EB537, {0x48, 0x8D, 0x04, 0xC5, 0x10, 0xD7, 0x67, 0x01}) && bytes_ok(0x4EB550, {0x48, 0x89, 0x86, 0x98, 0x05, 0x00, 0x00}), "4EB537");
        need(rel_ok(0x4EAEFB, {0x44, 0x0F, 0xB6, 0x05}, 0x167D724), "4EAEFB");
        need(rel_ok(0x4EAF2F, {0x44, 0x0F, 0xB6, 0x05}, 0x167D725), "4EAF2F");
        need(call_ok(0x4EA220, 0xE8, 0x80BB0) && call_ok(0x4EB4FB, 0xE8, 0x80BB0), "80BB0 calls");
        need(call_ok(0x4EBD75, 0xE8, 0x80E60) && call_ok(0x4EBDBD, 0xE8, 0x80E90), "80E60/80E90 calls");
        need(bytes_ok(0x4EBE89, idx_load) && call_ok(0x4EBE99, 0xE9, 0x80BB0), "4EBE99");
        need(bytes_ok(0x4EAD30, idx_load) && bytes_ok(0x4EBD96, idx_load) && bytes_ok(0x4EBDD6, idx_load), "shl index loads");
        need(bytes_ok(0x4EAD9E, {0x48, 0x63, 0x8F, 0xA0, 0x05, 0x00, 0x00}), "4EAD9E");
        for (uint32_t rva : kNikRoomCalls)
            need(call_ok(rva, 0xE8, 0x71B50) || call_ok(rva, 0xE8, 0x71BD0) || call_ok(rva, 0xE8, 0x71C40) || call_ok(rva, 0xE8, 0x71C10), "room set call");
        need(call_ok(0x4EBC17, 0xE9, 0x71B50) && g_base[0x4EB198] == 0xC3, "4EBC17");
        need(call_ok(0x4EBEAD, 0xE8, 0xAB850) && call_ok(0x4EBEC3, 0xE8, 0xAB850) && call_ok(0x4EBF7F, 0xE8, 0xAB850), "AB850 calls");
        need(bytes_ok(0x4EBFAA, {0xF3, 0x0F, 0x10, 0x4C, 0x24, 0x50}) && call_ok(0x4EBFA5, 0xE8, 0xAB750), "4EBFAA");
        const std::initializer_list<unsigned char> pad_idx_rdi = {0x48, 0x63, 0x87, 0x28, 0x14, 0x00, 0x00};   // movsxd rax,[rdi+0x1428]
        need(bytes_ok(0x51D638, pad_idx_rdi) && rel_ok(0x51D63F, {0x48, 0x8D, 0x1D}, 0) && bytes_ok(0x51D646, {0x44, 0x39, 0xA4, 0x83, 0xE4, 0xF7, 0x7D, 0x01}), "51D63F");
        need(bytes_ok(0x51D96F, pad_idx_rdi) && rel_ok(0x51D976, {0x48, 0x8D, 0x1D}, 0) && bytes_ok(0x51D97D, {0xF7, 0x84, 0x83, 0xE4, 0xF7, 0x7D, 0x01}), "51D976");
        need(bytes_ok(0x541383, {0x48, 0x63, 0x83, 0x28, 0x14, 0x00, 0x00}) && bytes_ok(0x54138A, {0xC7, 0x83, 0x94, 0x0B, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00}) &&
             bytes_ok(0x541394, {0x45, 0x39, 0xA4, 0x85, 0xE4, 0xF7, 0x7D, 0x01}), "54138A");
        if (bad.empty()) {
            int n = 0, want = 0;
            auto mk = [&](SafetyHookMid& h, uint32_t rva, safetyhook::MidHookFn fn) { ++want; if ((h = safetyhook::create_mid(g_base + rva, fn))) ++n; };
            mk(g_nik_start_mid, 0x4B8EEE, nik_start_mid);
            mk(g_nik_index_mid, 0x4EB1F6, nik_index_mid);
            mk(g_nik_camslot_mid, 0x4EB448, nik_camslot_mid);
            mk(g_nik_pad_mid, 0x4EB550, nik_pad_mid);
            mk(g_nik_stick_mid[0], 0x4EAF03, nik_stickx_mid);
            mk(g_nik_stick_mid[1], 0x4EAF37, nik_sticky_mid);
            for (size_t i = 0; i < sizeof kNikView1 / sizeof kNikView1[0]; ++i)
                mk(g_nik_view_mid[i], kNikView1[i], kNikView1[i] == 0x4EBDBD ? nik_chosen_mid : nik_view_mid);
            static constexpr auto skips = nik_skip_fns(std::make_index_sequence<sizeof kNikRoomCalls / sizeof kNikRoomCalls[0]>{});
            for (size_t i = 0; i < skips.size(); ++i) mk(g_nik_skip_mid[i], kNikRoomCalls[i], skips[i]);
            mk(g_nik_tail_mid, 0x4EBC17, nik_tail_mid);
            mk(g_nik_input_mid[0], 0x4EBEB2, nik_action_mid);
            mk(g_nik_input_mid[1], 0x4EBEC8, nik_action_mid);
            mk(g_nik_input_mid[2], 0x4EBF84, nik_wheel_mid);
            mk(g_nik_term_mid, 0x4EBFAA, nik_term_mid);
            mk(g_nik_slot_mid[0], 0x51D63F, nik_slot_rdi_mid);
            mk(g_nik_slot_mid[1], 0x51D976, nik_slot_rdi_mid);
            mk(g_nik_slot_mid[2], 0x54138A, nik_slot_rbx_mid);
            logf("nikita: P2 launcher / missile hooks %d/%d", n, want);
        } else {
            std::string b; for (auto& x : bad) b += " " + x;
            logf("nikita: P2 launcher / missile hooks not installed (bytes differ at%s)", b.c_str());
        }
        logf("nikita: mouse throttle through lockstep (nikmouse) %s", g_nik_mouse_on ? "on" : "off");
    }
    {
        // Stinger per player (see "Stinger per player"): P2's missile adopted at its init call, and the
        // boss hit callback's lock test (MGSHDFix patterns: none overlap either site)
        int32_t rel; std::memcpy(&rel, g_base + 0x4AB3D3, 4);
        bool okm = g_base[0x4AB3D2] == 0xE8 && 0x4AB3D7 + static_cast<uint32_t>(rel) == 0x4AA000 &&
                   g_base[0x4AB39D] == 0xE8 && std::memcmp(g_base + 0x4AB3CB, "\x48\x8B\xCB", 3) == 0;   // call 0xA9460; mov rcx,rbx
        if (okm) g_stgmsl_mid = safetyhook::create_mid(g_base + 0x4AB3D2, stgmsl_mid);
        std::memcpy(&rel, g_base + 0x3C6E21, 4);
        bool okl = std::memcmp(g_base + 0x3C6E1E, "\x48\x39\x3D", 3) == 0 && 0x3C6E25 + static_cast<uint32_t>(rel) == 0x17DF6D0 &&
                   g_base[0x3C6E25] == 0x75 && 0x3C6E27 + static_cast<uint32_t>(static_cast<int8_t>(g_base[0x3C6E26])) == 0x3C6E54;
        if (okl) g_stglock_mid = safetyhook::create_mid(g_base + 0x3C6E1E, stglock_mid);
        logf("stinger: P2 missile adopt hook (0x4AB3D2) %s, boss lock test hook (0x3C6E1E) %s",
             g_stgmsl_mid ? "ok" : okm ? "failed" : "not installed (bytes differ)", g_stglock_mid ? "ok" : okl ? "failed" : "not installed (bytes differ)");
    }
    static const unsigned char ui_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57};
    logf("camera: UI manager hook (0x126E00) %s", hook(g_uimgr_hook, 0x126E00, ui_bytes, sizeof ui_bytes, &hooked_uimgr));
    {
        // radar per screen / radar follows this screen's player: all four or none (the flags may
        // differ per copy only while the update and children hooks keep the RNG and matrix).
        static const unsigned char rf_bytes[] = {0x48, 0x83, 0xEC, 0x28, 0x8B, 0x15, 0x9A, 0x3E, 0x42, 0x01};   // 0x11C1B0: sub rsp,28h; mov edx,[0x1540054]
        static const unsigned char ru_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0xF6, 0x05, 0x3F, 0xFE, 0x6B, 0x01, 0x20};   // 0x11BE30: push rbx; sub rsp,30h; test byte [0x17DBC7C],20h
        static const unsigned char rm_bytes[] = {0x40, 0x53, 0x55, 0x56, 0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00};   // 0x12B100: push rbx/rbp/rsi; sub rsp,0E0h
        static const unsigned char rc_bytes[] = {0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};   // 0x12BE90: mov [rsp+10h],rsi; push rdi; sub rsp,30h
        const char* a = hook(g_radarupd_hook, 0x11BE30, ru_bytes, sizeof ru_bytes, &hooked_radarupd);
        const char* b = hook(g_radarmark_hook, 0x12B100, rm_bytes, sizeof rm_bytes, &hooked_radarmark);
        const char* c = hook(g_radarchild_hook, 0x12BE90, rc_bytes, sizeof rc_bytes, &hooked_radarchild);
        const char* d = hook(g_radarflags_hook, 0x11C1B0, rf_bytes, sizeof rf_bytes, &hooked_radarflags);
        bool all = g_radarupd_hook && g_radarmark_hook && g_radarchild_hook && g_radarflags_hook;
        if (!all) { g_radarflags_hook = {}; g_radarupd_hook = {}; g_radarmark_hook = {}; g_radarchild_hook = {}; }
        logf("radar: update (0x11BE30) %s, markers (0x12B100) %s, child (0x12BE90) %s, flags (0x11C1B0) %s%s; radarscreens %d, radarfollow %d",
             a, b, c, d, all ? "" : " -> none kept", g_radar_screens ? 1 : 0, g_radar_follow ? 1 : 0);
    }
    logf("gameover: stream answer hook (0x07DEF0) %s", hook_leaf(g_stream_hook, 0x07DEF0, st_bytes, sizeof st_bytes, 0x1A, &hooked_stream));
        static const unsigned char go_bytes[] = {0x48, 0x83, 0xEC, 0x28, 0x83, 0x3D};
        static const unsigned char snap_bytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x15};
        logf("gameover: checkpoint snapshot hook (0x0A61C0) %s", hook(g_snapshot_hook, 0x0A61C0, snap_bytes, sizeof snap_bytes, &hooked_snapshot));
        logf("gameover: GM_GameOver hook (0x06A750) %s, choice hook (0x06A7F0) %s", hook(g_gameover_hook, 0x06A750, go_bytes, sizeof go_bytes, &hooked_gameover),
             hook(g_goexit_hook, 0x06A7F0, go_bytes, 4, &hooked_goexit));
        logf("save: write handler hooks op8 %s op4 %s op6 %s op10 %s", hook(g_sv8_hook, 0x0FB450, sva, sizeof sva, &hooked_sv8), hook(g_sv4_hook, 0x0FBA80, sva, sizeof sva, &hooked_sv4),
             hook(g_sv6_hook, 0x0F88A0, svb, sizeof svb, &hooked_sv6), hook(g_sv10_hook, 0x0F8590, svb, sizeof svb, &hooked_sv10));
    }
    static const unsigned char zonecheck_bytes[] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50};
    logf("camera: zone check hook (0x0B2C10) %s", hook(g_zonecheck_hook, 0x0B2C10, zonecheck_bytes, sizeof zonecheck_bytes, &hooked_zonecheck));
    static const unsigned char traprun_bytes[] = {0x4C, 0x8B, 0xDC, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00};
    logf("camera: trap runner hook (0x0B18F0) %s", hook(g_traprun_hook, 0x0B18F0, traprun_bytes, sizeof traprun_bytes, &hooked_traprun));
    {
        // selftrap: 0x6A670 (leaf: cmp dword [rip -> 0x1540058], 0; je +3; xor eax, eax; ret at +0xB; jmp 0xA7920)
        static const unsigned char cbrun_bytes[] = {0x83, 0x3D, 0xE1, 0x59, 0x4D, 0x01, 0x00, 0x74, 0x03, 0x33, 0xC0};
        const char* rc = hook_leaf(g_cbrun_hook, 0x06A670, cbrun_bytes, sizeof cbrun_bytes, 0x0B, &hooked_cbrun);
        logf("selftrap: callback runner hook (0x06A670) %s", rc);
        if (!g_cbrun_hook) {   // fallback: the player's action-callback routine 0x535220
            static const unsigned char actcb_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
            logf("selftrap: action callback hook (0x535220, fallback) %s", hook(g_actcb_hook, 0x535220, actcb_bytes, sizeof actcb_bytes, &hooked_actcb));
        }
        static const unsigned char sparks_bytes[] = {0x40, 0x55, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xA8, 0x48, 0x81, 0xEC, 0x58, 0x01, 0x00, 0x00};
        logf("selftrap: floor sparks hook (0x1AE6C0) %s", hook(g_sparks_hook, 0x1AE6C0, sparks_bytes, sizeof sparks_bytes, &hooked_sparks));
    }
    {
        // P2 uses lockers: the close-on-lean check and the occupant write after it (mov [rdi+0x330],ecx; jmp rel32)
        static const unsigned char lockin_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x70};
        logf("p2lockers: hide check hook (0x54B770) %s", hook(g_lockin_hook, 0x54B770, lockin_bytes, sizeof lockin_bytes, &hooked_lockin));
        static const unsigned char lkclose_bytes[] = {0x48, 0x8B, 0x05, 0x7A, 0x7F, 0x00, 0x01, 0x8B, 0x48, 0x50, 0x89, 0x8F, 0x30, 0x03, 0x00, 0x00, 0xE9};
        if (std::memcmp(g_base + 0x54A107, lkclose_bytes, sizeof lkclose_bytes) == 0) g_lkclose_mid = safetyhook::create_mid(g_base + 0x54A111, lkclose_mid);
        logf("p2lockers: occupant mid hook (0x54A111) %s, P2 lockers %s", g_lkclose_mid ? "ok" : "failed", g_p2_lockers ? "on" : "off");
    }
    static const unsigned char msgsend_bytes[] = {0x40, 0x56, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBE, 0x80, 0x00, 0x00, 0x00};
    logf("diag: message send hook (0x0AF910) %s", hook(g_msgsend_hook, 0x0AF910, msgsend_bytes, sizeof msgsend_bytes, &hooked_msgsend));
    static const unsigned char walkto_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("diag: walk-to handler hook (0x541D30) %s", hook(g_walkto_hook, 0x541D30, walkto_bytes, sizeof walkto_bytes, &hooked_walkto));
    static const unsigned char pose_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("diag: pose handler hook (0x542070) %s", hook(g_pose_hook, 0x542070, pose_bytes, sizeof pose_bytes, &hooked_pose));
    {
        static const unsigned char mw_r[] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x40};
        static const unsigned char mw_s[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
        static const unsigned char mi_r[] = {0x40, 0x53, 0x57, 0x41, 0x54, 0x48, 0x83, 0xEC, 0x40};
        static const unsigned char mi_s[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
        logf("menus: weapon (Raiden 0x1EFA50) %s", hook(g_menu_hooks[0], 0x1EFA50, mw_r, sizeof mw_r, &menu_w_raiden));
        logf("menus: weapon (Snake 0x1ED240) %s", hook(g_menu_hooks[1], 0x1ED240, mw_s, sizeof mw_s, &menu_w_snake));
        logf("menus: item (Raiden 0x1EDF30) %s", hook(g_menu_hooks[2], 0x1EDF30, mi_r, sizeof mi_r, &menu_i_raiden));
        logf("menus: item (Snake 0x1EC2A0) %s", hook(g_menu_hooks[3], 0x1EC2A0, mi_s, sizeof mi_s, &menu_i_snake));
        static const unsigned char pickup_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20};
        logf("p2: pickup hook (0x2B7190) %s", hook(g_pickup_hook, 0x2B7190, pickup_bytes, sizeof pickup_bytes, &hooked_pickup));
        {
            static const unsigned char col_bytes[] = {0x48, 0x8D, 0x4B, 0x60, 0xE8};
            if (std::memcmp(g_base + 0x521593, col_bytes, sizeof col_bytes) == 0) g_collide_mid = safetyhook::create_mid(g_base + 0x521593, collide_mid);
            logf("p2: collision mid hook (0x521593) %s", g_collide_mid ? "ok" : "failed");
            static const unsigned char filt_bytes[] = {0x85, 0x46, 0x10, 0x0F, 0x84};
            if (std::memcmp(g_base + 0x798F8, filt_bytes, sizeof filt_bytes) == 0) g_ff_filter_mid = safetyhook::create_mid(g_base + 0x798F8, ff_filter_mid);
            logf("p2: hit pair filter mid hook (0x798F8) %s", g_ff_filter_mid ? "ok" : "failed");
            static const unsigned char bul_bytes[] = {0x48, 0x8B, 0x96, 0x40, 0x02, 0x00, 0x00};
            if (std::memcmp(g_base + 0x4AFE6C, bul_bytes, sizeof bul_bytes) == 0) g_ff_bullet_mid = safetyhook::create_mid(g_base + 0x4AFE6C, ff_bullet_mid);
            logf("p2: bullet owner mid hook (0x4AFE6C) %s", g_ff_bullet_mid ? "ok" : "failed");
        }
        static const unsigned char cu_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20};
        logf("camera: unregister hook (0x080C80) %s", hook(g_camunreg_hook, 0x080C80, cu_bytes, sizeof cu_bytes, &hooked_camunreg));
        static const unsigned char dn_bytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9};
        logf("diag: destroy-now hook (0x0A8D40) %s", hook(g_destroy_hook, 0x0A8D40, dn_bytes, sizeof dn_bytes, &hooked_destroy_now));
        static const unsigned char hit0[] = {0x40, 0x53, 0x56, 0x57, 0x41, 0x54, 0x48, 0x81, 0xEC, 0xA8, 0x00, 0x00, 0x00};
        static const unsigned char hit1[] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x40};
        logf("p2: hit callback 0x53FB60 %s", hook(g_hit_hooks[0], 0x53FB60, hit0, sizeof hit0, &hit_cb0));
        logf("p2: hit callback 0x540E20 %s", hook(g_hit_hooks[1], 0x540E20, hit1, sizeof hit1, &hit_cb1));
        for (int i = 0; i < 2; ++i) {
            uint32_t rva = i == 0 ? 0x57D4B9 : 0x715E45;
            if (g_base[rva] == 0xE8) g_aimcam_mid[i] = safetyhook::create_mid(g_base + rva, aimcam_slot_mid);
            logf("p2: aim camera slot fix at %06X %s", rva, g_aimcam_mid[i] ? "ok" : "failed");
        }
        static const unsigned char idx_bytes[] = {0x48, 0x8D, 0x05};
        for (int i = 0; i < 2; ++i) {
            uint32_t rva = i == 0 ? 0x5278A1 : 0x527985;
            if (std::memcmp(g_base + rva, idx_bytes, sizeof idx_bytes) == 0) g_p2_index_mid[i] = safetyhook::create_mid(g_base + rva, p2_index_mid);
            logf("p2: slot index fix at %06X %s", rva, g_p2_index_mid[i] ? "ok" : "failed");
        }
    }
    {
        static const unsigned char inj_bytes[] = {0x41, 0x0F, 0xBA, 0xE2, 0x0C};
        if (std::memcmp(g_base + 0x0AC1C8, inj_bytes, sizeof inj_bytes) == 0) g_pad_inject_mid = safetyhook::create_mid(g_base + 0x0AC1C8, pad_inject_mid);
        logf("pad: injected-input mid hook (0x0AC1C8) %s", g_pad_inject_mid ? "ok" : "failed");
    }
    static const unsigned char slotfollow_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0xC4, 0x0B, 0x00, 0x00};
    logf("camera: slot follow hook (0x075750) %s", hook(g_slotfollow_hook, 0x075750, slotfollow_bytes, sizeof slotfollow_bytes, &hooked_slotfollow));
    static const unsigned char vecread_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("camera: vector reader hook (0x0A6B60) %s", hook(g_vecread_hook, 0x0A6B60, vecread_bytes, sizeof vecread_bytes, &hooked_vecread));
    static const unsigned char render_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x05};
    if (std::memcmp(g_base + 0x085400, render_bytes, sizeof render_bytes) == 0)
        g_render_hook = safetyhook::create_inline(g_base + 0x085400, reinterpret_cast<void*>(&hooked_render));
    logf("camera: render hook (0x085400) %s", g_render_hook ? "ok" : "failed");
    // the draw commands' run (see item_screen_fix): only its first instruction (5 bytes) is replaced
    static const unsigned char cmdexec_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("camera: draw command run hook (0x086090) %s", hook(g_cmdexec_hook, 0x086090, cmdexec_bytes, sizeof cmdexec_bytes, &hooked_cmdexec));
    if (g_r2_probe) { g_r2_mid = safetyhook::create_mid(g_base + 0x0A8E30, r2_mid); logf("rng2probe: actor pass head hook %s", g_r2_mid ? "ok" : "failed"); }
    {
        int ok = 0;
        for (int i = 0; i < kGuardTypeCount; ++i) {
            const char* r = hook(g_guard_hooks[i], kGuardTypes[i].rva, kGuardTypes[i].b, kGuardTypes[i].n, kGuardFns[i]);
            if (g_guard_hooks[i]) ++ok; else logf("guards: update hook (0x%06X) %s", kGuardTypes[i].rva, r);
        }
        logf("guards: update hooks %d/%d, nearer player %s", ok, kGuardTypeCount, g_guard_near ? "on" : "off");
        static const unsigned char squad_bytes[] = {0x41, 0x56, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00};
        logf("guards: squad command hook (0x1338E0) %s, P2 squad record %s", hook(g_squad_hook, 0x1338E0, squad_bytes, sizeof squad_bytes, &hooked_squad), g_guard_squad ? "on" : "off");
        logf("guards: P2's Nikita missile seen by types 456FC0 / 45A700 %s (acts with the update hooks and guardnear)", g_guard_missile ? "on" : "off");
    }
    {
        // cameras notice P2's Nikita missile (see "Cameras notice"): both sites or none (MGSHDFix patterns: none overlap)
        static const unsigned char c1[] = {0x48, 0x0F, 0xBE, 0x87, 0xF5, 0x09, 0x00, 0x00};   // 0x3A880A movsx rax,byte [rdi+0x9F5]
        static const unsigned char c2[] = {0x41, 0xBF, 0x01, 0x00, 0x00, 0x00};               // 0x3AAEE1 mov r15d,1
        static const unsigned char t1[] = {0x83, 0x3D}, t2[] = {0x01, 0x75};                  // 0x3A87B8 / 0x3AAE86: cmp dword [rip+x],1; jne
        auto test_ok = [](uint32_t rva) {
            int32_t rel; std::memcpy(&rel, g_base + rva + 2, 4);
            return std::memcmp(g_base + rva, t1, 2) == 0 && rva + 7 + static_cast<uint32_t>(rel) == 0x17DF7E4 && std::memcmp(g_base + rva + 6, t2, 2) == 0;
        };
        bool ok = std::memcmp(g_base + 0x3A880A, c1, sizeof c1) == 0 && std::memcmp(g_base + 0x3AAEE1, c2, sizeof c2) == 0 && test_ok(0x3A87B8) && test_ok(0x3AAE86);
        if (ok) { g_cammsl_mid[0] = safetyhook::create_mid(g_base + 0x3A880A, cammsl_rsi_mid); g_cammsl_mid[1] = safetyhook::create_mid(g_base + 0x3AAEE1, cammsl_r14_mid); }
        if (!(g_cammsl_mid[0] && g_cammsl_mid[1])) { g_cammsl_mid[0] = {}; g_cammsl_mid[1] = {}; }
        logf("guards: camera missile hooks (0x3A880A, 0x3AAEE1) %s, P2's missile seen by cameras %s", g_cammsl_mid[0] ? "ok" : ok ? "failed" : "not installed (bytes differ)", g_cam_missile ? "on" : "off");
    }
    {
        // sensors see the chosen player (see "sensors see the chosen player"): both updates or none
        // (MGSHDFix patterns: none overlap 0x3A8720+16 / 0x3AADF0+16; no branch into the relocated bytes)
        int ok = 0;
        for (int i = 0; i < kSensorTypeCount; ++i) {
            const char* r = hook(g_sensor_hooks[i], kSensorTypes[i].rva, kSensorTypes[i].b, kSensorTypes[i].n, kSensorFns[i]);
            if (g_sensor_hooks[i]) ++ok;
            logf("guards: sensor update hook %s (0x%06X) %s", kSensorTypes[i].name, kSensorTypes[i].rva, r);
        }
        if (ok != kSensorTypeCount) for (auto& h : g_sensor_hooks) h = {};
        logf("guards: sensor hooks %d/%d (0x3A8720, 0x3AADF0)%s, chosen player %s (acts with guardnear and guardview)", ok, kSensorTypeCount,
             ok != kSensorTypeCount ? " removed" : "", g_sensor_near ? "on" : "off");
    }
    {
        // claymores: the other player's contact (see "claymores"). The whole decision block 0x4B7E41..0x4B7E7C
        // is checked (MGSHDFix: only the generic any-call pattern matches, on the E8 of cmp [rdx+0xE8] at 0x4B7E52)
        static const unsigned char cb[] = {0x48, 0x8B, 0x05, 0x40, 0xA2, 0x09, 0x01, 0x48, 0x85, 0xC0, 0x74, 0x68,   // mov rax,[0x1552088]; test; je 0x4B7EB5
                                           0x8B, 0x40, 0x50, 0x39, 0x82, 0xE8, 0x00, 0x00, 0x00, 0x75, 0x5D,         // 0x4B7E4D mov eax,[rax+0x50]; cmp [rdx+0xE8],eax; jne 0x4B7EB5
                                           0x48, 0x8B, 0x05, 0xE1, 0x14, 0x49, 0x00, 0x66, 0x83, 0xB8, 0x02, 0x01, 0x00, 0x00, 0x00, 0x75, 0x0D,   // [[0x949340]+0x102] != 0 -> 0x4B7E76
                                           0x48, 0xF7, 0x05, 0x24, 0xA2, 0x09, 0x01, 0x00, 0x20, 0x00, 0x00, 0x74, 0x3F,   // status & 0x2000 == 0 -> 0x4B7EB5
                                           0x48, 0x8B, 0x81, 0xA0, 0x00, 0x00, 0x00};                                // 0x4B7E76 mov rax,[rcx+0xA0]
        static const unsigned char ray[] = {0x8B, 0x0D, 0xE1, 0x04, 0x1D, 0x01};                                     // 0x4B7EB5 mov ecx,[0x168839C]
        bool ok = std::memcmp(g_base + 0x4B7E41, cb, sizeof cb) == 0 && std::memcmp(g_base + 0x4B7EB5, ray, sizeof ray) == 0;
        if (ok) g_clay_mid = safetyhook::create_mid(g_base + 0x4B7E4D, clay_mid);
        logf("claymore: other-player contact hook (0x4B7E4D) %s, P2's contact like P1's %s", g_clay_mid ? "ok" : ok ? "failed" : "not installed (bytes differ)", g_clay_p2 ? "on" : "off");
    }
    {
        struct { uint32_t rva; unsigned char b[7]; } sites[3] = {
            {0x535679, {0x0F, 0xBF, 0x88, 0x60, 0x0A, 0x00, 0x00}},
            {0x535693, {0x0F, 0xBF, 0x88, 0x62, 0x0A, 0x00, 0x00}},
            {0x5358F1, {0x48, 0x89, 0x88, 0x08, 0x0C, 0x00, 0x00}}};
        int ok = 0;
        for (int i = 0; i < 3; ++i)
            if (std::memcmp(g_base + sites[i].rva, sites[i].b, 7) == 0) { g_fp_mid[i] = safetyhook::create_mid(g_base + sites[i].rva, fp_slot_mid); if (g_fp_mid[i]) ++ok; }
        logf("camera: first-person slot hooks %d/3", ok);
    }
    static const unsigned char hair_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    logf("P2 hair: script hair ctor hook (0x0C9820) %s", hook(g_hair_ctor_hook, 0x0C9820, hair_bytes, sizeof hair_bytes, &hooked_hair_ctor));
    static const unsigned char closeup_bytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};   // MGSHDFix patterns: none overlap 0x547370
    logf("P1 look: script close-up body ctor hook (0x547370) %s", hook(g_closeup_ctor_hook, 0x547370, closeup_bytes, sizeof closeup_bytes, &hooked_closeup_ctor));
    static const unsigned char shm_bytes[] = {0x40, 0x55, 0x53, 0x57, 0x41, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xF8};
    logf("P2 shadow: shadow manager hook (0x588210) %s", hook(g_shadowmgr_hook, 0x588210, shm_bytes, sizeof shm_bytes, &hooked_shadowmgr));
    logf("camera: GCL camera hook (0x06C4F0) %s", hook(g_gclcam_hook, 0x06C4F0, gclcam_bytes, sizeof gclcam_bytes, &hooked_gclcam));
    logf("sim hooks: mask %X (1 radar, 2 lockers, 4 guards, 8 squad, 0x10 door brake, 0x20 camera missile, 0x40 sensors, 0x80 claymore; a lobby host turns off a feature missing on either copy)", sim_hook_mask());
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
