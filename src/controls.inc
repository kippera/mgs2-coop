// ---- MULTIPLAYER > CONTROLS (owner, 2026-12-27): what the mod adds, on a drawing of the pad --------------
// Included before lobby_input (the list, the input) and after the menu's pen (CONTROLS_DRAW: the picture, the page).
#ifndef CONTROLS_DRAW
#include "padpic.h"
struct CtLine { const char* name; const char* pad; const char* other; uint32_t lit; const char* help; };   // pad: the buttons in words; other: a key or a chat command
struct CtTab { const char* name; std::vector<CtLine> v; };
constexpr uint32_t PB_PAD = PB_UP | PB_RIGHT | PB_DOWN | PB_LEFT, PB_REJOIN = PB_L1 | PB_R1 | PB_SELECT;
const std::vector<CtTab>& ct_tabs() {
    static const std::vector<CtTab> t = {
        {"TOGETHER", {
            {"REVIVE YOUR PARTNER", "HOLD TRIANGLE", "", PB_TRIANGLE, "Stand next to them for about 2.5 seconds."},
            {"SHAKE HANDS", "TRIANGLE", "", PB_TRIANGLE, "Face each other with empty hands. Your partner answers with Triangle."},
            {"HUG", "HOLD TRIANGLE", "", PB_TRIANGLE, "Both of you, while your hands are joined."},
            {"SHARE AMMO", "HOLD R2 + TRIANGLE", "", PB_R2 | PB_TRIANGLE, "Pick the weapon first. The box drops when the menu closes."},
            {"SHARE ITEMS", "HOLD L2 + TRIANGLE", "", PB_L2 | PB_TRIANGLE, "Rations, bandages, medicine and pentazemin."},
            {"GRAB YOUR PARTNER", "HOLD SQUARE", "", PB_SQUARE, "As you grab a guard. In co-op not while a guard is near."},
            {"BREAK FREE", "ANY BUTTON, QUICKLY", "", PB_TRIANGLE | PB_CIRCLE | PB_CROSS | PB_SQUARE | PB_PAD, "When your partner holds you. The d-pad counts too."},
            {"YOUR VIEW OR THEIRS", "R1", "", PB_R1, "While you are down."},
            {"SKIP A SCENE", "START", "", PB_START, "It skips when both of you have pressed it."},
        }},
        {"TALK", {
            {"OPEN THE MENU", "R3", "", PB_R3, "Press the right stick in, then choose with the d-pad."},
            {"PING", "R3, THEN UP", "OR %P", PB_R3 | PB_UP, "Marks the guard or the spot you look at, on both screens."},
            {"ORDERS", "R3, THEN RIGHT", "", PB_R3 | PB_PAD, "Up: follow me.  Right: go ahead.  Down: wait.  Left: countdown."},
            {"REPLY", "R3, THEN DOWN", "", PB_R3 | PB_PAD, "Up: OK.  Right: thanks.  Down: no.  Left: sorry."},
            {"NEED", "R3, THEN LEFT", "", PB_R3 | PB_PAD, "Up: help.  Right: ammo.  Down: cover me.  Left: ration."},
            {"TYPE A MESSAGE", "", "%C", 0, "Enter sends it, Esc closes the box. /HELP lists the commands."},
            {"STATISTICS", "", "/STATS IN THE CHAT", 0, ""},
        }},
        {"SESSION", {
            {"THIS MENU", "SELECT", "OR F8", PB_SELECT, "On the title."},
            {"REJOIN", "L1 + R1 + SELECT", "OR F8", PB_REJOIN, "After the connection was lost. Both start from the host's save."},
            {"LEAVE THE SESSION", "HOLD L1 + R1 + SELECT", "OR HOLD F8", PB_REJOIN, "For two seconds."},
            {"BACK TO THE TITLE", "HOLD L1 + R1 + SELECT", "OR HOLD F8", PB_REJOIN, "After a session has ended. Unsaved progress is lost."},
            {"LEAVE A VERSUS MATCH", "HOLD START", "", PB_START, ""},
            {"CHANGE LOOK", "HOLD SELECT + R1", "OR /LOOK IN THE CHAT", PB_SELECT | PB_R1, "The buttons are player 2's. Player 1 uses the chat."},
        }},
    };
    return t;
}
struct { bool open = false; int tab = 0, cur = 0; } g_ct;
void ct_open() { g_ct.open = true; g_ct.tab = g_ct.cur = 0; }
int ct_step(int v, int d, size_t n) { return (v + d + static_cast<int>(n)) % static_cast<int>(n); }
void ct_input(int tab, int line, bool close) {
    const auto& T = ct_tabs();
    if (tab) { g_ct.tab = ct_step(g_ct.tab, tab, T.size()); g_ct.cur = 0; tl_sound(0xF8); }
    else if (line) { g_ct.cur = ct_step(g_ct.cur, line, T[g_ct.tab].v.size()); tl_sound(0xF8); }
    else if (close) { g_ct.open = false; tl_sound(0xF7); }
}
#else
LookPic g_padpic; ID3D11Device* g_padpic_dev = nullptr; uint64_t g_padpic_frame = 0;
constexpr unsigned char kPadPic[] = {
#embed "padpic.bin"
};
void padpic_drop() {
    LookPic& p = g_padpic;
    lp_put<void*>(p.obj, 0x50, nullptr); lp_put<void*>(p.obj, 0x88, nullptr);
    if (p.srv) p.srv->Release();
    if (p.tex) p.tex->Release();
    p.srv = nullptr; p.tex = nullptr; p.tried = false;
}
const LookPic* padpic_get() {   // as lookpic_get; nullptr: the page is drawn without it
    auto* r = at<unsigned char*>(0x13D5280); auto* dev = r ? *reinterpret_cast<ID3D11Device**>(r + 0x298) : nullptr;
    if (!dev) return nullptr;
    LookPic& p = g_padpic;
    if (dev != g_padpic_dev) { padpic_drop(); g_padpic_dev = dev; }
    g_padpic_frame = g_frames;
    if (p.tried) return p.srv ? &p : nullptr;
    p.tried = true;
    const size_t want = static_cast<size_t>(kPadW) * kPadH * 3; std::vector<uint32_t> px; px.reserve(want);
    for (size_t i = 0; i + 1 < sizeof kPadPic && px.size() < want; i += 2)
        px.insert(px.end(), std::min<size_t>(want - px.size(), ((kPadPic[i] & 0xFu) << 8 | kPadPic[i + 1]) + 1u), static_cast<uint32_t>(kPadPic[i] >> 4) * 17u << 24 | 0xFFFFFFu);
    if (px.size() != want) return nullptr;
    D3D11_TEXTURE2D_DESC d{}; d.Width = kPadW; d.Height = kPadH * 3; d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA s{px.data(), kPadW * 4, 0};
    HRESULT hr = dev->CreateTexture2D(&d, &s, &p.tex);
    if (SUCCEEDED(hr)) hr = dev->CreateShaderResourceView(p.tex, nullptr, &p.srv);
    if (FAILED(hr)) { logf("controls page: texture failed (%08lX)", static_cast<unsigned long>(hr)); if (p.tex) p.tex->Release(); p.tex = nullptr; p.srv = nullptr; return nullptr; }
    std::memset(p.obj, 0, sizeof p.obj); std::memset(p.block, 0, sizeof p.block);
    lp_put<void*>(p.obj, 0x00, g_base + 0x72F508); lp_put<void*>(p.obj, 0x50, p.tex); lp_put<int>(p.obj, 0x58, kPadW); lp_put<int>(p.obj, 0x5C, kPadH * 3);
    lp_put<int>(p.obj, 0x60, 1); lp_put<int>(p.obj, 0x64, 1); lp_put<void*>(p.obj, 0x88, p.srv);
    lp_put<float>(p.block, 0x08, 1.0f); lp_put<float>(p.block, 0x0C, 1.0f);
    lp_put<void*>(p.block, 0x20, p.obj); lp_put<uint64_t>(p.block, 0x50, 5); lp_put<uint64_t>(p.block, 0x80, 0x44);
    return &p;
}
void padpic_tick() { if (g_padpic.tried && g_frames - g_padpic_frame > 120) padpic_drop(); }   // two seconds after the page
std::string ct_key(int vk, char none) {
    if (!vk) vk = none;
    return vk >= 0x70 && vk <= 0x7B ? "F" + std::to_string(vk - 0x6F) : std::string(1, static_cast<char>(vk >= 0x30 && vk <= 0x5A ? vk : none));
}
std::string ct_other(const char* s) {   // %C, %P: the chat's and the ping's key on this PC
    std::string t = s;
    if (size_t i = t.find("%C"); i != std::string::npos) t.replace(i, 2, ct_key(g_chat_key ? g_chat_key : g_chat_key_cfg, 'T') + " ON THE KEYBOARD");
    if (size_t i = t.find("%P"); i != std::string::npos) t.replace(i, 2, ct_key(g_qa_key ? g_qa_key : g_qa_key_cfg, 'G') + " ON THE KEYBOARD");
    return t;
}
void ct_draw(MpPen& p) {
    const auto& T = ct_tabs(); const CtTab& t = T[g_ct.tab]; const CtLine& l = t.v[g_ct.cur];
    mp_head(p, "CONTROLS");
    float x = kMpX;
    for (auto& e : T) {
        const bool on = &e == &t; const float r = p.thin(x, 119, e.name, on ? kMpSel : kMpDim, 0.55f);
        if (on) p.box(x - 4, 131, r + 2, 133, kMpUnder);
        x = r + 30;
    }
    for (size_t i = 0; i < t.v.size(); ++i) mp_line(p, mp_y(1.4f + static_cast<float>(i)), t.v[i].name, static_cast<int>(i) == g_ct.cur, true, 560);
    constexpr float kX = 712, kY = 152, kS = 0.49f, kMid = kX + kPadW * kS / 2;
    if (const LookPic* pic = padpic_get()) {
        auto part = [&](float x0, float y0, float x1, float y1, float v, uint32_t col) {
            p.image_part(pic->block, MpPen::X(kX + x0 * kS), MpPen::Y(kY + y0 * kS), MpPen::X(kX + x1 * kS), MpPen::Y(kY + y1 * kS),
                         x0 / kPadW, (y0 + v) / (kPadH * 3), x1 / kPadW, (y1 + v) / (kPadH * 3), col);
        };
        part(0, 0, kPadW, kPadH, 0, l.lit ? kMpDim + 0x14000000u : kMpDim);
        const uint32_t a = 0x68u + static_cast<uint32_t>(0x18 * (0.5f + 0.5f * std::sin(static_cast<float>(g_frames % 90) * 6.2832f / 90)));
        for (size_t i = 0; i < std::size(kPadBox); ++i) {
            const bool lit = l.lit >> i & 1; const float x0 = std::max<float>(kPadBox[i][0], 0), y0 = std::max<float>(kPadBox[i][1], 0);
            if (lit) part(x0, y0, kPadBox[i][2], kPadBox[i][3], kPadH + (kPadLow >> i & 1 ? kPadLowBy : 0), a << 24 | (kMpSel & 0xFFFFFFu));
            part(x0, y0, kPadBox[i][2], kPadBox[i][3], kPadH * 2, lit ? 0x80060C0Au : l.lit ? kMpDim + 0x14000000u : kMpDim);
        }
    }
    const std::string other = ct_other(l.other);
    auto mid = [&](float y, const std::string& s, uint32_t col, float scale) {
        float w = menu_text_w(kMenuThin, s.c_str(), scale) / 0.4f; if (w > 490) { scale *= 490 / w; w = 490; }
        p.thin(kMid - w / 2, y, s, col, scale);
    };
    if (*l.pad) mid(506, l.pad, kMpSel, 0.80f);
    if (!other.empty()) mid(*l.pad ? 543 : 506, other, *l.pad ? kMpDim + 0x14000000u : kMpSel, *l.pad ? 0.55f : 0.80f);
    p.help(644, l.help, kMpHelp);
}
#endif
