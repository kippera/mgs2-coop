// ---- STEAM INVITES ----
// INVITE FRIEND in the host's lobby opens Steam's own invite window with the join code in it ("+synchrony K7QM-3XRA-9PLD"). Steam hands that text to
// the friend's game when the invite is accepted: as a callback while it runs, on the command line when Steam starts it. The mod then joins with the code
// as if it had been pasted; the connection is the same direct one. Nothing is put into the player's Steam status, so the code goes to nobody else.
// The game's own steam_api64.dll does it (it has called SteamAPI_Init and calls SteamAPI_RunCallbacks every frame, 0x26670).
constexpr char kInvTag[] = "+synchrony";
constexpr uint64_t kInvKeep = 10 * 60 * 1000;   // an accepted invite waits this long for the title
struct InvCb { void** vt; uint8_t flags; int id; };   // CCallbackBase; its three functions in the compiler's order, as the game's own (0x726198)
static_assert(offsetof(InvCb, id) == 0xC);
struct {
    void *friends = nullptr, *utils = nullptr;
    void (*dialog)(void*, const char*) = nullptr; bool (*overlay)(void*) = nullptr;
    bool tried = false, listening = false;
    std::mutex mx; std::string code; uint64_t ms = 0;   // accepted, not joined yet
    uint64_t got = 0, joined = 0, opened = 0;
} g_inv;
bool g_inv_told = false;   // the player was told to go to the title
std::string inv_code_in(const std::string& s) {   // the code behind the tag; "" when there is none or it is not a right one
    const size_t t = s.find(kInvTag);
    if (t == std::string::npos) return "";
    const size_t a = s.find_first_not_of(' ', t + sizeof kInvTag - 1);
    if (a == std::string::npos) return "";
    std::string ip; int port = 0;
    return jc_read(s.substr(a, 14), ip, port) ? jc_make(ip, port) : "";
}
void inv_take(const std::string& s, const char* how) {
    const std::string c = inv_code_in(s);
    if (c.empty()) { if (s.find(kInvTag) != std::string::npos) logf("invite: %s, but its code is not right", how); return; }
    std::lock_guard<std::mutex> l(g_inv.mx);
    g_inv.code = c; g_inv.ms = GetTickCount64(); g_inv_told = false; ++g_inv.got;
    logf("invite: accepted (%s)", how);
}
void inv_run(void*, void* p) {   // GameRichPresenceJoinRequested_t: the friend's id, then the text (256)
    if (!p) return;
    const char* t = static_cast<const char*>(p) + 8;
    inv_take(std::string(t, strnlen(t, 256)), "from Steam");
}
void inv_run_result(void* self, void* p, bool, uint64_t) { inv_run(self, p); }
int inv_size(void*) { return 8 + 256; }
void inv_init() {   // once, on the title: the game has started Steam's library long before
    g_inv.tried = true;
    HMODULE m = GetModuleHandleA("steam_api64.dll");
    if (!m) { logf("invite: no Steam library"); return; }
    auto fn = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(m, n)); };
    auto get = [&](const char* n) { auto f = reinterpret_cast<void* (*)()>(fn(n)); return f ? f() : nullptr; };
    g_inv.friends = get("SteamAPI_SteamFriends_v017"); g_inv.utils = get("SteamAPI_SteamUtils_v010");
    g_inv.dialog = reinterpret_cast<void (*)(void*, const char*)>(fn("SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString"));
    g_inv.overlay = reinterpret_cast<bool (*)(void*)>(fn("SteamAPI_ISteamUtils_IsOverlayEnabled"));
    if (auto reg = reinterpret_cast<void (*)(InvCb*, int)>(fn("SteamAPI_RegisterCallback")); reg && g_inv.friends) {
        static void* vt[3] = {reinterpret_cast<void*>(&inv_run_result), reinterpret_cast<void*>(&inv_run), reinterpret_cast<void*>(&inv_size)};
        static InvCb cb{vt, 0, 0};
        reg(&cb, 337); g_inv.listening = true;
    }
    logf("invite: Steam friends %s, invite window %s, listening %s, overlay %s", g_inv.friends ? "ok" : "missing", g_inv.dialog ? "ok" : "missing",
         g_inv.listening ? "yes" : "no", g_inv.utils && g_inv.overlay ? (g_inv.overlay(g_inv.utils) ? "on" : "off") : "unknown");
    inv_take(GetCommandLineA(), "on the command line");
    void* apps = get("SteamAPI_SteamApps_v008");
    if (auto line = reinterpret_cast<int (*)(void*, char*, int)>(fn("SteamAPI_ISteamApps_GetLaunchCommandLine")); line && apps && g_inv.code.empty()) {
        char b[512] = ""; line(apps, b, sizeof b); b[sizeof b - 1] = 0;
        inv_take(b, "from Steam's launch line");
    }
}
bool inv_can() { return g_inv.friends && g_inv.dialog && !jc_host_code().empty(); }
void inv_open() {   // INVITE FRIEND
    const std::string c = jc_host_code();
    if (c.empty() || !g_inv.friends || !g_inv.dialog) return;
    if (g_inv.utils && g_inv.overlay && !g_inv.overlay(g_inv.utils) && !g_bginput) { g_lobby_msg = "TURN ON THE STEAM OVERLAY"; logf("invite: the Steam overlay is off"); return; }
    ++g_inv.opened;
    if (g_bginput) { logf("invite: a test copy opens no window"); return; }
    g_inv.dialog(g_inv.friends, (std::string(kInvTag) + " " + c).c_str());
    logf("invite: Steam's invite window asked for%s", jc_home_only() ? " (its code works at home only: no address for the internet)" : "");
}
void inv_tick() {   // every frame (lobby_tick)
    const bool title = main_menu_idle();
    if (!g_inv.tried && title) inv_init();
    std::string code;
    {
        std::lock_guard<std::mutex> l(g_inv.mx);
        if (g_inv.code.empty()) return;
        if (GetTickCount64() - g_inv.ms > kInvKeep) { g_inv.code.clear(); logf("invite: too old, dropped"); return; }
        if (g_session || g_ls_active || g_lobby_state >= 3) { g_inv.code.clear(); toast("LEAVE THIS SESSION TO ACCEPT AN INVITE"); logf("invite: dropped, already in a session"); return; }
        if (!title) {
            if (!g_inv_told) { g_inv_told = true; toast("INVITE ACCEPTED: GO TO THE TITLE MENU TO JOIN"); g_toast_until = GetTickCount64() + 12000; }
            return;
        }
        code.swap(g_inv.code);
    }
    if (g_lobby_state) lobby_leave("CANCELLED");   // was hosting, or joining someone else
    ++g_inv.joined;
    mp_set_mode(1); g_mp_join = true; g_name_edit = g_ip_edit = false; g_lp_panel.open = g_ct.open = false;
    g_lobby_ip = code; g_lobby_msg.clear(); g_lobby_row = ROW_GO; g_lobby_open = g_lobby_suppress = true;
    logf("invite: joining");
    lobby_start(false);
}
void inv_register(coopbridge::Server& s) {   // tests: {"connect": text} is taken as if Steam had handed it over
    s.Register("ls.invite", [](const Value& a) {
        if (const std::string t = a.get("connect").asString(""); !t.empty()) inv_take(t, "a test");
        Value v = Value::object();
        v.set("friends", g_inv.friends != nullptr); v.set("dialog", g_inv.dialog != nullptr); v.set("listening", g_inv.listening);
        v.set("overlay", g_inv.utils && g_inv.overlay && g_inv.overlay(g_inv.utils)); v.set("got", static_cast<double>(g_inv.got));
        v.set("joined", static_cast<double>(g_inv.joined)); v.set("opened", static_cast<double>(g_inv.opened));
        return v;
    });
}
