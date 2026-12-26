// Bot I/O for mgs2coop_re.asi: input through the game's own window messages, memory snapshots
// and diffs, and screenshots taken from the D3D11 back buffer in a Present hook.
//
// Methods (all off the main thread; none calls game code):
//   win.info                          the game's window handle, size, foreground state
//   win.key     {vk, holdMs?}         posts WM_KEYDOWN, waits, posts WM_KEYUP to the game window
//   re.snap     {name, section?}      copies a section (default .data) under a name
//   re.diff     {a, b?, max?}         dwords that differ between snapshot a and b (or live memory)
//   game.frames                       Present calls so far, and the thread that makes them
//   game.screenshot {path}            next back buffer as a 32-bit BMP at an absolute path
//   game.video  {path, every, width}  every n-th picture, made smaller, into a mapped file (see VidHead); path "" stops

#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <coopbridge/server.h>
#include <safetyhook.hpp>

using coopbridge::json::Value;

namespace botio {
namespace {

unsigned char* g_base = nullptr;
struct Sec { uint32_t rva, size; };
std::map<std::string, Sec> g_secs;
std::map<std::string, std::vector<uint32_t>> g_snaps;
std::map<std::string, uint32_t> g_snap_rva;
std::mutex g_snap_mu;

SafetyHookInline g_present_hook;
std::atomic<uint64_t> g_presents{0};
std::atomic<DWORD> g_present_tid{0};
std::atomic<int> g_shot_state{0};  // 0 idle, 1 requested, 2 done, 3 failed
std::mutex g_shot_mu;
std::wstring g_shot_path;
std::string g_shot_result;

std::string hex32(uint32_t v) { char b[16]; std::snprintf(b, sizeof b, "%08X", v); return b; }

HWND find_window() {
    struct Ctx { HWND best = nullptr; long area = 0; } ctx;
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
        RECT r; GetClientRect(h, &r);
        long a = (r.right - r.left) * (r.bottom - r.top);
        auto* c = reinterpret_cast<Ctx*>(p);
        if (a > c->area) { c->area = a; c->best = h; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

bool write_bmp(const std::wstring& path, const unsigned char* px, UINT pitch, UINT w, UINT h, DXGI_FORMAT fmt, std::string& err) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) { err = "cannot open output file"; return false; }
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    ih.biSize = sizeof ih; ih.biWidth = static_cast<LONG>(w); ih.biHeight = -static_cast<LONG>(h);
    ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + w * h * 4;
    std::fwrite(&fh, sizeof fh, 1, f); std::fwrite(&ih, sizeof ih, 1, f);
    std::vector<unsigned char> row(w * 4);
    for (UINT y = 0; y < h; ++y) {
        const unsigned char* s = px + y * pitch;
        for (UINT x = 0; x < w; ++x) {
            unsigned char r, g, b;
            if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
                uint32_t v; std::memcpy(&v, s + x * 4, 4);
                r = (v & 0x3FF) >> 2; g = ((v >> 10) & 0x3FF) >> 2; b = ((v >> 20) & 0x3FF) >> 2;
            } else if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                       fmt == DXGI_FORMAT_B8G8R8X8_UNORM) {
                b = s[x * 4]; g = s[x * 4 + 1]; r = s[x * 4 + 2];
            } else {  // R8G8B8A8 and anything else 32-bit
                r = s[x * 4]; g = s[x * 4 + 1]; b = s[x * 4 + 2];
            }
            row[x * 4] = b; row[x * 4 + 1] = g; row[x * 4 + 2] = r; row[x * 4 + 3] = 255;
        }
        std::fwrite(row.data(), row.size(), 1, f);
    }
    std::fclose(f);
    return true;
}

void capture(IDXGISwapChain* sc) {
    std::wstring path;
    { std::lock_guard<std::mutex> g(g_shot_mu); path = g_shot_path; }
    std::string err;
    ID3D11Texture2D* bb = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Texture2D* st = nullptr;
    bool ok = false;
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) && bb) {
        bb->GetDevice(&dev); dev->GetImmediateContext(&ctx);
        D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
        if (d.SampleDesc.Count > 1) { err = "multisampled back buffer"; }
        else {
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &st))) {
                ctx->CopyResource(st, bb);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
                    ok = write_bmp(path, static_cast<unsigned char*>(m.pData), m.RowPitch, d.Width, d.Height, d.Format, err);
                    ctx->Unmap(st, 0);
                    if (ok) err = std::to_string(d.Width) + "x" + std::to_string(d.Height) + " format " + std::to_string(static_cast<int>(d.Format));
                } else err = "map failed";
            } else err = "staging texture failed";
        }
    } else err = "GetBuffer failed";
    if (st) st->Release(); if (ctx) ctx->Release(); if (dev) dev->Release(); if (bb) bb->Release();
    { std::lock_guard<std::mutex> g(g_shot_mu); g_shot_result = err; }
    g_shot_state.store(ok ? 2 : 3);
}

