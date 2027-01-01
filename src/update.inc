// ---- IS THERE A NEWER RELEASE? ----
// Asked once per game start, when the MULTIPLAYER page is first opened: the public list of releases at GitHub, over HTTPS, with nothing about the
// player in it. A thread of its own; the page shows what is known so far. Off unless mgs2coop_net.txt says "updatecheck 1".
// A stable build looks at stable releases only, a test build at all of them. The releases are named "v0.21-test" / "Test build 2026-12-21": the same
// number with a later build name counts as newer too (a build handed round before its release).
#include <winhttp.h>
constexpr int kVersion[3] = {1, 0, 1};   // the release this build is, or is going to be: raise it after each release
constexpr const char* kUpdatePage = "github.com/kippera/mgs2-coop/releases";
#ifdef MGS2COOP_STABLE
constexpr bool kUpdateStable = true;
#else
constexpr bool kUpdateStable = false;
#endif
bool g_update_on = false;   // config "updatecheck 1" turns it on (owner, 2026-12-30: off from 1.0.0)
using UpdVer = std::array<int, 3>;
struct { std::atomic<int> state{0}; UpdVer own{kVersion[0], kVersion[1], kVersion[2]}, found{}; std::string own_name = kBuildName, why; uint64_t next = 0; } g_upd;   // 0 not asked, 1 asking, 2 this is the newest, 3 there is a newer one, -1 no answer. found and why: the thread's until the state changes
bool upd_ver(const std::string& s, UpdVer& v) {   // "v0.21-test", "v1.0.0"
    v = {};
    return std::sscanf(s.c_str(), "v%d.%d.%d", &v[0], &v[1], &v[2]) >= 2;
}
std::string upd_name(const UpdVer& v) { char b[40]; std::snprintf(b, sizeof b, v[2] || v[0] ? "V%d.%d.%d" : "V%d.%d", v[0], v[1], v[2]); return b; }
std::string upd_date(const std::string& s) {   // "Test build 2026-12-16c" -> "2026-12-16c"
    for (size_t i = 0; i + 10 <= s.size(); ++i) {
        bool ok = true;
        for (size_t k = 0; k < 10 && ok; ++k) ok = k == 4 || k == 7 ? s[i + k] == '-' : s[i + k] >= '0' && s[i + k] <= '9';
        if (ok) return s.substr(i, 10 + (i + 10 < s.size() && s[i + 10] >= 'a' && s[i + 10] <= 'z' ? 1 : 0));
    }
    return "";
}
std::string upd_get(std::string& why) {   // the list as text; empty: why
    HMODULE m = LoadLibraryA("winhttp.dll");
    if (!m) { why = "no winhttp"; return ""; }
#define UPD_FN(n) const auto n##_ = reinterpret_cast<decltype(&n)>(reinterpret_cast<void*>(GetProcAddress(m, #n)))
    UPD_FN(WinHttpOpen); UPD_FN(WinHttpSetTimeouts); UPD_FN(WinHttpConnect); UPD_FN(WinHttpOpenRequest); UPD_FN(WinHttpSendRequest);
    UPD_FN(WinHttpReceiveResponse); UPD_FN(WinHttpQueryHeaders); UPD_FN(WinHttpReadData); UPD_FN(WinHttpCloseHandle);
#undef UPD_FN
    if (!WinHttpOpen_ || !WinHttpSetTimeouts_ || !WinHttpConnect_ || !WinHttpOpenRequest_ || !WinHttpSendRequest_ || !WinHttpReceiveResponse_ || !WinHttpQueryHeaders_ || !WinHttpReadData_ || !WinHttpCloseHandle_) { why = "winhttp lacks a function"; return ""; }
    std::string out; HINTERNET s = WinHttpOpen_(L"mgs2coop", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0), c = nullptr, r = nullptr;
    auto fail = [&](const char* at_) { why = std::string(at_) + " (error " + std::to_string(GetLastError()) + ")"; out.clear(); };
    if (s) WinHttpSetTimeouts_(s, 8000, 8000, 8000, 8000);
    if (s) c = WinHttpConnect_(s, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) r = WinHttpOpenRequest_(c, L"GET", L"/repos/kippera/mgs2-coop/releases?per_page=10", nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE);
    DWORD code = 0, n = sizeof code;
    if (!r) fail("no request");
    else if (!WinHttpSendRequest_(r, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse_(r, nullptr)) fail("no answer");
    else if (!WinHttpQueryHeaders_(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &n, nullptr) || code != 200) why = "answer " + std::to_string(code);
    else for (char b[8192];;) {
        DWORD got = 0;
        if (!WinHttpReadData_(r, b, sizeof b, &got) || out.size() > (4u << 20)) { fail("cut off"); break; }
        if (!got) break;
        out.append(b, got);
    }
    for (HINTERNET h : {r, c, s}) if (h) WinHttpCloseHandle_(h);
    if (out.empty() && why.empty()) why = "an empty answer";
    return out;
}
DWORD WINAPI upd_thread(void*) {
    std::string why; const std::string text = upd_get(why); Value list; std::string err; int st = -1;
    if (!text.empty() && (!coopbridge::json::parse(text, list, err) || !list.isArray())) why = "not a list of releases";
    else if (!text.empty()) {
        UpdVer best{}; std::string name; int n = 0;
        for (const Value& e : list.items()) {
            UpdVer v;
            if (e.get("draft").asBool(false) || (kUpdateStable && e.get("prerelease").asBool(false)) || !upd_ver(e.get("tag_name").asString(""), v)) continue;
            const std::string d = upd_date(e.get("name").asString("")); ++n;
            if (v > best || (v == best && d > name)) { best = v; name = d; }
        }
        g_upd.found = best; why = std::to_string(n) + " releases, the newest " + (n ? upd_name(best) + " " + name : "none");
        st = best > g_upd.own || (best == g_upd.own && name > g_upd.own_name) ? 3 : 2;
    }
    g_upd.why = why; g_upd.state = st;
    return 0;
}
void upd_ask() {   // every frame of the MULTIPLAYER page
    static int said = 0; const int st = g_upd.state.load();
    if (st != said) { said = st; if (st != 1 && st) logf("update: %s: %s", st == 3 ? "there is a newer release" : st == 2 ? "this is the newest" : "could not ask", g_upd.why.c_str()); }
    if (!g_update_on || st > 0 || GetTickCount64() < g_upd.next) return;
    g_upd.next = GetTickCount64() + 60000; g_upd.state = 1;   // no answer: again after a minute, while the page is open
    if (HANDLE t = CreateThread(nullptr, 0, upd_thread, nullptr, 0, nullptr)) CloseHandle(t); else { g_upd.why = "no thread"; g_upd.state = -1; }
}
std::string upd_own() { return upd_name(g_upd.own) + (kUpdateStable ? std::string() : std::string(" TEST  ") + kBuildName); }
std::string upd_line(bool& news) {   // under the version, on the page; empty: nothing to say
    const int st = g_update_on ? g_upd.state.load() : 0; news = st == 3;
    return st == 3 ? "UPDATE AVAILABLE: " + upd_name(g_upd.found) : st == 2 ? "UP TO DATE" : st == 1 ? "CHECKING FOR UPDATES..." : st < 0 ? "COULD NOT CHECK FOR UPDATES" : "";
}
Value upd_value(const Value& p) {   // test: "own": "v0.20": as if this build were that one, asked again
    if (UpdVer v; p.get("own").isString() && g_upd.state != 1 && upd_ver(p.get("own").asString(""), v)) { g_upd.own = v; g_upd.next = 0; g_upd.state = 0; }
    Value r = Value::object(); bool news; const int st = g_upd.state; r.set("state", st); r.set("own", upd_own()); r.set("line", upd_line(news)); if (st != 1) r.set("why", g_upd.why); return r;
}
