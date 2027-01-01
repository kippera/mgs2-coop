// ---- DOES WINDOWS FIREWALL LET PLAYER 2 IN? ----
// The router can be open and Windows can still drop the guest's packets: the question it asked at the first start was answered with Cancel, or
// it is hidden behind the game. Then nothing arrives here and the lobby just waits (a player's host, 2026-12-31). Windows itself is asked
// whether this game may receive on the lobby's port (INetFwMgr::IsPortAllowed); that needs no rights and changes nothing. A thread of its own:
// the game never waits for it. Not under Wine, which has no such firewall. Another maker's firewall is not seen.
std::atomic<int> g_fw_state{0};   // 0 not known, 1 lets the game receive, 2 blocks it
std::atomic<bool> g_fw_busy{false};
int g_fw_fake = 0;                // tests: config "fwfake 2"
struct FwAnswer { HRESULT hr = E_FAIL; bool allowed = false, restricted = false; } g_fw_ans;   // the thread's, read once g_fw_busy is false again
FwAnswer fw_ask(int port) {
    FwAnswer A;
    HMODULE ole = LoadLibraryA("ole32.dll"), aut = LoadLibraryA("oleaut32.dll");
    if (!ole || !aut) return A;
    auto init = reinterpret_cast<HRESULT (WINAPI*)(void*, DWORD)>(reinterpret_cast<void*>(GetProcAddress(ole, "CoInitializeEx")));
    auto fini = reinterpret_cast<void (WINAPI*)()>(reinterpret_cast<void*>(GetProcAddress(ole, "CoUninitialize")));
    auto make = reinterpret_cast<HRESULT (WINAPI*)(REFCLSID, IUnknown*, DWORD, REFIID, void**)>(reinterpret_cast<void*>(GetProcAddress(ole, "CoCreateInstance")));
    auto str = reinterpret_cast<BSTR (WINAPI*)(const OLECHAR*)>(reinterpret_cast<void*>(GetProcAddress(aut, "SysAllocString")));
    auto unstr = reinterpret_cast<void (WINAPI*)(BSTR)>(reinterpret_cast<void*>(GetProcAddress(aut, "SysFreeString")));
    if (!init || !fini || !make || !str || !unstr) return A;
    const HRESULT ci = init(nullptr, 0);   // COINIT_MULTITHREADED
    static const GUID cls = {0x304CE942, 0x6E39, 0x40D8, {0x94, 0x3A, 0xB9, 0x13, 0xC4, 0x0C, 0x9C, 0xD4}};   // CLSID_NetFwMgr
    static const GUID iid = {0xF7898AF5, 0xCAC4, 0x4632, {0xA2, 0xEC, 0xDA, 0x06, 0xE5, 0x11, 0x1A, 0xF2}};   // IID_INetFwMgr
    INetFwMgr* m = nullptr;
    A.hr = make(cls, nullptr, 1, iid, reinterpret_cast<void**>(&m));   // CLSCTX_INPROC_SERVER
    if (SUCCEEDED(A.hr) && m) {
        wchar_t exe[1024] = L""; const DWORD n = GetModuleFileNameW(nullptr, exe, 1024);
        BSTR b = n && n < 1024 ? str(exe) : nullptr;
        VARIANT al{}, re{};
        A.hr = b ? m->IsPortAllowed(b, NET_FW_IP_VERSION_V4, port, nullptr, NET_FW_IP_PROTOCOL_UDP, &al, &re) : E_FAIL;
        if (SUCCEEDED(A.hr) && al.vt != VT_BOOL) A.hr = E_UNEXPECTED;
        A.allowed = al.boolVal != VARIANT_FALSE; A.restricted = re.vt == VT_BOOL && re.boolVal != VARIANT_FALSE;
        if (b) unstr(b);
        m->Release();
    }
    if (SUCCEEDED(ci)) fini();
    return A;
}
DWORD WINAPI fw_thread(LPVOID p) { g_fw_ans = fw_ask(static_cast<int>(reinterpret_cast<intptr_t>(p))); g_fw_busy = false; return 0; }
void fw_tick() {   // every frame (upnp_tick): asked while the host waits for a player, again every 5 s (the player may be allowing it right now)
    static uint64_t next = 0; static bool asked = false, off = false; static int told = -1;
    if (asked && !g_fw_busy) {
        asked = false;
        const FwAnswer A = g_fw_ans;
        const int s = FAILED(A.hr) ? 0 : A.allowed ? 1 : 2;
        g_fw_state = s;
        if (s != told) {
            told = s;
            if (!s) { off = true; logf("firewall: Windows gave no answer (%08lX): not shown", static_cast<unsigned long>(A.hr)); }
            else logf("firewall: Windows %s%s", s == 1 ? "lets the game receive on this port" : "BLOCKS the game on this port: player 2 cannot join", s == 1 && A.restricted ? ", but only from some addresses" : "");
        }
    }
    if (off || g_lobby_state != 1 || g_fw_busy || asked || GetTickCount64() < next) return;
    static const bool wine = [] { HMODULE nt = GetModuleHandleA("ntdll.dll"); return nt && GetProcAddress(nt, "wine_get_version"); }();
    const int port = std::atoi(g_lobby_port.c_str());
    if (wine || port <= 0 || port > 65535) return;
    next = GetTickCount64() + 5000;
    g_fw_busy = true;
    HANDLE t = CreateThread(nullptr, 0, fw_thread, reinterpret_cast<LPVOID>(static_cast<intptr_t>(port)), 0, nullptr);
    if (t) { CloseHandle(t); asked = true; } else { g_fw_busy = false; off = true; }
}
bool fw_blocks() { return (g_fw_fake ? g_fw_fake : g_fw_state.load()) == 2; }