// The live picture for the cutscene editor (local/scene_studio): two pictures in a mapped file, written in turn. The copy
// from the card is read some pictures later, so nothing waits for it.
struct VidHead { uint32_t magic, seq, w, h, frame[2], pad[10]; };   // seq & 1: the newest slot; frame: the scene's frame [0x94E098] it shows
constexpr size_t kVidMax = 1280 * 720 * 4;
struct Vid {
    HANDLE file = INVALID_HANDLE_VALUE, map = nullptr; unsigned char* mem = nullptr; int every = 2, width = 960;
    ID3D11Texture2D* st[3] = {}; uint32_t frame[3] = {}; bool full[3] = {}; UINT w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; int next = 0; uint64_t n = 0;
} g_vid;
std::mutex g_vid_mu;
void vid_textures_drop() { for (int i = 0; i < 3; ++i) { if (g_vid.st[i]) g_vid.st[i]->Release(); g_vid.st[i] = nullptr; g_vid.full[i] = false; } g_vid.w = 0; }
void vid_write(const unsigned char* px, UINT pitch, uint32_t frame) {
    auto* H = reinterpret_cast<VidHead*>(g_vid.mem);
    const UINT step = std::max<UINT>(1, (g_vid.w + g_vid.width - 1) / g_vid.width), w = g_vid.w / step, h = g_vid.h / step;
    if (static_cast<size_t>(w) * h * 4 > kVidMax) return;
    const uint32_t slot = (H->seq + 1) & 1; auto* o = reinterpret_cast<uint32_t*>(g_vid.mem + sizeof(VidHead) + slot * kVidMax);
    const bool ten = g_vid.fmt == DXGI_FORMAT_R10G10B10A2_UNORM, bgr = g_vid.fmt == DXGI_FORMAT_B8G8R8A8_UNORM || g_vid.fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || g_vid.fmt == DXGI_FORMAT_B8G8R8X8_UNORM;
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) {
        uint32_t a = 0, b = 0, c = 0;
        for (UINT j = 0; j < step; ++j) {
            const auto* s = reinterpret_cast<const uint32_t*>(px + (y * step + j) * pitch) + x * step;
            for (UINT i = 0; i < step; ++i) { const uint32_t v = s[i]; if (ten) { a += v >> 2 & 255; b += v >> 12 & 255; c += v >> 22 & 255; } else { a += v & 255; b += v >> 8 & 255; c += v >> 16 & 255; } }
        }
        const uint32_t d = step * step; a /= d; b /= d; c /= d;
        *o++ = bgr ? a | b << 8 | c << 16 : c | b << 8 | a << 16;   // B, G, R, 0
    }
    H->w = w; H->h = h; H->frame[slot] = frame;
    std::atomic_thread_fence(std::memory_order_release);
    H->seq = H->seq + 1;
}
void vid_present(IDXGISwapChain* sc) {
    std::lock_guard<std::mutex> g(g_vid_mu);
    if (!g_vid.mem || g_vid.n++ % static_cast<uint64_t>(g_vid.every)) return;
    ID3D11Texture2D* bb = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) return;
    bb->GetDevice(&dev); dev->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    if (d.SampleDesc.Count == 1) {
        if (d.Width != g_vid.w || d.Height != g_vid.h || d.Format != g_vid.fmt) {
            vid_textures_drop();
            D3D11_TEXTURE2D_DESC t = d; t.Usage = D3D11_USAGE_STAGING; t.BindFlags = 0; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ; t.MiscFlags = 0; t.MipLevels = 1; t.ArraySize = 1;
            bool ok = true; for (auto*& x : g_vid.st) ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &x));
            if (ok) { g_vid.w = d.Width; g_vid.h = d.Height; g_vid.fmt = d.Format; } else vid_textures_drop();
        }
        if (g_vid.w) {
            const int k = g_vid.next; D3D11_MAPPED_SUBRESOURCE m;   // the oldest copy first
            if (g_vid.full[k] && SUCCEEDED(ctx->Map(g_vid.st[k], 0, D3D11_MAP_READ, 0, &m))) { vid_write(static_cast<unsigned char*>(m.pData), m.RowPitch, g_vid.frame[k]); ctx->Unmap(g_vid.st[k], 0); }
            ctx->CopyResource(g_vid.st[k], bb); g_vid.full[k] = true; g_vid.frame[k] = *reinterpret_cast<const uint32_t*>(g_base + 0x94E098);
            g_vid.next = (k + 1) % 3;
        }
    }
    ctx->Release(); dev->Release(); bb->Release();
}
std::string vid_start(const std::string& path, int every, int width) {
    std::lock_guard<std::mutex> g(g_vid_mu);
    if (g_vid.mem) UnmapViewOfFile(g_vid.mem);
    if (g_vid.map) CloseHandle(g_vid.map);
    if (g_vid.file != INVALID_HANDLE_VALUE) CloseHandle(g_vid.file);
    g_vid.mem = nullptr; g_vid.map = nullptr; g_vid.file = INVALID_HANDLE_VALUE;
    if (path.empty()) return "off";
    g_vid.every = std::clamp(every, 1, 60); g_vid.width = std::clamp(width, 160, 1280);
    const DWORD size = static_cast<DWORD>(sizeof(VidHead) + 2 * kVidMax);
    g_vid.file = CreateFileW(std::wstring(path.begin(), path.end()).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (g_vid.file == INVALID_HANDLE_VALUE) return "the file could not be opened";
    g_vid.map = CreateFileMappingW(g_vid.file, nullptr, PAGE_READWRITE, 0, size, nullptr);
    if (g_vid.map) g_vid.mem = static_cast<unsigned char*>(MapViewOfFile(g_vid.map, FILE_MAP_ALL_ACCESS, 0, 0, size));
    if (!g_vid.mem) return "the file could not be mapped";
    auto* H = reinterpret_cast<VidHead*>(g_vid.mem); H->seq = 0; H->magic = 0x3156534D;   // 'MSV1'
    return "ok";
}

HRESULT WINAPI hooked_present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    g_present_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    if (g_shot_state.load() == 1) capture(sc);
    vid_present(sc);
    return g_present_hook.call<HRESULT>(sc, sync, flags);
}

