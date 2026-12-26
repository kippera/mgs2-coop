// The join code: the host's address and port as one short line, "K7QM-3XRA-9PLD", to send to a friend instead of an address. 12 signs out of 32
// (no 0, O, 1, I): 48 bits of address and port and 12 that tell a typing mistake (one in 4096 slips through). The 12 also stir the 48, so two
// codes of one network do not look alike. It hides nothing and is no password: whoever has it has the address, and an address typed as before
// joins just the same.
constexpr char kJcSigns[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
uint64_t jc_mix(uint64_t v) { v += 0x4D47533243304F50ull; v = (v ^ v >> 30) * 0xBF58476D1CE4E5B9ull; v = (v ^ v >> 27) * 0x94D049BB133111EBull; return v ^ v >> 31; }
bool jc_good_ip(const std::string& ip, uint32_t& host_order) {
    in_addr a{};
    if (ip.empty() || ip.size() > 15 || inet_pton(AF_INET, ip.c_str(), &a) != 1) return false;
    host_order = ntohl(a.s_addr);
    return host_order >> 24 != 0 && host_order >> 28 < 14;   // not 0.x, groups, reserved, everybody
}
std::string jc_make(const std::string& ip, int port) {   // "": no such address
    uint32_t h = 0;
    if (!jc_good_ip(ip, h) || port <= 0 || port > 65535) return "";
    const uint64_t v = static_cast<uint64_t>(h) << 16 | static_cast<uint64_t>(port), chk = jc_mix(v) & 0xFFF;
    const uint64_t all = chk << 48 | ((v ^ jc_mix(chk << 50)) & 0xFFFFFFFFFFFFull);
    std::string s;
    for (int i = 11; i >= 0; --i) { s += kJcSigns[all >> (5 * i) & 31]; if (i == 8 || i == 4) s += '-'; }
    return s;
}
bool jc_read(const std::string& typed, std::string& ip, int& port) {   // small letters, spaces and dashes are fine
    uint64_t all = 0; int n = 0;
    for (char c : typed) {
        if (c == ' ' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
        const char* at_ = c ? std::strchr(kJcSigns, c) : nullptr;
        if (!at_ || ++n > 12) return false;
        all = all << 5 | static_cast<uint64_t>(at_ - kJcSigns);
    }
    if (n != 12) return false;
    const uint64_t chk = all >> 48, v = (all & 0xFFFFFFFFFFFFull) ^ (jc_mix(chk << 50) & 0xFFFFFFFFFFFFull);
    if ((jc_mix(v) & 0xFFF) != chk) return false;
    in_addr a{}; a.s_addr = htonl(static_cast<uint32_t>(v >> 16));
    char b[INET_ADDRSTRLEN] = ""; inet_ntop(AF_INET, &a, b, sizeof b);
    uint32_t h = 0;
    if (!jc_good_ip(b, h) || !(v & 0xFFFF)) return false;
    ip = b; port = static_cast<int>(v & 0xFFFF);
    return true;
}
// What stands in CODE OR ADDRESS: a code, "203.0.113.7:47011", or an address alone (`port` stays as it is). 0: none of them, 1 address, 2 it has its own port
int jc_target(const std::string& text, std::string& ip, int& port) {
    uint32_t h = 0;
    if (jc_good_ip(text, h)) { ip = text; return 1; }
    const size_t c = text.find(':');
    if (c != std::string::npos) {
        const std::string a = text.substr(0, c), p = text.substr(c + 1);
        if (!jc_good_ip(a, h) || p.empty() || p.size() > 5 || p.find_first_not_of("0123456789") != std::string::npos) return 0;
        const int n = std::atoi(p.c_str());
        if (n <= 0 || n > 65535) return 0;
        ip = a; port = n; return 2;
    }
    return jc_read(text, ip, port) ? 2 : 0;
}
bool jc_copy(const std::string& s) {   // to the clipboard, for the chat with the friend
    if (s.empty() || !OpenClipboard(nullptr)) return false;
    bool ok = false;
    if (HGLOBAL m = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        if (auto* w = static_cast<wchar_t*>(GlobalLock(m))) {
            for (size_t i = 0; i <= s.size(); ++i) w[i] = static_cast<wchar_t>(i < s.size() ? static_cast<unsigned char>(s[i]) : 0);
            GlobalUnlock(m); EmptyClipboard(); ok = SetClipboardData(CF_UNICODETEXT, m) != nullptr;
        }
        if (!ok) GlobalFree(m);   // else the clipboard's
    }
    CloseClipboard();
    return ok;
}
std::string jc_paste() {   // the first code or address in the clipboard's text, "" none
    if (!OpenClipboard(nullptr)) return "";
    std::string s;
    if (HANDLE m = GetClipboardData(CF_UNICODETEXT)) if (auto* w = static_cast<const wchar_t*>(GlobalLock(m))) {
        const size_t most = std::min<size_t>(GlobalSize(m) / sizeof(wchar_t), 400);
        for (size_t i = 0; i < most && w[i]; ++i) s += w[i] > 0x20 && w[i] < 0x7F ? static_cast<char>(w[i]) : ' ';
        GlobalUnlock(m);
    }
    CloseClipboard();
    std::string ip; int port = 0;
    for (size_t i = 0; i < s.size();) {   // word by word: the friend may have written something round it
        const size_t a = s.find_first_not_of(' ', i);
        if (a == std::string::npos) break;
        const size_t b = std::min(s.find(' ', a), s.size()); const std::string w = s.substr(a, b - a);
        if (jc_target(w, ip, port)) return w.find_first_of(".:") != std::string::npos ? w : jc_make(ip, port);
        i = b;
    }
    return jc_read(s, ip, port) ? jc_make(ip, port) : "";   // "K7QM 3XRA 9PLD"
}