std::string install_present_hook() {
    WNDCLASSEXW wc{sizeof wc}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"mgs2coop_dummy";
    RegisterClassExW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr, wc.hInstance, nullptr);
    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 1; scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = w; scd.SampleDesc.Count = 1; scd.Windowed = TRUE; scd.BufferDesc.Width = 8; scd.BufferDesc.Height = 8;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &scd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr) || !sc) { DestroyWindow(w); return "dummy swap chain failed"; }
    void* present = (*reinterpret_cast<void***>(sc))[8];
    sc->Release(); ctx->Release(); dev->Release(); DestroyWindow(w);
    g_present_hook = safetyhook::create_inline(present, reinterpret_cast<void*>(&hooked_present));
    return g_present_hook ? "ok" : "hook failed";
}

// ---- pad injection --------------------------------------------------------------------------
// The engine's pad writer (0x0AC180) fills pad 0 (0x167D710) and the direct pad (0x167D7B0),
// 40-byte entries: +4 buttons, +8 press edges, +0xC release edges. After it returns we OR the
// bot's buttons into both and recompute the edges, so menus and gameplay see a held button.
constexpr uint32_t kPadWriterRva = 0x0AC160;      // real entry; 0x0AC180 is a chained fragment of it
constexpr uint32_t kPadWriterFragRva = 0x0AC180;
constexpr uint32_t kPad0Rva = 0x167D710;
constexpr uint32_t kPadDirectRva = 0x167D7B0;
SafetyHookInline g_pad_hook;
std::atomic<uint32_t> g_inject{0};
std::atomic<int> g_inject_left{0};          // pad-writer calls left to hold g_inject
std::atomic<uint64_t> g_pad_calls{0};
uint32_t g_prev_final[2] = {0, 0};

void apply_injection() {
    uint32_t inj = 0;
    if (g_inject_left.load() > 0) { inj = g_inject.load(); g_inject_left.fetch_sub(1); }
    const uint32_t rvas[2] = {kPad0Rva, kPadDirectRva};
    for (int i = 0; i < 2; ++i) {
        auto* pad = reinterpret_cast<uint32_t*>(g_base + rvas[i]);
        uint32_t final_ = pad[1] | inj;
        uint32_t prev = g_prev_final[i];
        pad[1] = final_;
        pad[2] = final_ & ~prev;
        pad[3] = prev & ~final_;
        g_prev_final[i] = final_;
    }
}

// Raw-pad injection: the writer's parser 0x0AC520(out, pad, raw, len) turns the PS2-style raw
// report at 0x17DBB40 (len 9: [2..4] buttons active-low, [5..8] sticks rx ry lx ly, 0x80 centre)
// into buttons, the direction angle (+0x10 of the pad, from the D-pad bits or the left stick,
// camera-relative) and the stick bytes. Feeding it a modified copy of that report makes the
// engine compute everything itself, as for a real pad.
constexpr uint32_t kPadParseRva = 0x0AC520;
constexpr uint32_t kRawPadRva = 0x17DBB40;
SafetyHookInline g_parse_hook;
std::atomic<uint32_t> g_raw_buttons{0};
std::atomic<uint32_t> g_raw_sticks{0x80808080};   // bytes: rx, ry, lx, ly (low to high)
std::atomic<int> g_raw_left{0};                    // parser calls left to inject
std::atomic<uint64_t> g_raw_calls{0};
unsigned char g_raw_copy[64];

// ---- a real controller through XInput (plugins/mgs2coop_pad.txt: "xinput <index> merge|replace") --
// Lets each copy on one PC read its own controller regardless of window focus: the controller is
// turned into the PS2-style raw report the parser expects. "replace" ignores what the game's input
// layer delivered (the guest copy, so it never takes controller 1); "merge" adds to it (the host,
// whose menus still work through the game's own input when focused). Bot injection wins over both.
struct XGamepad { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
struct XState { DWORD dwPacketNumber; XGamepad Gamepad; };
using XGetState = DWORD(WINAPI*)(DWORD, XState*);
XGetState g_xget = nullptr;
int g_xpad = -1;
bool g_xmerge = false;
std::atomic<uint64_t> g_x_reads{0}, g_x_live{0};
std::string g_x_info = "off";

void xinput_load_config() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&xinput_load_config), &self);
    wchar_t path[MAX_PATH]; GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir(path); dir = dir.substr(0, dir.find_last_of(L"\\/"));
    FILE* f = _wfopen((dir + L"\\mgs2coop_pad.txt").c_str(), L"r");
    if (!f) return;
    char line[128], mode[32] = {};
    int idx = -1;
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "xinput %d %31s", &idx, mode) >= 1) { g_xpad = idx; g_xmerge = std::strcmp(mode, "merge") == 0; }
    }
    std::fclose(f);
    if (g_xpad < 0) return;
    for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        if (HMODULE m = LoadLibraryW(dll)) {
            g_xget = reinterpret_cast<XGetState>(GetProcAddress(m, "XInputGetState"));
            if (g_xget) { char b[96]; std::snprintf(b, sizeof b, "controller %d (%s) from %ls", g_xpad, g_xmerge ? "merge" : "replace", dll); g_x_info = b; return; }
        }
    }
    g_x_info = "XInput not found";
    g_xpad = -1;
}

// PS2 bits: raw[3] = L2 1, R2 2, L1 4, R1 8, Triangle 0x10, Circle 0x20, Cross 0x40, Square 0x80;
// raw[2] = Select 1, L3 2, R3 4, Start 8, Up 0x10, Right 0x20, Down 0x40, Left 0x80 (all active-low).
uint32_t xinput_bits(const XGamepad& g) {
    uint32_t m = 0; WORD b = g.wButtons;
    if (g.bLeftTrigger > 40) m |= 0x01;
    if (g.bRightTrigger > 40) m |= 0x02;
    if (b & 0x0100) m |= 0x04;    // LB -> L1
    if (b & 0x0200) m |= 0x08;    // RB -> R1
    if (b & 0x8000) m |= 0x10;    // Y -> Triangle
    if (b & 0x2000) m |= 0x20;    // B -> Circle
    if (b & 0x1000) m |= 0x40;    // A -> Cross
    if (b & 0x4000) m |= 0x80;    // X -> Square
    if (b & 0x0020) m |= 0x100;   // Back -> Select
    if (b & 0x0040) m |= 0x200;   // LS -> L3
    if (b & 0x0080) m |= 0x400;   // RS -> R3
    if (b & 0x0010) m |= 0x800;   // Start
    if (b & 0x0001) m |= 0x1000;  // D-pad
    if (b & 0x0008) m |= 0x2000;
    if (b & 0x0002) m |= 0x4000;
    if (b & 0x0004) m |= 0x8000;
    return m;
}
unsigned char stick_byte(SHORT v, bool invert) {
    int x = (static_cast<int>(v) + 32768) >> 8;   // 0..255, 128 centre
    if (x < 0) x = 0; if (x > 255) x = 255;
    return static_cast<unsigned char>(invert ? 255 - x : x);
}
// Builds the report into g_raw_copy; returns the length to parse, or 0 to leave the report alone.
int xinput_report(const unsigned char* raw, int len) {
    if (g_xpad < 0 || !g_xget) return 0;
    static const unsigned char neutral[9] = {0, 0, 0xFF, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
    XState st{};
    bool live = g_xget(static_cast<DWORD>(g_xpad), &st) == 0;
    g_x_reads.fetch_add(1, std::memory_order_relaxed);
    if (live) g_x_live.fetch_add(1, std::memory_order_relaxed);
    if (g_xmerge && len >= 9) std::memcpy(g_raw_copy, raw, len < 64 ? len : 64);
    else { std::memcpy(g_raw_copy, neutral, sizeof neutral); len = 9; }
    if (!live) return len;
    uint32_t m = xinput_bits(st.Gamepad);
    g_raw_copy[3] &= static_cast<unsigned char>(~(m & 0xFF));
    g_raw_copy[2] &= static_cast<unsigned char>(~((m >> 8) & 0xFF));
    auto dead = [](SHORT v) { return v > -8000 && v < 8000; };
    const XGamepad& g = st.Gamepad;
    if (!g_xmerge || !dead(g.sThumbRX) || !dead(g.sThumbRY)) { g_raw_copy[5] = stick_byte(g.sThumbRX, false); g_raw_copy[6] = stick_byte(g.sThumbRY, true); }
    if (!g_xmerge || !dead(g.sThumbLX) || !dead(g.sThumbLY)) { g_raw_copy[7] = stick_byte(g.sThumbLX, false); g_raw_copy[8] = stick_byte(g.sThumbLY, true); }
    return len;
}

// A report of 9 bytes or more makes the pad writer (0x0AC2AC) copy 12 pressure bytes from
// raw+9 (shorter ones get 0xFF/0 synthesized from the buttons). Our reports were 9 bytes, so the
// pressure was whatever followed (zeros): Square was "pressed" with no pressure and releasing it
// never fired. Make the report 21 bytes and give each pressed button full pressure, using the
// game's own button -> pressure index table (0x949588 + k for button bit 15 - k, <0 = none).
// keep: the incoming report already had real pressure bytes (merge mode); keep those.
int fill_pressure(int len, bool keep) {
    if (len < 9) return len;
    bool had = keep && len >= 21;
    uint32_t b = ~((static_cast<uint32_t>(g_raw_copy[2]) << 8) | g_raw_copy[3]) & 0xFFFF;
    for (int k = 0; k < 16; ++k) {
        auto idx = *reinterpret_cast<const signed char*>(g_base + 0x949588 + k);
        if (idx < 0 || idx >= 12) continue;
        if (b & (1u << (15 - k))) g_raw_copy[9 + idx] = 0xFF;
        else if (!had) g_raw_copy[9 + idx] = 0;
    }
    return len < 21 ? 21 : len;
}

void hooked_pad_parse(void* out, void* pad, unsigned char* raw, int len) {
    if (raw == g_base + kRawPadRva) {
        g_raw_calls.fetch_add(1, std::memory_order_relaxed);
        if (g_raw_left.load() > 0) {
            g_raw_left.fetch_sub(1);
            std::memcpy(g_raw_copy, raw, sizeof g_raw_copy);
            if (len < 9) {
                // No device report (the input layer sets length 0 while the window is unfocused):
                // inject into a neutral 9-byte report instead.
                static const unsigned char neutral[9] = {0, 0, 0xFF, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
                std::memcpy(g_raw_copy, neutral, sizeof neutral);
                len = 9;
            }
            uint32_t m = g_raw_buttons.load();
            g_raw_copy[3] &= static_cast<unsigned char>(~(m & 0xFF));
            g_raw_copy[2] &= static_cast<unsigned char>(~((m >> 8) & 0xFF));
            g_raw_copy[4] &= static_cast<unsigned char>(~((m >> 16) & 0xFF));
            if (len >= 9) {
                uint32_t st = g_raw_sticks.load();
                std::memcpy(g_raw_copy + 5, &st, 4);
            }
            len = fill_pressure(len, true);
            g_parse_hook.call<void>(out, pad, g_raw_copy, len);
            return;
        }
        if (int xl = xinput_report(raw, len)) { xl = fill_pressure(xl, g_xmerge); g_parse_hook.call<void>(out, pad, g_raw_copy, xl); return; }
    }
    g_parse_hook.call<void>(out, pad, raw, len);
}

std::string install_parse_hook() {
    static const unsigned char expect[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57};
    if (std::memcmp(g_base + kPadParseRva, expect, sizeof expect) != 0) return "pad parser bytes differ; not hooked";
    DWORD64 image = 0;
    auto* rf = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(g_base) + kPadParseRva, &image, nullptr);
    if (!rf || rf->BeginAddress != kPadParseRva) return "pad parser entry not in unwind table; not hooked";
    g_parse_hook = safetyhook::create_inline(g_base + kPadParseRva, reinterpret_cast<void*>(&hooked_pad_parse));
    return g_parse_hook ? "ok" : "hook failed";
}

void hooked_pad_writer() {
    g_pad_hook.call<void>();
    g_pad_calls.fetch_add(1, std::memory_order_relaxed);
    apply_injection();
}

std::string install_pad_hook() {
    // Refuse to hook unless this build looks as expected: the unwind table says the function starts
    // at kPadWriterRva, and its chained fragment begins with mov [rsp+60h], rbx; call rel32.
    static const unsigned char expect[] = {0x48, 0x89, 0x5C, 0x24, 0x60, 0xE8};
    if (std::memcmp(g_base + kPadWriterFragRva, expect, sizeof expect) != 0) return "pad writer bytes differ; not hooked";
    DWORD64 image = 0;
    auto* rf = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(g_base) + kPadWriterRva, &image, nullptr);
    if (!rf || rf->BeginAddress != kPadWriterRva) return "pad writer entry not in unwind table; not hooked";
    g_pad_hook = safetyhook::create_inline(g_base + kPadWriterRva, reinterpret_cast<void*>(&hooked_pad_writer));
    return g_pad_hook ? "ok" : "hook failed";
}

}  // namespace

void raw_inject(uint32_t buttons, uint32_t sticks, int frames) {
    g_raw_buttons.store(buttons); g_raw_sticks.store(sticks); g_raw_left.store(frames);
}

std::string init(coopbridge::Server& s, unsigned char* base, const std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>>& secs) {
    g_base = base;
    for (auto& [n, rs] : secs) g_secs[n] = {rs.first, rs.second};

    s.Register("win.info", [](const Value&) {
        HWND h = find_window();
        Value v = Value::object();
        char b[32]; std::snprintf(b, sizeof b, "%p", static_cast<void*>(h)); v.set("hwnd", b);
        if (h) {
            RECT r; GetClientRect(h, &r);
            v.set("w", static_cast<double>(r.right)); v.set("h", static_cast<double>(r.bottom));
            v.set("foreground", GetForegroundWindow() == h);
            wchar_t t[128] = {}; GetWindowTextW(h, t, 128);
            std::string title; for (wchar_t c : t) { if (!c) break; title += c < 128 ? static_cast<char>(c) : '?'; }
            v.set("title", title);
        }
        return v;
    }, false);

    s.Register("win.key", [](const Value& p) {
        HWND h = find_window();
        if (!h) throw coopbridge::Error(-32000, "no game window");
        UINT vk = static_cast<UINT>(p.get("vk").asNumber(0));
        int hold = static_cast<int>(p.get("holdMs").asNumber(80));
        UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        LPARAM down = 1 | (static_cast<LPARAM>(sc) << 16);
        LPARAM up = down | (1LL << 30) | (1LL << 31);
        PostMessageW(h, WM_KEYDOWN, vk, down);
        std::this_thread::sleep_for(std::chrono::milliseconds(hold));
        PostMessageW(h, WM_KEYUP, vk, up);
        Value v = Value::object(); v.set("ok", true); return v;
    }, false);

    s.Register("re.snap", [](const Value& p) {
        std::string name = p.get("name").asString("a");
        std::string secn = p.get("section").asString(".data");
        auto it = g_secs.find(secn);
        if (it == g_secs.end()) throw coopbridge::Error(-32602, "unknown section");
        std::vector<uint32_t> buf(it->second.size / 4);
        std::memcpy(buf.data(), g_base + it->second.rva, buf.size() * 4);
        std::lock_guard<std::mutex> g(g_snap_mu);
        g_snaps[name] = std::move(buf); g_snap_rva[name] = it->second.rva;
        Value v = Value::object(); v.set("dwords", static_cast<double>(g_snaps[name].size())); return v;
    }, false);

    s.Register("re.diff", [](const Value& p) {
        std::lock_guard<std::mutex> g(g_snap_mu);
        auto a = g_snaps.find(p.get("a").asString("a"));
        if (a == g_snaps.end()) throw coopbridge::Error(-32602, "unknown snapshot a");
        uint32_t rva = g_snap_rva[a->first];
        const uint32_t* bp = nullptr;
        std::string bn = p.get("b").asString("");
        if (!bn.empty()) {
            auto b = g_snaps.find(bn);
            if (b == g_snaps.end() || b->second.size() != a->second.size()) throw coopbridge::Error(-32602, "unknown snapshot b");
            bp = b->second.data();
        } else bp = reinterpret_cast<const uint32_t*>(g_base + rva);
        size_t max = static_cast<size_t>(p.get("max").asNumber(2000));
        Value out = Value::array();
        size_t total = 0;
        for (size_t i = 0; i < a->second.size(); ++i) {
            if (a->second[i] == bp[i]) continue;
            ++total;
            if (out.items().size() < max) {
                Value o = Value::object();
                o.set("rva", hex32(rva + static_cast<uint32_t>(i * 4)));
                o.set("a", hex32(a->second[i])); o.set("b", hex32(bp[i]));
                out.push(o);
            }
        }
        Value v = Value::object(); v.set("total", static_cast<double>(total)); v.set("changes", out); return v;
    }, false);

    s.Register("game.frames", [](const Value&) {
        Value v = Value::object();
        v.set("presents", static_cast<double>(g_presents.load()));
        v.set("present_tid", static_cast<double>(g_present_tid.load()));
        return v;
    }, false);

    s.Register("game.screenshot", [](const Value& p) {
        std::string path = p.get("path").asString("");
        if (path.empty()) throw coopbridge::Error(-32602, "need an absolute path");
        {
            std::lock_guard<std::mutex> g(g_shot_mu);
            g_shot_path = std::wstring(path.begin(), path.end());
        }
        g_shot_state.store(1);
        for (int i = 0; i < 300 && g_shot_state.load() == 1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        int st = g_shot_state.exchange(0);
        std::string res; { std::lock_guard<std::mutex> g(g_shot_mu); res = g_shot_result; }
        if (st == 1) throw coopbridge::Error(-32001, "no frame presented within 3 s");
        if (st == 3) throw coopbridge::Error(-32000, res);
        Value v = Value::object(); v.set("info", res); return v;
    }, false);

    s.Register("game.video", [](const Value& p) {
        Value v = Value::object(); v.set("info", vid_start(p.get("path").asString(""), static_cast<int>(p.get("every").asNumber(2)), static_cast<int>(p.get("width").asNumber(960)))); return v;
    }, false);

    s.Register("pad.press", [](const Value& p) {
        // Hold `buttons` (pad bit mask, hex string or number) for `frames` pad updates, then wait
        // `after` more updates with nothing held, so consecutive presses register as separate edges.
        const Value& b = p.get("buttons");
        uint32_t buttons = b.isString() ? static_cast<uint32_t>(std::stoul(b.str(), nullptr, 16)) : static_cast<uint32_t>(b.asNumber(0));
        int frames = static_cast<int>(p.get("frames").asNumber(6));
        int after = static_cast<int>(p.get("after").asNumber(6));
        if (!g_pad_hook) throw coopbridge::Error(-32000, "pad hook not installed");
        uint64_t start = g_pad_calls.load();
        g_inject.store(buttons);
        g_inject_left.store(frames);
        for (int i = 0; i < 400 + (frames + after) * 10 && g_pad_calls.load() < start + static_cast<uint64_t>(frames + after); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (g_pad_calls.load() < start + static_cast<uint64_t>(frames + after))
            throw coopbridge::Error(-32001, "the pad writer did not run (game paused or loading?)");
        Value v = Value::object(); v.set("ok", true); return v;
    }, false);

    s.Register("pad.raw", [](const Value& p) {
        // Inject into the raw pad report for `frames` parser calls: `buttons` (hex) and sticks
        // lx, ly, rx, ry (0..255, 0x80 centre). wait=false returns at once (long holds).
        const Value& b = p.get("buttons");
        uint32_t buttons = b.isString() ? static_cast<uint32_t>(std::stoul(b.str(), nullptr, 16)) : static_cast<uint32_t>(b.asNumber(0));
        auto byte = [&](const char* k) { return static_cast<uint32_t>(p.get(k).asNumber(128)) & 0xFF; };
        uint32_t sticks = byte("rx") | (byte("ry") << 8) | (byte("lx") << 16) | (byte("ly") << 24);
        int frames = static_cast<int>(p.get("frames").asNumber(6));
        int after = static_cast<int>(p.get("after").asNumber(6));
        bool wait = p.get("wait").asBool(true);
        if (!g_parse_hook) throw coopbridge::Error(-32000, "pad parser hook not installed");
        g_raw_buttons.store(buttons); g_raw_sticks.store(sticks);
        g_raw_left.store(frames);
        if (wait) {
            uint64_t start = g_raw_calls.load();
            uint64_t need = static_cast<uint64_t>(frames + after);
            int limit = 400 + (frames + after) * 10;     // 5 ms steps; about 50 ms per frame of slack
            for (int i = 0; i < limit && g_raw_calls.load() < start + need; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (g_raw_calls.load() < start + need) throw coopbridge::Error(-32001, "the pad parser did not run (game paused or loading?)");
        }
        Value v = Value::object(); v.set("ok", true); return v;
    }, false);

    s.Register("pad.state", [](const Value&) {
        auto* p0 = reinterpret_cast<uint32_t*>(g_base + kPad0Rva);
        auto* pd = reinterpret_cast<uint32_t*>(g_base + kPadDirectRva);
        Value v = Value::object();
        v.set("pad0_buttons", hex32(p0[1])); v.set("pad0_flags", hex32(p0[9]));
        v.set("direct_buttons", hex32(pd[1]));
        v.set("pad_calls", static_cast<double>(g_pad_calls.load()));
        v.set("raw_calls", static_cast<double>(g_raw_calls.load()));
        auto* p0h = reinterpret_cast<uint16_t*>(g_base + kPad0Rva);
        v.set("pad0_dir", static_cast<double>(p0h[8])); v.set("pad0_dirflags", static_cast<double>(p0h[9]));
        v.set("pad0_sticks", hex32(p0[5]));
        v.set("presents", static_cast<double>(g_presents.load()));
        return v;
    }, false);

    s.Register("pad.xinput", [](const Value&) {
        Value v = Value::object();
        v.set("config", g_x_info);
        v.set("reads", static_cast<double>(g_x_reads.load())); v.set("liveReads", static_cast<double>(g_x_live.load()));
        Value c = Value::array();
        Value bt = Value::array();
        if (g_xget) for (DWORD i = 0; i < 4; ++i) {
            XState st{}; const bool on = g_xget(i, &st) == 0; c.push(Value(on));
            char b[64]; std::snprintf(b, sizeof b, "%04X lt%u rt%u lx%d ly%d", on ? st.Gamepad.wButtons : 0, on ? st.Gamepad.bLeftTrigger : 0, on ? st.Gamepad.bRightTrigger : 0, on ? st.Gamepad.sThumbLX : 0, on ? st.Gamepad.sThumbLY : 0);
            bt.push(Value(std::string(b)));
        }
        v.set("connected", c);
        v.set("state", bt);   // each slot's buttons / triggers / left stick now (which slot is which controller)
        return v;
    }, false);

    xinput_load_config();
    std::string r = "controller: " + g_x_info + ", present hook " + install_present_hook();
    r += ", pad hook " + install_pad_hook();
    r += ", pad parser hook " + install_parse_hook();
    return r;
}

}  // namespace botio

// For mgs2coop.asi (same process): inject into the raw pad report for `frames` parser calls.
extern "C" __declspec(dllexport) void mgs2coop_raw_inject(uint32_t buttons, uint32_t sticks, int frames) {
    botio::raw_inject(buttons, sticks, frames);
}
